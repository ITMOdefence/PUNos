#include <appframework/app.h>
#include <punos/syscall/syscall.h>

typedef struct Launcher {
    AppHandle app;
    bool failed;
} Launcher;

static void report(const char *text)
{
    usize length = 0;
    while (text[length] != '\0') ++length;
    (void)write(STDERR_FILENO, text, length);
}

static void launch_done(AppHandle app, AppRequestId request, ErrorCode error,
                        const AppAppsResult *result, void *context)
{
    Launcher *launcher = (Launcher *)context;
    (void)request;
    (void)result;
    if (error != CORE_OK) {
        launcher->failed = true;
        report("PUNos gui-launcher: system-panel launch failed\n");
    } else {
        report("PUNos gui-launcher: system-panel launched\n");
    }
    (void)app_request_quit(app);
}

int main(void)
{
    AppConfig config = { "gui-launcher", "gui-launcher" };
    Launcher launcher = { 0 };
    ErrorCode error = app_create(&config, &launcher.app);
    AppRequestId request = 0;

    if (error == CORE_OK) {
        error = app_apps_launch(launcher.app, "system-panel", launch_done,
                                &launcher, &request);
    }
    if (error != CORE_OK) report("PUNos gui-launcher: appserv request failed\n");
    if (error == CORE_OK) error = app_run(launcher.app);
    if (launcher.app != NULL && app_destroy(&launcher.app) != CORE_OK) {
        error = CORE_IO_ERROR;
    }
    return error == CORE_OK && !launcher.failed ? 0 : 1;
}
