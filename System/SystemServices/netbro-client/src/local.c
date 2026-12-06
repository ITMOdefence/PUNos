#include "local.h"
#include "io.h"
#include <punos/syscall/syscall.h>

/* msgserv v1 uses the eight-byte IPC header from its pinned PUNos revision.
 * All integers (including the outer frame header) are little-endian. */
enum {
    BIND = 1, BIND_RESULT = 2,
    SUBSCRIBE = 3, SUBSCRIBE_RESULT = 4,
    PUBLISH = 7, PUBLISH_RESULT = 8, EVENT = 20,
    VERSION = 1, HEADER = 8, MAX_ID = 64, MAX_SECRET = 128, MAX_TOPIC = 128
};
static const char app_id[] = "netbro-client";
static const char commands[] = "netbro.commands";
static const char updates[] = "netbro.updates";

static u64 read_number(const u8 *p, unsigned width)
{
    u64 value = 0;
    for (unsigned i = 0; i < width; ++i) value |= (u64)p[i] << (8 * i);
    return value;
}

static void write_number(u8 *p, unsigned width, u32 value)
{
    for (unsigned i = 0; i < width; ++i) p[i] = (u8)(value >> (8 * i));
}

static size_t bounded_length(const char *s, size_t max)
{
    size_t n = 0;
    if (s) while (n <= max && s[n]) ++n;
    return n;
}

static size_t write_text(u8 *p, const char *text, size_t size)
{
    write_number(p, 2, (u32)size);
    for (size_t i = 0; i < size; ++i) p[2 + i] = (u8)text[i];
    return 2 + size;
}

static int matches(const u8 *p, const char *text, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        if (p[i] != (u8)text[i]) return 0;
    }
    return 1;
}

static void set_header(u8 *p, u32 type, size_t size)
{
    write_number(p, 4, (u32)size);
    write_number(p + 4, 4, type);
}

static int read_frame(int fd, u32 *type, u8 *body, size_t cap,
                      size_t *size, i64 deadline)
{
    u8 header[HEADER];
    if (net_read_exact(fd, header, sizeof(header), deadline) < 0) return -1;
    *size = (size_t)read_number(header, 4);
    *type = (u32)read_number(header + 4, 4);
    if (*size > cap) return -1;
    return net_read_exact(fd, body, *size, deadline);
}

static int bind_and_subscribe(int fd, const char *secret, size_t secret_len)
{
    u8 frame[HEADER + 2 + 2 + sizeof(app_id) - 1 + 2 + MAX_SECRET];
    size_t size = HEADER;
    i64 deadline = net_deadline();
    u32 type;

    write_number(frame + size, 2, VERSION);
    size += 2;
    size += write_text(frame + size, app_id, sizeof(app_id) - 1);
    size += write_text(frame + size, secret, secret_len);
    set_header(frame, BIND, size - HEADER);
    if (net_write_all(fd, frame, size, deadline) < 0 ||
        read_frame(fd, &type, frame, sizeof(frame), &size, deadline) < 0 ||
        type != BIND_RESULT || size != 4 + 2 + sizeof(app_id) - 1 + 8 ||
        read_number(frame, 4) != 0 ||
        read_number(frame + 4, 2) != sizeof(app_id) - 1 ||
        !matches(frame + 6, app_id, sizeof(app_id) - 1) ||
        read_number(frame + size - 8, 8) == 0) return -1;

    write_number(frame + HEADER, 2, VERSION);
    size = HEADER + 2 + write_text(frame + HEADER + 2, commands,
                                   sizeof(commands) - 1);
    set_header(frame, SUBSCRIBE, size - HEADER);
    if (net_write_all(fd, frame, size, deadline) < 0 ||
        read_frame(fd, &type, frame, sizeof(frame), &size, deadline) < 0 ||
        type != SUBSCRIBE_RESULT || size != 4 || read_number(frame, 4) != 0)
        return -1;
    return 0;
}

int local_connect(const char *path, const char *secret)
{
    struct sockaddr_un address;
    size_t path_len = bounded_length(path, sizeof(address.sun_path) - 1);
    size_t secret_len = bounded_length(secret, MAX_SECRET);
    if (!path_len || path_len >= sizeof(address.sun_path) ||
        !secret_len || secret_len > MAX_SECRET) return -1;

    address.sun_family = AF_UNIX;
    for (size_t i = 0; i <= path_len; ++i) address.sun_path[i] = path[i];
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    if (connect(fd, (const struct sockaddr *)&address,
                (socklen_t)(sizeof(address.sun_family) + path_len + 1)) < 0 ||
        bind_and_subscribe(fd, secret, secret_len) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int local_publish(int fd, const char *data, size_t len)
{
    u8 prefix[HEADER + 2 + 2 + sizeof(updates) - 1 + 4];
    i64 deadline = net_deadline();
    if (!data || len > LOCAL_MAX_PAYLOAD) return -1;
    set_header(prefix, PUBLISH, sizeof(prefix) - HEADER + len);
    write_number(prefix + HEADER, 2, VERSION);
    write_text(prefix + HEADER + 2, updates, sizeof(updates) - 1);
    write_number(prefix + sizeof(prefix) - 4, 4, (u32)len);
    if (net_write_all(fd, prefix, sizeof(prefix), deadline) < 0) return -1;
    return net_write_all(fd, data, len, deadline);
}

int local_receive(int fd, char *data, size_t cap, size_t *len)
{
    /* sender ID, sender's app, topic, per-topic sequence, payload */
    u8 frame[8 + 2 + MAX_ID + 2 + MAX_TOPIC + 8 + 4 + LOCAL_MAX_PAYLOAD];
    size_t size;
    u32 type;
    if (!data || !cap || !len) return -1;
    *len = 0;
    if (read_frame(fd, &type, frame, sizeof(frame), &size, net_deadline()) < 0)
        return -1;
    if (type == PUBLISH_RESULT) {
        /* Success contains delivered and dropped u16 counts. Rejoin on
         * overflow so a subscriber that missed an update gets a snapshot. */
        return size == 8 && read_number(frame, 4) == 0 &&
               read_number(frame + 6, 2) == 0 ? 0 : -1;
    }
    if (type != EVENT || size < 8 + 2 || !read_number(frame, 8)) return -1;
    size_t app_len = (size_t)read_number(frame + 8, 2);
    size_t pos = 8 + 2 + app_len;
    if (!app_len || app_len > MAX_ID || size < pos + 2) return -1;
    size_t topic_len = (size_t)read_number(frame + pos, 2);
    pos += 2;
    if (topic_len != sizeof(commands) - 1 || size < pos + topic_len + 8 + 4 ||
        !matches(frame + pos, commands, topic_len)) return -1;
    pos += topic_len;
    if (!read_number(frame + pos, 8)) return -1;
    size_t body_len = (size_t)read_number(frame + pos + 8, 4);
    pos += 8 + 4;
    if (body_len != size - pos || body_len > LOCAL_MAX_PAYLOAD || body_len >= cap)
        return -1;
    for (size_t i = 0; i < body_len; ++i) data[i] = (char)frame[pos + i];
    data[body_len] = '\0';
    *len = body_len;
    return 1;
}
