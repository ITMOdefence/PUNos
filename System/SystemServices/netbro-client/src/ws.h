#ifndef NETBRO_CLIENT_WS_H
#define NETBRO_CLIENT_WS_H

#include <punos/syscall/types.h>

/* NetBro server limits, in bytes before the local NUL terminator. */
#define WS_MAX_COMMAND 4096
#define WS_MAX_REPLY (128 * 320 + 512)

int ws_valid_host(const char *host);
int ws_connect(const char *host, u16 port);
int ws_send_text(int fd, const char *data, size_t length);
/* After read readiness: 1 for a complete message, 0 for a control frame,
 * -1 for disconnect, timeout or protocol error. The caller owns the fd. */
int ws_receive(int fd, char *data, size_t capacity, size_t *length);

#endif
