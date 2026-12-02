#ifndef NETBRO_CLIENT_IO_H
#define NETBRO_CLIENT_IO_H

#include <punos/syscall/types.h>

#define IO_TIMEOUT_MS 5000

/* Nonblocking stream sockets. All calls in an operation share a monotonic
 * deadline. Read/write return zero after transferring the entire buffer. */
i64 net_now_ms(void);
i64 net_deadline(void);
int net_wait_ready(int fd, u32 events, i64 deadline);
int net_read_exact(int fd, void *buffer, size_t length, i64 deadline);
int net_write_all(int fd, const void *buffer, size_t length, i64 deadline);

#endif
