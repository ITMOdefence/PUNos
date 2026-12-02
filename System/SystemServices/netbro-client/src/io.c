#include "io.h"
#include <punos/syscall/syscall.h>

i64 net_now_ms(void)
{
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) < 0) return -1;
    return time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

/* Called only when a nonblocking syscall would block. The same deadline
 * covers every partial transfer in a handshake or a fragmented message. */
int net_wait_ready(int fd, u32 events, i64 deadline)
{
    struct epoll_event event;
    event.events = events;
    event.data.u64 = (u32)fd;
    int poll_fd = epoll_create1(EPOLL_CLOEXEC);
    if (poll_fd < 0) return -1;
    int result = epoll_ctl(poll_fd, EPOLL_CTL_ADD, fd, &event);
    if (result == 0) {
        do {
            i64 now = net_now_ms();
            if (now < 0 || now >= deadline) {
                result = 0;
                break;
            }
            result = epoll_wait(poll_fd, &event, 1, (int)(deadline - now));
        } while (result < 0 && errno == EINTR);
    }
    close(poll_fd);
    return result == 1 ? 0 : -1;
}

static int transfer(int fd, u8 *bytes, size_t length, int sending, i64 deadline)
{
    while (length > 0) {
        i64 now = net_now_ms();
        if (now < 0 || now >= deadline) return -1;
        ssize_t count = sending ? send(fd, bytes, length, MSG_NOSIGNAL)
                                : recv(fd, bytes, length, 0);
        if (count > 0) {
            bytes += count;
            length -= (size_t)count;
        } else if (count < 0 && errno == EAGAIN) {
            if (net_wait_ready(fd, sending ? EPOLLOUT : EPOLLIN, deadline) < 0) return -1;
        } else if (count == 0 || errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

i64 net_deadline(void)
{
    i64 now = net_now_ms();
    return now < 0 ? 0 : now + IO_TIMEOUT_MS;
}

int net_read_exact(int fd, void *buffer, size_t length, i64 deadline)
{
    return transfer(fd, buffer, length, 0, deadline);
}

int net_write_all(int fd, const void *buffer, size_t length, i64 deadline)
{
    return transfer(fd, (u8 *)buffer, length, 1, deadline);
}
