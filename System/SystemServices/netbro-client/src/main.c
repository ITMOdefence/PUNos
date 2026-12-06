#include <punos/syscall/syscall.h>

#include "io.h"
#include "local.h"
#include "message.h"
#include "ws.h"

#define RETRY_MS 1000
#define DEFAULT_SOCKET "/run/punos/msgserv.sock"

struct Join {
    char json[WS_MAX_COMMAND];
    size_t length;
    char request_id[65];
};

struct Bridge {
    int local, remote, poll;
    const char *host;
    u16 port;
    struct Join confirmed, pending;
    char session_id[65];
    u64 revision;
    i64 next_connect, snapshot_deadline;
};

/* The IPC and WebSocket limits are independent. Keep both buffers out of the stack. */
static char command[LOCAL_MAX_PAYLOAD + 1], update[WS_MAX_REPLY + 1];

static int equal(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static char *append(char *out, const char *text)
{
    while (*text) *out++ = *text++;
    *out = 0;
    return out;
}

static void save_join(struct Join *join, const char *data, size_t length, const char *id)
{
    for (size_t i = 0; i < length; i++) join->json[i] = data[i];
    join->length = length;
    append(join->request_id, id);
}

static int publish_error(int fd, const char *code, const char *id)
{
    char json[224];
    char *end = append(json, "{\"type\":\"error\",\"code\":\"");
    end = append(end, code);
    *end++ = '"';
    if (*id) {
        end = append(end, ",\"request_id\":\"");
        while (*id) {
            if (*id == '"' || *id == '\\') *end++ = '\\';
            *end++ = *id++;
        }
        *end++ = '"';
    }
    *end++ = '}';
    return local_publish(fd, json, (size_t)(end - json));
}

static int watch(int poll, int fd)
{
    struct epoll_event event = {.events = EPOLLIN};
    event.data.fd = fd;
    return epoll_ctl(poll, EPOLL_CTL_ADD, fd, &event);
}

static void disconnect_remote(struct Bridge *b)
{
    if (b->remote >= 0) close(b->remote);
    b->remote = -1;
    b->session_id[0] = 0;
    b->snapshot_deadline = 0;
    b->next_connect = net_now_ms() + RETRY_MS;
    if (b->confirmed.length)
        save_join(&b->pending, b->confirmed.json, b->confirmed.length, b->confirmed.request_id);
}

static int on_command(struct Bridge *b)
{
    size_t length;
    int result = local_receive(b->local, command, sizeof(command), &length);
    if (result <= 0) return result;
    struct Message msg;
    if (message_parse(command, length, &msg) < 0)
        return publish_error(b->local, "invalid_message", "");
    if (length > WS_MAX_COMMAND || !msg.request_id[0] || !msg.type[0])
        return publish_error(b->local, "invalid_message", msg.request_id);
    if (b->pending.length)
        return publish_error(b->local, "sync_pending", msg.request_id);
    if (equal(msg.type, "join")) {
        save_join(&b->pending, command, length, msg.request_id);
        return 0;
    }
    if (!b->session_id[0])
        return publish_error(b->local, "not_joined", msg.request_id);
    if (ws_send_text(b->remote, command, length) < 0) {
        disconnect_remote(b);
        return publish_error(b->local, "delivery_unknown", msg.request_id);
    }
    return 0;
}

static int on_update(struct Bridge *b)
{
    size_t length;
    struct Message msg;
    int result = ws_receive(b->remote, update, sizeof(update), &length);
    if (result == 0) return 0;
    if (result < 0 || message_parse(update, length, &msg) < 0) {
        disconnect_remote(b);
        return 0;
    }
    int for_join = b->pending.length && equal(b->pending.request_id, msg.request_id);
    if (equal(msg.type, "error")) {
        /* NetBro may omit request_id when it cannot parse a command.
         * Release the join barrier so the application can correct it. */
        if (for_join || (b->pending.length && !msg.request_id[0])) {
            b->pending.length = 0;
            b->snapshot_deadline = 0;
            if (!b->session_id[0]) b->confirmed.length = 0;
        }
    } else if (for_join && equal(msg.type, "snapshot") && msg.has_revision && msg.session_id[0]) {
        save_join(&b->confirmed, b->pending.json, b->pending.length, b->pending.request_id);
        b->pending.length = 0;
        b->snapshot_deadline = 0;
        append(b->session_id, msg.session_id);
        b->revision = msg.revision;
    } else if ((equal(msg.type, "marker_upserted") || equal(msg.type, "marker_deleted")) &&
               msg.has_revision && b->session_id[0] && equal(b->session_id, msg.session_id)) {
        if (msg.revision <= b->revision) return 0;
        if (msg.revision != b->revision + 1) {
            disconnect_remote(b);
            return 0;
        }
        b->revision = msg.revision;
    } else {
        disconnect_remote(b);
        return 0;
    }
    return local_publish(b->local, update, length);
}

static void bridge_loop(struct Bridge *b)
{
    for (;;) {
        int timeout = -1;
        if (b->pending.length) {
            i64 now = net_now_ms();
            if (now < 0) return;
            if (b->remote < 0 && now >= b->next_connect) {
                b->remote = ws_connect(b->host, b->port);
                if (b->remote < 0 || watch(b->poll, b->remote) < 0) disconnect_remote(b);
            }
            if (b->remote >= 0 && !b->snapshot_deadline) {
                if (ws_send_text(b->remote, b->pending.json, b->pending.length) < 0)
                    disconnect_remote(b);
                else
                    b->snapshot_deadline = net_deadline();
            }
            i64 remaining = (b->remote < 0 ? b->next_connect : b->snapshot_deadline) - net_now_ms();
            if (remaining <= 0) {
                if (b->remote >= 0) disconnect_remote(b);
                continue;
            }
            timeout = (int)remaining;
        }

        struct epoll_event event;
        int n = epoll_wait(b->poll, &event, 1, timeout);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return;
        if (n == 0) continue;
        if (event.data.fd == b->local) {
            if (on_command(b) < 0) return;
        } else if (event.data.fd == b->remote && on_update(b) < 0) {
            return;
        }
    }
}

static u16 parse_port(const char *text)
{
    unsigned value = 0;
    while (*text) {
        if (*text < '0' || *text > '9') return 0;
        value = value * 10 + (unsigned)(*text++ - '0');
        if (value > 65535) return 0;
    }
    return (u16)value;
}

static const char *msg_secret(char **env)
{
    const char prefix[] = "PUNOS_MSG_SECRET=";
    for (; *env; env++) {
        size_t i = 0;
        while (prefix[i] && (*env)[i] == prefix[i]) i++;
        if (!prefix[i]) return *env + i;
    }
    return "";
}

int main(int argc, char **argv, char **envp)
{
    static struct Bridge b;
    const char *secret = msg_secret(envp);
    if ((argc != 3 && argc != 4) || !ws_valid_host(argv[1]) || !(b.port = parse_port(argv[2])) ||
        !*secret) {
        static const char usage[] =
            "Usage: netbro-client IPV4 PORT [BROUK_SOCKET] (set PUNOS_MSG_SECRET)\n";
        write(STDERR_FILENO, usage, sizeof(usage) - 1);
        return 2;
    }
    const char *path = argc == 4 ? argv[3] : DEFAULT_SOCKET;
    b.host = argv[1];
    b.remote = -1;
    b.poll = epoll_create1(EPOLL_CLOEXEC);
    if (b.poll < 0) return 1;
    for (;;) {
        b.local = local_connect(path, secret);
        if (b.local >= 0) {
            if (watch(b.poll, b.local) < 0) return 1;
            bridge_loop(&b);
            close(b.local);
            disconnect_remote(&b);
        }
        const struct timespec delay = {.tv_sec = RETRY_MS / 1000};
        nanosleep(&delay, 0);
    }
}
