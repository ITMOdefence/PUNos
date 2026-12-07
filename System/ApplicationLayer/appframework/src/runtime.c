#include "internal.h"

/*
 * The one active AppHandle of the process. The SIGTERM handler has no context
 * argument, so it finds the handle here. It is set after the handle is fully
 * built and cleared after the previous SIGTERM handler is back, so the signal
 * handler never sees a half-built handle.
 */
static struct AppHandle *volatile active_app;

/*
 * SIGTERM handlers in progress. A handler registers here before it reads
 * active_app and unregisters when it is done with the handle, so app_destroy()
 * can wait until no handler (in any thread) can still touch the handle it is
 * about to free. All accesses are sequentially consistent: the destroying
 * thread stores NULL and then reads the count, a handler increments and then
 * reads the pointer; with weaker ordering both could miss each other.
 */
static volatile u32 handlers_running;

static bool flag_is_set(volatile u32 *flag)
{
    return __atomic_load_n(flag, __ATOMIC_ACQUIRE) != 0;
}

enum { APP_COMMITTING = 1u, APP_QUIT = 2u };

static ErrorCode request_quit(AppHandle app)
{
    i32 saved_errno = errno;
    ErrorCode code = CORE_OK;
    u32 state = __atomic_load_n(&app->quit_state, __ATOMIC_ACQUIRE);

    if ((state & APP_COMMITTING) && gettid() == app->owner_tid) {
        errno = saved_errno;
        return CORE_INVALID_STATE;
    }
    /* Mark quit immediately to prevent another publication from starting.
     * When a publication owns the gate, its last action makes quit visible. */
    state = __atomic_fetch_or(&app->quit_state, APP_QUIT, __ATOMIC_ACQ_REL) | APP_QUIT;
    while (state & APP_COMMITTING) {
        if (futex(&app->quit_state, FUTEX_WAIT_PRIVATE, state, NULL, NULL, 0) < 0 &&
            errno != EINTR && errno != EAGAIN) {
            code = core_error_from_errno(errno);
            break;
        }
        state = __atomic_load_n(&app->quit_state, __ATOMIC_ACQUIRE);
    }
    if (code == CORE_OK) code = eventloop_wake(app->loop);
    errno = saved_errno;
    return code;
}

/* The handler's view of the handle: returns it (or NULL) and keeps it alive
 * until libappframework_internal_signal_leave(). Async-signal-safe. */
AppHandle libappframework_internal_signal_enter(void)
{
    __atomic_fetch_add(&handlers_running, 1, __ATOMIC_SEQ_CST);
    return __atomic_load_n(&active_app, __ATOMIC_SEQ_CST);
}

void libappframework_internal_signal_leave(void)
{
    __atomic_fetch_sub(&handlers_running, 1, __ATOMIC_SEQ_CST);
}

static void on_sigterm(i32 signal)
{
    i32 saved_errno = errno;
    AppHandle app = libappframework_internal_signal_enter();

    (void)signal;
    if (app != NULL) {
        __atomic_store_n(&app->sigterm_received, 1, __ATOMIC_RELEASE);
        (void)request_quit(app);
    }
    libappframework_internal_signal_leave();
    errno = saved_errno;
}

ErrorCode libappframework_internal_runtime_attach(AppHandle app)
{
    struct AppHandle *expected = NULL;
    struct sigaction action = { 0 };

    if (!__atomic_compare_exchange_n(&active_app, &expected, app, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return CORE_INVALID_STATE; /* a handle already exists */
    }
    action.sa_handler = on_sigterm;
    if (sigaction(SIGTERM, &action, &app->previous_sigterm) != 0) {
        ErrorCode error = core_error_from_errno(errno); /* errno first */

        __atomic_store_n(&active_app, NULL, __ATOMIC_RELEASE);
        return error;
    }
    app->sigterm_installed = true;
    return CORE_OK;
}

ErrorCode libappframework_internal_runtime_detach(AppHandle app)
{
    ErrorCode result = CORE_OK;

    if (app->sigterm_installed) {
        if (sigaction(SIGTERM, &app->previous_sigterm, NULL) != 0) {
            result = core_error_from_errno(errno);
        }
        app->sigterm_installed = false;
    }
    __atomic_store_n(&active_app, NULL, __ATOMIC_SEQ_CST);
    /* A handler that started before the store may still be using the handle
     * (it runs in another thread, or was interrupted there). No publication
     * can still be active while the owner destroys the handle. */
    while (__atomic_load_n(&handlers_running, __ATOMIC_SEQ_CST) != 0) {
        DurationMs remaining = 0;

        (void)time_sleep(1, &remaining);
    }
    return result;
}

bool libappframework_internal_quit_requested(AppHandle app)
{
    return __atomic_load_n(&app->quit_state, __ATOMIC_ACQUIRE) == APP_QUIT;
}

ErrorCode app_request_quit(AppHandle app)
{
    if (app == NULL) {
        return CORE_INVALID_ARGUMENT;
    }
    /* Any thread, and a signal handler: no thread or state check. */
    return request_quit(app);
}

ErrorCode app_commit_if_running(AppHandle app, AppCommitHandler handler, void *context,
                                bool *out_committed)
{
    if (!app || !handler || !out_committed) return CORE_INVALID_ARGUMENT;
    if (gettid() != app->owner_tid || app->state != APP_LIFECYCLE_RUNNING)
        return CORE_INVALID_STATE;

    /* A signal handler on the owner cannot wait for the owner to publish. */
    const sigset_t signals = ~(sigset_t)0;
    sigset_t previous;
    if (sigprocmask(SIG_BLOCK, &signals, &previous) < 0) return core_error_from_errno(errno);

    ErrorCode code = CORE_OK;
    u32 expected = 0;
    *out_committed = __atomic_compare_exchange_n(&app->quit_state, &expected, APP_COMMITTING,
                                                false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    if (*out_committed) {
        handler(context);
        u32 state = __atomic_fetch_and(&app->quit_state, ~(u32)APP_COMMITTING, __ATOMIC_RELEASE);
        if ((state & APP_QUIT) && futex(&app->quit_state, FUTEX_WAKE_PRIVATE, 0x7fffffff,
                                      NULL, NULL, 0) < 0)
            code = core_error_from_errno(errno);
    } else if (expected & APP_COMMITTING) {
        code = CORE_INVALID_STATE;
    }
    if (sigprocmask(SIG_SETMASK, &previous, NULL) < 0 && code == CORE_OK)
        code = core_error_from_errno(errno);
    return code;
}

ErrorCode app_run(AppHandle app)
{
    ErrorCode result = libappframework_internal_enter(app, APP_OPERATION_RUN);

    if (result != CORE_OK) {
        return result;
    }
    app->state = APP_LIFECYCLE_RUNNING;

    while (!libappframework_internal_quit_requested(app)) {
        Event events[APP_EVENT_BATCH_SIZE];
        usize count = 0;

        result = eventloop_wait(app->loop, events, APP_EVENT_BATCH_SIZE,
                                EVENTLOOP_WAIT_FOREVER, &count);
        if (result == CORE_INTERRUPTED) {
            continue; /* a signal woke the wait; the quit flag decides */
        }
        if (result != CORE_OK) {
            app->state = APP_LIFECYCLE_FAILED;
            (void)libappframework_internal_log(app, APP_LOG_LEVEL_ERROR,
                                               "event loop failed");
            return result;
        }
        libappframework_internal_dispatch(app, events, count);
    }

    app->state = APP_LIFECYCLE_STOPPING;
    if (flag_is_set(&app->sigterm_received)) {
        (void)libappframework_internal_log(app, APP_LOG_LEVEL_INFO, "SIGTERM received");
    }
    return CORE_OK;
}
