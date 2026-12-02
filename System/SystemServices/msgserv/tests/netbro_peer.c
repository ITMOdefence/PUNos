/* Test-only native appframework participant. No WebSocket/server emulation.
 * argv: application_id, msgserv endpoint, control-file path, subscription topic.
 * Control bytes: P<TAB>topic<TAB>payload or S<TAB>topic. Each file is consumed
 * once. The harness writes it atomically, after observing the previous result.
 */
#include <appframework/app.h>
#include <punos/syscall/syscall.h>
#include "internal.h"

static const char *control_path;
static u8 input[APP_MSG_PAYLOAD_MAX_SIZE + 256];

static usize length(const char *text)
{
    usize n = 0;
    while (text[n]) ++n;
    return n;
}

static void output(const void *data, usize size)
{
    const u8 *bytes = data;
    while (size) {
        ssize_t n = write(1, bytes, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) exit(95);
        bytes += n;
        size -= (usize)n;
    }
}

static void text(const char *value) { output(value, length(value)); }

static void number(u64 value)
{
    char digits[24];
    usize at = sizeof(digits);
    do { digits[--at] = (char)('0' + value % 10); value /= 10; } while (value);
    output(digits + at, sizeof(digits) - at);
}

static void on_result(AppHandle app, AppRequestId id, ErrorCode error,
                      const AppMsgResult *result, void *context)
{
    (void)app; (void)id;
    text(context);
    number(error);
    if (result && result->operation == APP_MSG_OPERATION_PUBLISH) {
        text(" "); number(result->delivered_count);
        text(" "); number(result->dropped_count);
    }
    text("\n");
}

static void on_link(AppHandle app, ErrorCode error, AppMsgClientId client, void *context)
{
    (void)app; (void)client; (void)context;
    text("LINK "); number(error); text("\n");
}

static void on_event(AppHandle app, const AppMsgEvent *event, void *context)
{
    static const char hex[] = "0123456789abcdef";
    char encoded[512];
    (void)app; (void)context;
    text("EVENT "); text(event->sender.application_id);
    text(" "); text(event->topic); text(" "); number(event->sequence); text(" ");
    for (usize pos = 0; pos < event->payload.size;) {
        usize used = 0;
        while (pos < event->payload.size && used < sizeof(encoded)) {
            u8 byte = event->payload.data[pos++];
            encoded[used++] = hex[byte >> 4];
            encoded[used++] = hex[byte & 15];
        }
        output(encoded, used);
    }
    text("\n");
}

static void poll_control(AppHandle app, AppEventSourceId source, EventMask mask, void *context)
{
    (void)source; (void)mask; (void)context;
    i32 fd = open(control_path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return;
    usize used = 0;
    for (;;) {
        ssize_t n = read(fd, input + used, sizeof(input) - used - 1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || (n > 0 && used + (usize)n == sizeof(input) - 1)) exit(96);
        if (!n) break;
        used += (usize)n;
    }
    if (close(fd) != 0 || unlink(control_path) != 0) exit(97);
    if (used < 3 || input[1] != '\t') exit(98);
    input[used] = 0;
    char *topic = (char *)input + 2;
    ErrorCode error;
    if (input[0] == 'S') {
        error = app_msg_subscribe(app, topic, on_result, "SUB ", NULL);
    } else if (input[0] == 'P') {
        usize pos = 2;
        while (pos < used && input[pos] != '\t') ++pos;
        if (pos == used) exit(98);
        input[pos++] = 0;
        error = app_msg_publish(app, topic, (Bytes){input + pos, used - pos},
                                on_result, "PUB ", NULL);
    } else exit(98);
    if (error != CORE_OK) { text("SUBMIT "); number(error); text("\n"); }
}

int main(int argc, char **argv, char **envp)
{
    if (argc != 5) return 90;
    AppConfig config = {.application_id = argv[1], .log_component = argv[1]};
    AppHandle app = NULL;
    AppMsgHandlers handlers = {.event = on_event, .link = on_link};
    AppEventSourceId timer;
    control_path = argv[3];
    libappframework_internal_msgserv_endpoint = argv[2];
    libappframework_internal_logserv_endpoint = "/nonexistent/netbro-test-logserv.sock";
    if (app_create(&config, &app) != CORE_OK) return 91;
    ErrorCode error = app_msg_start(app, envp, &handlers);
    if (error != CORE_OK) {
        text("START "); number(error); text("\n");
        return app_destroy(&app) == CORE_OK ? 0 : 92;
    }
    if (app_msg_subscribe(app, argv[4], on_result, "SUB ", NULL) != CORE_OK ||
        app_event_create_timer(app, 10, 10, poll_control, NULL, &timer) != CORE_OK) {
        (void)app_destroy(&app);
        return 93;
    }
    error = app_run(app);
    ErrorCode cleanup = app_destroy(&app);
    return error == CORE_OK && cleanup == CORE_OK ? 0 : 94;
}
