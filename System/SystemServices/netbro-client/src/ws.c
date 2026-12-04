#include "ws.h"
#include "io.h"
#include <punos/syscall/syscall.h>

#define HTTP_LIMIT 4096

static int random_bytes(u8 *out, size_t size)
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return -1;
    while (size > 0) {
        ssize_t count = read(fd, out, size);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            close(fd);
            return -1;
        }
        out += count;
        size -= (size_t)count;
    }
    close(fd);
    return 0;
}

static void base64(const u8 *data, size_t length, char *out)
{
    static const char digits[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < length; i += 3) {
        u32 value = (u32)data[i] << 16;
        if (i + 1 < length) value |= (u32)data[i + 1] << 8;
        if (i + 2 < length) value |= data[i + 2];
        *out++ = digits[value >> 18];
        *out++ = digits[(value >> 12) & 63];
        *out++ = i + 1 < length ? digits[(value >> 6) & 63] : '=';
        *out++ = i + 2 < length ? digits[value & 63] : '=';
    }
    *out = '\0';
}

static u32 rotate(u32 value, unsigned shift)
{
    return (value << shift) | (value >> (32 - shift));
}

/* RFC 6455 fixes SHA-1's input to 24 base64 characters followed by a
 * 36-byte GUID. The 60-byte message and its padding occupy two blocks. */
static void accept_key(const char key[25], char result[29])
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    u8 input[128];
    for (unsigned i = 0; i < 24; i++) input[i] = (u8)key[i];
    for (unsigned i = 0; i < 36; i++) input[i + 24] = (u8)guid[i];
    input[60] = 0x80;
    for (unsigned i = 61; i < 126; i++) input[i] = 0;
    input[126] = 1;
    input[127] = 224; /* 480 bits, big endian */

    u32 hash[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
    for (unsigned block = 0; block < 128; block += 64) {
        u32 words[80];
        for (unsigned i = 0; i < 16; i++) {
            const u8 *p = input + block + i * 4;
            words[i] = (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
        }
        for (unsigned i = 16; i < 80; i++) {
            words[i] = rotate(words[i-3] ^ words[i-8] ^ words[i-14] ^ words[i-16], 1);
        }
        u32 a = hash[0], b = hash[1], c = hash[2], d = hash[3], e = hash[4];
        for (unsigned i = 0; i < 80; i++) {
            u32 step;
            if (i < 20) step = ((b & c) | (~b & d)) + 0x5a827999u;
            else if (i < 40) step = (b ^ c ^ d) + 0x6ed9eba1u;
            else if (i < 60) step = ((b & c) | (c & d) | (b & d)) + 0x8f1bbcdcu;
            else step = (b ^ c ^ d) + 0xca62c1d6u;
            u32 next = rotate(a, 5) + step + e + words[i];
            e = d;
            d = c;
            c = rotate(b, 30);
            b = a;
            a = next;
        }
        hash[0] += a;
        hash[1] += b;
        hash[2] += c;
        hash[3] += d;
        hash[4] += e;
    }
    u8 digest[20];
    for (unsigned i = 0; i < 20; i++) digest[i] = (u8)(hash[i / 4] >> (24 - i % 4 * 8));
    base64(digest, sizeof(digest), result);
}

static int parse_ipv4(const char *host, u8 *bytes)
{
    for (unsigned i = 0; i < 4; i++) {
        unsigned value = 0, digits = 0;
        while (*host >= '0' && *host <= '9') {
            if (++digits > 3) return -1;
            value = value * 10 + (unsigned)(*host++ - '0');
        }
        if (!digits || value > 255 || *host != (i == 3 ? '\0' : '.')) return -1;
        bytes[i] = (u8)value;
        if (i < 3) host++;
    }
    return 0;
}

int ws_valid_host(const char *host)
{
    u8 address[4];
    return host && parse_ipv4(host, address) == 0;
}

static char *append(char *out, const char *text)
{
    while (*text) *out++ = *text++;
    return out;
}

static char *append_port(char *out, u16 port)
{
    char reversed[5];
    unsigned count = 0;
    do {
        reversed[count++] = (char)('0' + port % 10);
        port /= 10;
    } while (port);
    while (count) *out++ = reversed[--count];
    return out;
}

static int equal(const char *begin, const char *end, const char *expected, int fold_case)
{
    while (begin != end && *expected) {
        char c = *begin++;
        if (fold_case && c >= 'A' && c <= 'Z') c = (char)(c + 'a' - 'A');
        if (c != *expected++) return 0;
    }
    return begin == end && !*expected;
}

static int is_space(char c)
{
    return c == ' ' || c == '\t';
}

static int has_token(const char *p, const char *end, const char *token)
{
    while (p < end) {
        while (p < end && is_space(*p)) p++;
        const char *after = p;
        while (after < end && *after != ',') after++;
        const char *trimmed = after;
        while (trimmed > p && is_space(trimmed[-1])) trimmed--;
        if (equal(p, trimmed, token, 1)) return 1;
        p = after == end ? end : after + 1;
    }
    return 0;
}

static int valid_response(char *header, const char *expected_key)
{
    static const char status[] = "HTTP/1.1 101";
    for (unsigned i = 0; i < sizeof(status) - 1; i++) {
        if (header[i] != status[i]) return 0;
    }
    char *p = header + sizeof(status) - 1;
    if (*p != ' ' && *p != '\r') return 0;
    while (*p && *p != '\r') p++;
    if (p[0] != '\r' || p[1] != '\n') return 0;
    p += 2;

    int upgraded = 0, connection = 0, accepted = 0;
    while (*p != '\r') {
        char *name = p;
        while (*p && *p != ':' && *p != '\r') p++;
        if (p == name || *p != ':') return 0;
        char *colon = p++;
        while (is_space(*p)) p++;
        char *value = p;
        while (*p && *p != '\r') p++;
        if (p[0] != '\r' || p[1] != '\n') return 0;
        char *end = p;
        while (end > value && is_space(end[-1])) end--;
        if (equal(name, colon, "upgrade", 1)) {
            upgraded |= has_token(value, end, "websocket");
        } else if (equal(name, colon, "connection", 1)) {
            connection |= has_token(value, end, "upgrade");
        } else if (equal(name, colon, "sec-websocket-accept", 1)) {
            if (accepted || !equal(value, end, expected_key, 0)) return 0;
            accepted = 1;
        } else if (equal(name, colon, "sec-websocket-extensions", 1) ||
                   equal(name, colon, "sec-websocket-protocol", 1)) {
            return 0;
        }
        p += 2;
    }
    return p[1] == '\n' && upgraded && connection && accepted;
}

static int handshake(int fd, const char *host, u16 port, i64 deadline)
{
    u8 nonce[16];
    char key[25], expected[29], request[256], response[HTTP_LIMIT + 1];
    if (random_bytes(nonce, sizeof(nonce)) < 0) return -1;
    base64(nonce, sizeof(nonce), key);
    accept_key(key, expected);
    /* parse_ipv4 bounds the host to 15 bytes. */
    char *p = append(request, "GET / HTTP/1.1\r\nHost: ");
    p = append(p, host);
    *p++ = ':';
    p = append_port(p, port);
    p = append(p, "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: ");
    p = append(p, key);
    p = append(p, "\r\n\r\n");
    if (net_write_all(fd, request, (size_t)(p - request), deadline) < 0) return -1;

    /* Leave even a frame coalesced with the upgrade response in the socket. */
    for (size_t n = 0; n < HTTP_LIMIT; n++) {
        if (net_read_exact(fd, &response[n], 1, deadline) < 0 || !response[n]) return -1;
        if (n >= 3 && response[n-3] == '\r' && response[n-2] == '\n' &&
            response[n-1] == '\r' && response[n] == '\n') {
            response[n + 1] = '\0';
            return valid_response(response, expected) ? 0 : -1;
        }
    }
    return -1;
}

int ws_connect(const char *host, u16 port)
{
    struct sockaddr_in address = {.sin_family = AF_INET};
    if (!host || !port || parse_ipv4(host, (u8 *)&address.sin_addr) < 0) return -1;
    address.sin_port = (u16)((port >> 8) | (port << 8));
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    i64 deadline = net_deadline();
    if (connect(fd, (const struct sockaddr *)&address, sizeof(address)) < 0) {
        int error = 0;
        socklen_t size = sizeof(error);
        if ((errno != EINPROGRESS && errno != EINTR) ||
            net_wait_ready(fd, EPOLLOUT, deadline) < 0 ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) < 0 || error != 0) {
            close(fd);
            return -1;
        }
    }
    if (handshake(fd, host, port, deadline) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_frame(int fd, u8 opcode, const u8 *data, size_t length, i64 deadline)
{
    u8 frame[8 + WS_MAX_COMMAND];
    if (length > WS_MAX_COMMAND) return -1;
    size_t pos = 2;
    frame[0] = (u8)(0x80 | opcode);
    if (length < 126) {
        frame[1] = (u8)(0x80 | length);
    } else {
        frame[1] = 0x80 | 126;
        frame[pos++] = (u8)(length >> 8);
        frame[pos++] = (u8)length;
    }
    u8 *mask = frame + pos;
    if (random_bytes(mask, 4) < 0) return -1;
    pos += 4;
    for (size_t i = 0; i < length; i++) frame[pos++] = data[i] ^ mask[i % 4];
    return net_write_all(fd, frame, pos, deadline);
}

int ws_send_text(int fd, const char *data, size_t length)
{
    return send_frame(fd, 1, (const u8 *)data, length, net_deadline());
}

int ws_receive(int fd, char *data, size_t capacity, size_t *length)
{
    size_t used = 0;
    int fragmented = 0;
    i64 deadline = net_deadline();
    if (!data || !capacity || !length) return -1;
    for (;;) {
        u8 header[2];
        if (net_read_exact(fd, header, 2, deadline) < 0) return -1;
        int final = header[0] & 0x80;
        u8 opcode = header[0] & 15;
        if ((header[0] & 0x70) || (header[1] & 0x80)) return -1;
        size_t size = header[1];
        if (opcode >= 8) {
            u8 control[125];
            if (!final || size > 125 || opcode > 10) return -1;
            if (net_read_exact(fd, control, size, deadline) < 0) return -1;
            if (opcode == 8) {
                if (size != 1) (void)send_frame(fd, 8, control, size, deadline);
                return -1;
            }
            if (opcode == 9 && send_frame(fd, 10, control, size, deadline) < 0) return -1;
            if (!fragmented) return 0;
            continue;
        }
        if (opcode != (fragmented ? 0 : 1)) return -1;
        /* A minimally encoded 64-bit length exceeds NetBro's largest reply. */
        if (size == 127) return -1;
        if (size == 126) {
            u8 ext[2];
            if (net_read_exact(fd, ext, 2, deadline) < 0) return -1;
            size = (size_t)ext[0] << 8 | ext[1];
            if (size < 126) return -1;
        }
        if (size >= capacity - used || size > WS_MAX_REPLY - used) return -1;
        if (net_read_exact(fd, data + used, size, deadline) < 0) return -1;
        used += size;
        if (final) {
            data[used] = '\0';
            *length = used;
            return 1;
        }
        fragmented = 1;
    }
}
