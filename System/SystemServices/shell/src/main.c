#include <appframework/app.h>

#include <punos/syscall/syscall.h>

/*
 * PUNos minimal persistent shell.
 *
 * Runs as a supervised System Service (enabled in platform_registry.json),
 * serves commands on the serial console inherited from /init and launches
 * native applications through appserv using appframework. EOF on stdin only
 * unregisters the console source: the process stays resident until SIGTERM.
 */

#define SHELL_LINE_MAX_LENGTH ((usize)512)
#define SHELL_OUTPUT_MAX_LENGTH ((usize)1024)
#define SHELL_REQUEST_SLOTS ((usize)8)
#define SHELL_STARTUP_DELAY_MS ((DurationMs)100)
#define SHELL_STARTUP_PERIOD_MS ((DurationMs)200)

typedef enum ShellOperation {
    SHELL_OPERATION_APPS = 0,
    SHELL_OPERATION_LAUNCH = 1,
    SHELL_OPERATION_LAUNCH_GUI = 2,
    SHELL_OPERATION_STOP = 3,
    SHELL_OPERATION_STATUS = 4
} ShellOperation;

typedef struct Shell Shell;

typedef struct ShellRequest {
    bool used;
    bool committed;
    ShellOperation operation;
    Shell *shell;
    char application_id[APP_ID_MAX_LENGTH + 1];
    AppInstanceId instance;
} ShellRequest;

struct Shell {
    AppHandle app;
    AppEventSourceId input_source;
    AppEventSourceId startup_timer;
    bool ready;
    bool startup_inflight;
    bool closing;
    char line[SHELL_LINE_MAX_LENGTH];
    usize line_length;
    bool line_overflow;
    ShellRequest requests[SHELL_REQUEST_SLOTS];
    usize pending_requests;
    AppInstanceId gui_instance;
};

/* ------------------------------------------------------------------------ */
/* Console output and text helpers                                          */
/* ------------------------------------------------------------------------ */

static usize text_length(const char *text)
{
    usize length = 0;
    while (text[length] != '\0') ++length;
    return length;
}

static bool text_equal(const char *text, usize length, const char *literal)
{
    usize index = 0;
    while (literal[index] != '\0') {
        if (index >= length || text[index] != literal[index]) return false;
        ++index;
    }
    return index == length;
}

static void write_bytes(const char *data, usize size)
{
    while (size != 0) {
        ssize_t written = write(STDOUT_FILENO, data, size);
        if (written < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (written == 0) return;
        data += (usize)written;
        size -= (usize)written;
    }
}

static void out(const char *text)
{
    write_bytes(text, text_length(text));
}

/* Each diagnostic line is composed here and emitted with one write(), so
 * concurrent logs from other services cannot split it on the serial console. */
typedef struct LineBuffer {
    char data[SHELL_OUTPUT_MAX_LENGTH];
    usize length;
} LineBuffer;

static void line_begin(LineBuffer *line)
{
    line->length = 0;
}

static void line_bytes(LineBuffer *line, const char *data, usize size)
{
    if (size > SHELL_OUTPUT_MAX_LENGTH - line->length)
        size = SHELL_OUTPUT_MAX_LENGTH - line->length;
    for (usize i = 0; i < size; ++i) line->data[line->length + i] = data[i];
    line->length += size;
}

static void line_text(LineBuffer *line, const char *text)
{
    line_bytes(line, text, text_length(text));
}

static void line_u64(LineBuffer *line, u64 value)
{
    char digits[24];
    usize count = 0;
    do {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0);
    while (count != 0) {
        char digit = digits[--count];
        line_bytes(line, &digit, 1);
    }
}

static void line_i32(LineBuffer *line, i32 value)
{
    if (value < 0) {
        line_text(line, "-");
        line_u64(line, (u64)(-(i64)value));
    } else {
        line_u64(line, (u64)value);
    }
}

static const char *error_label(ErrorCode error)
{
    switch (error) {
    case CORE_OK: return "ok";
    case CORE_INVALID_ARGUMENT: return "invalid argument";
    case CORE_INVALID_PATH: return "invalid path";
    case CORE_INVALID_STATE: return "invalid state";
    case CORE_OUT_OF_MEMORY: return "out of memory";
    case CORE_NOT_FOUND: return "not found";
    case CORE_ALREADY_EXISTS: return "already exists";
    case CORE_PERMISSION_DENIED: return "permission denied";
    case CORE_IO_ERROR: return "I/O error";
    case CORE_TIMEOUT: return "timeout";
    case CORE_INTERRUPTED: return "interrupted";
    case CORE_WOULD_BLOCK: return "busy";
    case CORE_UNSUPPORTED: return "unsupported";
    case CORE_OVERFLOW: return "overflow";
    }
    return "unknown error";
}

static void line_error(LineBuffer *line, ErrorCode error)
{
    line_text(line, error_label(error));
    line_text(line, " (");
    line_u64(line, (u64)error);
    line_text(line, ")");
}

static void line_emit(const LineBuffer *line)
{
    write_bytes(line->data, line->length);
}

static void print_prompt(Shell *shell)
{
    if (shell->ready && !shell->closing && shell->pending_requests == 0)
        out("punos> ");
}

static void print_request_usage(const char *name, const char *usage)
{
    LineBuffer line;
    line_begin(&line);
    line_text(&line, "PUNos shell: ");
    line_text(&line, name);
    line_text(&line, " requires ");
    line_text(&line, usage);
    line_text(&line, "\n");
    line_emit(&line);
}

/* ------------------------------------------------------------------------ */
/* Request slots                                                            */
/* ------------------------------------------------------------------------ */

static ShellRequest *request_allocate(Shell *shell, ShellOperation operation)
{
    for (usize i = 0; i < SHELL_REQUEST_SLOTS; ++i) {
        ShellRequest *request = &shell->requests[i];
        if (!request->used) {
            *request = (ShellRequest){ 0 };
            request->used = true;
            request->operation = operation;
            request->shell = shell;
            return request;
        }
    }
    return NULL;
}

static void request_commit(Shell *shell, ShellRequest *request)
{
    request->committed = true;
    shell->pending_requests++;
}

static void request_release(Shell *shell, ShellRequest *request)
{
    if (request->used && request->committed && shell->pending_requests != 0)
        shell->pending_requests--;
    *request = (ShellRequest){ 0 };
}

/* ------------------------------------------------------------------------ */
/* appserv callbacks                                                        */
/* ------------------------------------------------------------------------ */

static void on_apps_result(AppHandle app, AppRequestId id, ErrorCode error,
                           const AppAppsResult *result, void *context)
{
    ShellRequest *request = context;
    Shell *shell = request->shell;
    (void)app;
    (void)id;

    if (!shell->closing) {
        if (error != CORE_OK) {
            LineBuffer line;
            line_begin(&line);
            line_text(&line, "PUNos shell: apps failed: ");
            line_error(&line, error);
            line_text(&line, "\n");
            line_emit(&line);
        } else if (result == NULL || result->operation != APP_APPS_OPERATION_LIST) {
            out("PUNos shell: apps returned an invalid response\n");
        } else {
            out("Applications:\n");
            if (result->list.count == 0) out("  (none)\n");
            for (usize i = 0; i < result->list.count; ++i) {
                const AppInfo *item = &result->list.items[i];
                LineBuffer line;
                line_begin(&line);
                line_text(&line, "  ");
                line_text(&line, item->application_id);
                if (item->display_name[0] != '\0') {
                    line_text(&line, " - ");
                    line_text(&line, item->display_name);
                }
                line_text(&line, "\n");
                line_emit(&line);
            }
        }
    }
    request_release(shell, request);
    print_prompt(shell);
}

static void on_launch_result(AppHandle app, AppRequestId id, ErrorCode error,
                             const AppAppsResult *result, void *context)
{
    ShellRequest *request = context;
    Shell *shell = request->shell;
    (void)app;
    (void)id;

    if (!shell->closing) {
        if (error != CORE_OK) {
            LineBuffer line;
            line_begin(&line);
            line_text(&line, "PUNos shell: launch ");
            line_text(&line, request->application_id);
            line_text(&line, " failed: ");
            line_error(&line, error);
            line_text(&line, "\n");
            line_emit(&line);
        } else if (result == NULL || result->operation != APP_APPS_OPERATION_LAUNCH ||
                   result->instance == 0) {
            LineBuffer line;
            line_begin(&line);
            line_text(&line, "PUNos shell: launch ");
            line_text(&line, request->application_id);
            line_text(&line, " returned an invalid response\n");
            line_emit(&line);
        } else {
            LineBuffer line;
            if (text_equal(request->application_id,
                           text_length(request->application_id), "system-panel"))
                shell->gui_instance = result->instance;
            line_begin(&line);
            line_text(&line, "PUNos shell: launched ");
            line_text(&line, request->application_id);
            line_text(&line, " (instance ");
            line_u64(&line, result->instance);
            line_text(&line, ")\n");
            line_emit(&line);
        }
    }
    request_release(shell, request);
    print_prompt(shell);
}

static void on_stop_result(AppHandle app, AppRequestId id, ErrorCode error,
                           const AppAppsResult *result, void *context)
{
    ShellRequest *request = context;
    Shell *shell = request->shell;
    AppInstanceId instance = request->instance;
    (void)app;
    (void)id;
    (void)result;

    if (!shell->closing) {
        LineBuffer line;
        line_begin(&line);
        if (error != CORE_OK) {
            line_text(&line, "PUNos shell: stop instance ");
            line_u64(&line, instance);
            line_text(&line, " failed: ");
            line_error(&line, error);
            line_text(&line, "\n");
        } else {
            line_text(&line, "PUNos shell: stop requested for instance ");
            line_u64(&line, instance);
            line_text(&line, "\n");
        }
        line_emit(&line);
    }
    request_release(shell, request);
    print_prompt(shell);
}

static void on_status_result(AppHandle app, AppRequestId id, ErrorCode error,
                             const AppAppsResult *result, void *context)
{
    ShellRequest *request = context;
    Shell *shell = request->shell;
    AppInstanceId instance = request->instance;
    (void)app;
    (void)id;

    if (!shell->closing) {
        if (error != CORE_OK) {
            LineBuffer line;
            line_begin(&line);
            line_text(&line, "PUNos shell: status instance ");
            line_u64(&line, instance);
            line_text(&line, " failed: ");
            line_error(&line, error);
            line_text(&line, "\n");
            line_emit(&line);
        } else if (result == NULL || result->operation != APP_APPS_OPERATION_GET_STATUS) {
            out("PUNos shell: status returned an invalid response\n");
        } else {
            LineBuffer line;
            line_begin(&line);
            line_text(&line, "PUNos shell: instance ");
            line_u64(&line, instance);
            line_text(&line, " ");
            switch (result->status.state) {
            case APP_INSTANCE_STATE_STARTING: line_text(&line, "starting"); break;
            case APP_INSTANCE_STATE_RUNNING: line_text(&line, "running"); break;
            case APP_INSTANCE_STATE_TERMINATING: line_text(&line, "terminating"); break;
            case APP_INSTANCE_STATE_EXITED:
                line_text(&line, "exited (");
                if (result->status.exit_kind == APP_EXIT_KIND_SIGNALED) {
                    line_text(&line, "signal ");
                    line_i32(&line, result->status.exit_value);
                } else {
                    line_text(&line, "code ");
                    line_i32(&line, result->status.exit_value);
                }
                line_text(&line, ")");
                break;
            }
            line_text(&line, "\n");
            line_emit(&line);
        }
    }
    request_release(shell, request);
    print_prompt(shell);
}

static void on_input(AppHandle app, AppEventSourceId source, EventMask mask,
                     void *context);

static void on_startup_result(AppHandle app, AppRequestId id, ErrorCode error,
                              const AppAppsResult *result, void *context)
{
    Shell *shell = context;
    (void)id;
    (void)result;
    shell->startup_inflight = false;
    if (shell->closing || shell->ready || error != CORE_OK) return;

    shell->ready = true;
    if (shell->startup_timer != 0) {
        (void)app_event_remove(app, shell->startup_timer);
        shell->startup_timer = 0;
    }
    out("PUNos shell: ready\n");
    out("PUNos shell: type 'help' for commands\n");
    ErrorCode input_error = app_event_add_fd(app, STDIN_FILENO, EVENT_READABLE,
                                             on_input, shell, &shell->input_source);
    if (input_error != CORE_OK) {
        shell->input_source = 0;
        LineBuffer line;
        line_begin(&line);
        line_text(&line, "PUNos shell: console input unavailable: ");
        line_error(&line, input_error);
        line_text(&line, "\n");
        line_emit(&line);
    }
    print_prompt(shell);
}

/* ------------------------------------------------------------------------ */
/* Command parsing                                                          */
/* ------------------------------------------------------------------------ */

static const char *skip_space(const char *text)
{
    while (*text == ' ' || *text == '\t') ++text;
    return text;
}

static bool single_argument(const char *text, char *out, usize capacity)
{
    usize length = 0;
    while (text[length] != '\0' && text[length] != ' ' && text[length] != '\t') {
        if (length + 1 >= capacity) return false;
        out[length] = text[length];
        ++length;
    }
    out[length] = '\0';
    if (length == 0) return false;
    return *skip_space(text + length) == '\0';
}

static bool parse_instance(const char *text, AppInstanceId *out_instance)
{
    char argument[32];
    u64 value = 0;

    if (!single_argument(text, argument, sizeof(argument))) return false;
    for (usize i = 0; argument[i] != '\0'; ++i) {
        if (argument[i] < '0' || argument[i] > '9') return false;
        u64 digit = (u64)(argument[i] - '0');
        if (value > (0xffffffffffffffffULL - digit) / 10u) return false;
        value = value * 10u + digit;
    }
    if (value == 0) return false;
    *out_instance = value;
    return true;
}

static void print_help(void)
{
    out("PUNos minimal shell commands:\n");
    out("  help                 show this help\n");
    out("  apps                 list applications from appserv\n");
    out("  gui                  launch system-panel\n");
    out("  run <application>    launch a registered application\n");
    out("  stop <instance|gui>  stop an instance\n");
    out("  status <instance|gui> show an instance state\n");
    out("  echo <text>          print text\n");
    out("  clear                clear the terminal\n");
}

/* ------------------------------------------------------------------------ */
/* Command handlers                                                         */
/* ------------------------------------------------------------------------ */

static void command_launch(Shell *shell, const char *application, bool gui_alias)
{
    char id[APP_ID_MAX_LENGTH + 1];
    ShellRequest *request;
    AppRequestId request_id = 0;
    ErrorCode error;

    if (!single_argument(application, id, sizeof(id))) {
        print_request_usage(gui_alias ? "gui" : "run",
                            gui_alias ? "no arguments" : "<application>");
        return;
    }
    request = request_allocate(shell, gui_alias ? SHELL_OPERATION_LAUNCH_GUI
                                                : SHELL_OPERATION_LAUNCH);
    if (request == NULL) {
        out("PUNos shell: too many pending requests\n");
        return;
    }
    for (usize i = 0; id[i] != '\0'; ++i) request->application_id[i] = id[i];
    request->application_id[text_length(id)] = '\0';
    error = app_apps_launch(shell->app, request->application_id, on_launch_result,
                            request, &request_id);
    if (error != CORE_OK) {
        LineBuffer line;
        line_begin(&line);
        line_text(&line, "PUNos shell: launch ");
        line_text(&line, request->application_id);
        line_text(&line, " failed: ");
        line_error(&line, error);
        line_text(&line, "\n");
        line_emit(&line);
        *request = (ShellRequest){ 0 };
        return;
    }
    request_commit(shell, request);
}

static void command_apps(Shell *shell, const char *arguments)
{
    ShellRequest *request;
    AppRequestId request_id = 0;
    ErrorCode error;

    if (*skip_space(arguments) != '\0') {
        print_request_usage("apps", "no arguments");
        return;
    }
    request = request_allocate(shell, SHELL_OPERATION_APPS);
    if (request == NULL) {
        out("PUNos shell: too many pending requests\n");
        return;
    }
    error = app_apps_list(shell->app, on_apps_result, request, &request_id);
    if (error != CORE_OK) {
        LineBuffer line;
        line_begin(&line);
        line_text(&line, "PUNos shell: apps failed: ");
        line_error(&line, error);
        line_text(&line, "\n");
        line_emit(&line);
        *request = (ShellRequest){ 0 };
        return;
    }
    request_commit(shell, request);
}

static bool command_target_instance(Shell *shell, const char *arguments,
                                    AppInstanceId *out_instance, bool allow_default)
{
    const char *rest = skip_space(arguments);
    char first[32];
    usize length = 0;

    if (*rest == '\0') {
        if (!allow_default || shell->gui_instance == 0) return false;
        *out_instance = shell->gui_instance;
        return true;
    }
    while (rest[length] != '\0' && rest[length] != ' ' && rest[length] != '\t' &&
           length + 1 < sizeof(first)) {
        first[length] = rest[length];
        ++length;
    }
    first[length] = '\0';
    if (text_equal(first, length, "gui")) {
        if (shell->gui_instance == 0 || *skip_space(rest + length) != '\0') return false;
        *out_instance = shell->gui_instance;
        return true;
    }
    return parse_instance(rest, out_instance);
}

static void command_stop(Shell *shell, const char *arguments)
{
    AppInstanceId instance;
    ShellRequest *request;
    AppRequestId request_id = 0;
    ErrorCode error;

    if (!command_target_instance(shell, arguments, &instance, false)) {
        print_request_usage("stop", "<instance|gui>");
        return;
    }
    request = request_allocate(shell, SHELL_OPERATION_STOP);
    if (request == NULL) {
        out("PUNos shell: too many pending requests\n");
        return;
    }
    request->instance = instance;
    error = app_apps_stop(shell->app, instance, on_stop_result, request, &request_id);
    if (error != CORE_OK) {
        LineBuffer line;
        line_begin(&line);
        line_text(&line, "PUNos shell: stop instance ");
        line_u64(&line, instance);
        line_text(&line, " failed: ");
        line_error(&line, error);
        line_text(&line, "\n");
        line_emit(&line);
        *request = (ShellRequest){ 0 };
        return;
    }
    request_commit(shell, request);
}

static void command_status(Shell *shell, const char *arguments)
{
    AppInstanceId instance;
    ShellRequest *request;
    AppRequestId request_id = 0;
    ErrorCode error;

    if (!command_target_instance(shell, arguments, &instance, true)) {
        print_request_usage("status", "<instance|gui>");
        return;
    }
    request = request_allocate(shell, SHELL_OPERATION_STATUS);
    if (request == NULL) {
        out("PUNos shell: too many pending requests\n");
        return;
    }
    request->instance = instance;
    error = app_apps_get_status(shell->app, instance, on_status_result,
                                request, &request_id);
    if (error != CORE_OK) {
        LineBuffer line;
        line_begin(&line);
        line_text(&line, "PUNos shell: status instance ");
        line_u64(&line, instance);
        line_text(&line, " failed: ");
        line_error(&line, error);
        line_text(&line, "\n");
        line_emit(&line);
        *request = (ShellRequest){ 0 };
        return;
    }
    request_commit(shell, request);
}

static void process_line(Shell *shell, char *line)
{
    usize length = 0;
    while (line[length] != '\0') ++length;
    while (length != 0 && (line[length - 1] == '\r' || line[length - 1] == ' ' ||
                           line[length - 1] == '\t')) {
        line[--length] = '\0';
    }

    const char *start = skip_space(line);
    if (*start == '\0') {
        print_prompt(shell);
        return;
    }
    const char *command_end = start;
    while (*command_end != '\0' && *command_end != ' ' && *command_end != '\t')
        ++command_end;
    usize command_length = (usize)(command_end - start);
    const char *arguments = skip_space(command_end);

    if (text_equal(start, command_length, "help")) {
        print_help();
    } else if (text_equal(start, command_length, "apps")) {
        command_apps(shell, arguments);
    } else if (text_equal(start, command_length, "gui")) {
        if (*arguments != '\0')
            print_request_usage("gui", "no arguments");
        else
            command_launch(shell, "system-panel", true);
    } else if (text_equal(start, command_length, "run")) {
        command_launch(shell, arguments, false);
    } else if (text_equal(start, command_length, "stop")) {
        command_stop(shell, arguments);
    } else if (text_equal(start, command_length, "status")) {
        command_status(shell, arguments);
    } else if (text_equal(start, command_length, "echo")) {
        LineBuffer line;
        line_begin(&line);
        line_text(&line, arguments);
        line_text(&line, "\n");
        line_emit(&line);
    } else if (text_equal(start, command_length, "clear")) {
        out("\x1b[2J\x1b[H");
    } else {
        LineBuffer line;
        line_begin(&line);
        line_text(&line, "PUNos shell: unknown command '");
        line_bytes(&line, start, command_length);
        line_text(&line, "' (try 'help')\n");
        line_emit(&line);
    }
    print_prompt(shell);
}

/* ------------------------------------------------------------------------ */
/* Console input                                                            */
/* ------------------------------------------------------------------------ */

static void close_input(Shell *shell)
{
    if (shell->input_source != 0 && shell->app != NULL) {
        (void)app_event_remove(shell->app, shell->input_source);
        shell->input_source = 0;
    }
    if (!shell->closing)
        out("PUNos shell: console input closed; service remains resident\n");
}

static void on_input(AppHandle app, AppEventSourceId source, EventMask mask,
                     void *context)
{
    Shell *shell = context;
    char buffer[128];
    (void)source;

    if ((mask & EVENT_READABLE) != 0) {
        ssize_t count = read(STDIN_FILENO, buffer, sizeof(buffer));
        if (count > 0) {
            for (ssize_t i = 0; i < count; ++i) {
                char value = buffer[i];
                if (value == '\r') continue;
                if (value == '\n') {
                    if (shell->line_overflow) {
                        out("PUNos shell: line too long\n");
                        print_prompt(shell);
                    } else {
                        shell->line[shell->line_length] = '\0';
                        process_line(shell, shell->line);
                    }
                    shell->line_length = 0;
                    shell->line_overflow = false;
                } else if (shell->line_length + 1 < SHELL_LINE_MAX_LENGTH) {
                    shell->line[shell->line_length++] = value;
                } else {
                    shell->line_overflow = true;
                }
            }
            return;
        }
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        close_input(shell);
        return;
    }
    if ((mask & (EVENT_HANGUP | EVENT_ERROR)) != 0) close_input(shell);
    (void)app;
}

/* ------------------------------------------------------------------------ */
/* Startup and lifecycle                                                    */
/* ------------------------------------------------------------------------ */

static void on_startup_tick(AppHandle app, AppEventSourceId source, EventMask mask,
                            void *context)
{
    Shell *shell = context;
    AppRequestId request_id = 0;
    ErrorCode error;
    (void)source;
    (void)mask;

    if (shell->ready || shell->startup_inflight || shell->closing) return;
    error = app_apps_list(app, on_startup_result, shell, &request_id);
    if (error == CORE_OK) shell->startup_inflight = true;
}

int main(int argc, char **argv, char **envp)
{
    Shell shell = { 0 };
    AppConfig config = { "shell", "shell" };
    ErrorCode result;
    (void)argc;
    (void)argv;
    (void)envp;

    result = app_create(&config, &shell.app);
    if (result == CORE_OK) {
        result = app_event_create_timer(shell.app, SHELL_STARTUP_DELAY_MS,
                                        SHELL_STARTUP_PERIOD_MS, on_startup_tick,
                                        &shell, &shell.startup_timer);
    }
    if (result == CORE_OK) result = app_run(shell.app);

    shell.closing = true;
    if (shell.input_source != 0 && shell.app != NULL) {
        (void)app_event_remove(shell.app, shell.input_source);
        shell.input_source = 0;
    }
    if (shell.startup_timer != 0 && shell.app != NULL) {
        (void)app_event_remove(shell.app, shell.startup_timer);
        shell.startup_timer = 0;
    }
    if (shell.app != NULL) {
        ErrorCode destroyed = app_destroy(&shell.app);
        if (result == CORE_OK && destroyed != CORE_OK) result = destroyed;
    }
    return result == CORE_OK ? 0 : 1;
}
