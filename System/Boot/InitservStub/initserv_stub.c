#include <punos/syscall/syscall.h>

/*
 * Smoke-test stand-in for /punos/bin/initserv. It runs every self-test packaged
 * in the initramfs, reports each result on the console and then stays alive.
 */

struct SelfTest {
    const char *path;
    const char *passed;
    const char *failed;
};

static const struct SelfTest self_tests[] = {
    { "/punos/bin/syscall-selftest",
      "PUNos initserv stub: syscall self-test passed\n",
      "PUNos initserv stub: syscall self-test failed\n" },
    { "/punos/bin/libcore-selftest",
      "PUNos initserv stub: libcore self-test passed\n",
      "PUNos initserv stub: libcore self-test failed\n" },
    { "/punos/bin/libmath-selftest",
      "PUNos initserv stub: libmath self-test passed\n",
      "PUNos initserv stub: libmath self-test failed\n" },
    { "/punos/bin/libmem-selftest",
      "PUNos initserv stub: libmem self-test passed\n",
      "PUNos initserv stub: libmem self-test failed\n" },
    { "/punos/bin/libstr-selftest",
      "PUNos initserv stub: libstr self-test passed\n",
      "PUNos initserv stub: libstr self-test failed\n" },
    { "/punos/bin/libfile-selftest",
      "PUNos initserv stub: libfile self-test passed\n",
      "PUNos initserv stub: libfile self-test failed\n" },
    { "/punos/bin/libtime-selftest",
      "PUNos initserv stub: libtime self-test passed\n",
      "PUNos initserv stub: libtime self-test failed\n" },
    { "/punos/bin/libprocess-selftest",
      "PUNos initserv stub: libprocess self-test passed\n",
      "PUNos initserv stub: libprocess self-test failed\n" },
    { "/punos/bin/libthread-selftest",
      "PUNos initserv stub: libthread self-test passed\n",
      "PUNos initserv stub: libthread self-test failed\n" },
    { "/punos/bin/libsync-selftest",
      "PUNos initserv stub: libsync self-test passed\n",
      "PUNos initserv stub: libsync self-test failed\n" },
    { "/punos/bin/libeventloop-selftest",
      "PUNos initserv stub: libeventloop self-test passed\n",
      "PUNos initserv stub: libeventloop self-test failed\n" },
    { "/punos/bin/libinputdevice-selftest",
      "PUNos initserv stub: libinputdevice self-test passed\n",
      "PUNos initserv stub: libinputdevice self-test failed\n" },
    { "/punos/bin/libv4l2-selftest",
      "PUNos initserv stub: libv4l2 self-test passed\n",
      "PUNos initserv stub: libv4l2 self-test failed\n" },
    { "/punos/bin/ipc-selftest",
      "PUNos initserv stub: ipc self-test passed\n",
      "PUNos initserv stub: ipc self-test failed\n" },
    { "/punos/bin/log-selftest",
      "PUNos initserv stub: log self-test passed\n",
      "PUNos initserv stub: log self-test failed\n" },
    { "/punos/bin/input-selftest",
      "PUNos initserv stub: input self-test passed\n",
      "PUNos initserv stub: input self-test failed\n" },
    { "/punos/bin/camera-selftest",
      "PUNos initserv stub: camera self-test passed\n",
      "PUNos initserv stub: camera self-test failed\n" },
};

static size_t text_length(const char *text)
{
    size_t length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    return length;
}

static void print(const char *text)
{
    (void)write(STDERR_FILENO, text, text_length(text));
}

static i32 run_self_test(const char *path)
{
    char *const test_argv[] = { (char *)path, 0 };
    char *const empty_env[] = { 0 };
    pid_t child;
    i32 status = -1;

    child = fork();
    if (child == 0) {
        (void)execve(path, test_argv, empty_env);
        exit(126);
    }
    return child > 0 && waitpid(child, &status, 0) == child && status == 0;
}

static pid_t start_service(char *const args[], char *const environment[])
{
    pid_t pid = fork();
    if (pid == 0) {
        (void)execve(args[0], args, environment);
        print("PUNos initserv stub: exec failed for ");
        print(args[0]);
        print("\n");
        exit(126);
    }
    return pid;
}

/* Lines contain the server IPv4 address, port and generated environment
 * entry. The image builder validates them before packaging this file. */
static int load_netbro_config(char *buffer, size_t capacity, char *args[],
                              char *environment[])
{
    int fd = open("/punos/config/netbro-client.conf", O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    size_t size = 0;
    while (size < capacity) {
        ssize_t n = read(fd, buffer + size, capacity - size);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            (void)close(fd);
            return -1;
        }
        if (n == 0) break;
        size += (size_t)n;
    }
    (void)close(fd);
    if (!size || size >= capacity) return -1;
    if (buffer[size - 1] == '\n') --size;
    buffer[size] = '\0';

    char *fields[3] = {buffer, 0, 0};
    unsigned int count = 1;
    for (size_t i = 0; i < size; ++i) {
        if (!buffer[i]) return -1;
        if (buffer[i] == '\n') {
            if (count == 3) return -1;
            buffer[i] = '\0';
            fields[count++] = buffer + i + 1;
        }
    }
    if (count != 3 || !*fields[0] || !*fields[1] || !*fields[2]) return -1;
    args[1] = fields[0];
    args[2] = fields[1];
    environment[0] = fields[2];
    return 1;
}

static void supervise_optional(pid_t *pid, char *const args[],
                               char *const environment[])
{
    i32 status;
    if (*pid > 0 && waitpid(*pid, &status, WNOHANG) != *pid) return;
    *pid = start_service(args, environment);
}

int main(int argc, char **argv, char **envp)
{
    static const struct timespec delay = { .tv_sec = 60, .tv_nsec = 0 };
    static const struct timespec network_delay = { .tv_sec = 1, .tv_nsec = 0 };
    char config[128];
    char *client_args[] = { (char *)"/punos/bin/netbro-client", 0, 0, 0 };
    char *client_env[] = { 0, 0 };
    char *msgserv_args[] = { (char *)"/punos/bin/msgserv", 0 };
    char *empty_env[] = { 0 };
    pid_t msgserv_pid = 0, client_pid = 0;
    size_t index;

    (void)argc;
    (void)argv;
    (void)envp;
    print("PUNos initserv stub: smoke-test process is running\n");
    for (index = 0; index < sizeof(self_tests) / sizeof(self_tests[0]); ++index) {
        if (run_self_test(self_tests[index].path)) {
            print(self_tests[index].passed);
        } else {
            print(self_tests[index].failed);
        }
    }
    int networked = load_netbro_config(config, sizeof(config), client_args, client_env);
    if (networked > 0) print("PUNos initserv stub: starting msgserv and netbro-client\n");
    if (networked < 0) print("PUNos initserv stub: invalid NetBro client config\n");
    for (;;) {
        if (networked > 0) {
            supervise_optional(&msgserv_pid, msgserv_args, empty_env);
            supervise_optional(&client_pid, client_args, client_env);
        }
        (void)nanosleep(networked > 0 ? &network_delay : &delay, 0);
    }
}
