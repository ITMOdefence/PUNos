#include <locationserv/wire.h>
#include <special/ipc.h>
#include <sys/eventloop.h>
#include <sys/time.h>
#include <punos/syscall/syscall.h>

static void print(const char *text)
{
    usize length = 0;

    while (text[length])
        length++;

    (void)write(STDOUT_FILENO, text, length);
}

static void print_number(i64 value)
{
    char digits[24];
    usize count = 0;

    if (value < 0) {
        print("-");
        value = -value;
    }

    do {
        digits[count++] = '0' + value % 10;
        value /= 10;
    } while (value);

    while (count)
        (void)write(
            STDOUT_FILENO,
            &digits[--count],
            1);
}

static u64 read_le(const u8 *bytes, usize size)
{
    u64 value = 0;

    for (usize i = 0; i < size; ++i)
        value |= (u64)bytes[i] << (8 * i);

    return value;
}

static void print_snapshot(
    const u8 *bytes,
    usize size)
{
    if (size != LOC_FIX_SIZE) {
        print("[LOC] Invalid snapshot size\n");
        return;
    }

    if (bytes[0] == LOC_STATE_DISCONNECTED) {
        print("[LOC] DISCONNECTED\n");
        return;
    }

    if (bytes[0] == LOC_STATE_NO_FIX) {
        print("[LOC] NO_FIX\n");
        return;
    }

    if (bytes[0] != LOC_STATE_VALID) {
        print("[LOC] Unknown state\n");
        return;
    }

    print("[LOC] VALID latitude_e7=");
    print_number((i32)read_le(bytes + 10, 4));

    print(" longitude_e7=");
    print_number((i32)read_le(bytes + 14, 4));

    if (bytes[1]) {
        print(" altitude_mm=");
        print_number((i32)read_le(bytes + 18, 4));
    }

    print(" satellites=");
    print_number(read_le(bytes + 22, 4));

    print("\n");
}

static void print_direction(
    const u8 *bytes,
    usize size)
{
    if (size != LOC_DIRECTION_SIZE) {
        print("[DIR] Invalid snapshot size\n");
        return;
    }

    if (bytes[0] == LOC_STATE_DISCONNECTED) {
        print("[DIR] DISCONNECTED\n");
        return;
    }

    if (bytes[0] == LOC_STATE_NO_FIX) {
        print("[DIR] NO_DATA\n");
        return;
    }

    if (bytes[0] != LOC_STATE_VALID) {
        print("[DIR] Unknown state\n");
        return;
    }

    print("[DIR] VALID x=");
    print_number((i32)read_le(bytes + 9, 4));

    print(" y=");
    print_number((i32)read_le(bytes + 13, 4));

    print(" z=");
    print_number((i32)read_le(bytes + 17, 4));

    u32 heading = (u32)read_le(bytes + 21, 4);

    print(" heading=");
    print_number(heading / 100);
    print(".");

    if (heading % 100 < 10)
        print("0");

    print_number(heading % 100);
    print(" deg\n");
}

static void handle_message(const IpcMessage *message)
{
    const u8 *bytes = message->payload.data;
    usize size = message->payload.size;

    switch (message->type) {
    case LOC_GET_FIX_RESULT:
        print("[LOC] GET_FIX_RESULT\n");

        if (size != LOC_FIX_RESULT_SIZE) {
            print("[LOC] Invalid result size\n");
            break;
        }

        if (read_le(bytes, 4) != CORE_OK) {
            print("[LOC] GET_FIX failed\n");
            break;
        }

        print_snapshot(bytes + 4, size - 4);
        break;

    case LOC_SUBSCRIBE_RESULT:
        if (size == 4 &&
            read_le(bytes, 4) == CORE_OK)
            print("[LOC] Subscribed successfully\n");
        else
            print("[LOC] Subscription failed\n");

        break;

    case LOC_UPDATE:
        print_snapshot(bytes, size);
        break;

    case LOC_FIX_LOST:
        print("[LOC] FIX_LOST\n");
        print_snapshot(bytes, size);
        break;

    case LOC_GET_DIRECTION_RESULT:
        print("[DIR] GET_DIRECTION_RESULT\n");

        if (size != LOC_DIRECTION_RESULT_SIZE) {
            print("[DIR] Invalid result size\n");
            break;
        }

        if (read_le(bytes, 4) != CORE_OK) {
            print("[DIR] GET_DIRECTION failed\n");
            break;
        }

        print_direction(bytes + 4, size - 4);
        break;

    case LOC_SUBSCRIBE_DIRECTION_RESULT:
        if (size == 4 &&
            read_le(bytes, 4) == CORE_OK)
            print("[DIR] Subscribed successfully\n");
        else
            print("[DIR] Subscription failed\n");

        break;

    case LOC_DIRECTION_UPDATE:
        print_direction(bytes, size);
        break;

    case LOC_DIRECTION_LOST:
        print("[DIR] DIRECTION_LOST\n");
        print_direction(bytes, size);
        break;

    default:
        print("[LOC] Unexpected message type=");
        print_number(message->type);
        print("\n");
        break;
    }
}

int main(int argc, char **argv, char **envp)
{
    (void)argc;
    (void)argv;
    (void)envp;

    EventLoopHandle loop = NULL;

    if (eventloop_create(&loop) != CORE_OK)
        return 1;

    const char path[] =
        "/run/punos/locationserv.sock";

    String endpoint = {
        (char *)path,
        sizeof(path) - 1
    };

    Deadline deadline;

    if (time_deadline_after(20000, &deadline)
        != CORE_OK) {
        (void)eventloop_close(&loop);
        return 1;
    }

    print("[LOC] Waiting for locationserv\n");

    for (;;) {
        bool expired;

        if (time_deadline_expired(
                deadline, &expired) != CORE_OK ||
            expired)
            break;

        IpcConnectionHandle connection = NULL;

        if (ipc_connection_begin_connect(
                &endpoint, &connection) != CORE_OK) {
            DurationMs remaining = 0; (void)time_sleep(100, &remaining);
            continue;
        }

        i32 fd;
        EventSourceId source = 0;

        if (ipc_connection_get_fd(
                connection, &fd) != CORE_OK ||
            eventloop_add_fd(
                loop, fd,
                EVENT_READABLE | EVENT_WRITABLE,
                &source) != CORE_OK) {

            (void)ipc_connection_close(&connection);
            break;
        }

        bool connected = false;
        bool sent = false;

        for (;;) {
            if (!connected &&
                (time_deadline_expired(
                    deadline, &expired) != CORE_OK ||
                 expired))
                break;

            Event events[4];
            usize count;

            ErrorCode error = eventloop_wait(
                loop, events, 4, 100, &count);

            if (error == CORE_INTERRUPTED)
                continue;

            if (error != CORE_OK)
                break;

            if (!connected) {
                IpcConnectionState state;

                if (count == 0)
                    continue;

                if (ipc_connection_finish_connect(
                        connection, &state) != CORE_OK)
                    break;

                if (state != IPC_CONNECTION_STATE_OPEN)
                    continue;

                connected = true;

                print("[LOC] Connected to locationserv\n");
            }

            if (!sent) {
                IpcMessage get_fix = {
                    LOC_GET_FIX, {NULL, 0}
                };

                u8 version[2] = {
                    LOC_PROTOCOL_VERSION, 0
                };

                IpcMessage subscribe = {
                    LOC_SUBSCRIBE, {version, 2}
                };

                IpcMessage get_direction = {
                    LOC_GET_DIRECTION, {NULL, 0}
                };

                IpcMessage subscribe_direction = {
                    LOC_SUBSCRIBE_DIRECTION, {version, 2}
                };

                if (ipc_connection_send(
                        connection, &get_fix) != CORE_OK ||
                    ipc_connection_send(
                        connection, &subscribe) != CORE_OK ||
                    ipc_connection_send(
                        connection, &get_direction) != CORE_OK ||
                    ipc_connection_send(
                        connection, &subscribe_direction) != CORE_OK)
                    break;

                sent = true;
            }

            bool pending;

            if (ipc_connection_flush(
                    connection, &pending) != CORE_OK)
                break;

            if (eventloop_update_fd(
                    loop, source,
                    EVENT_READABLE |
                    (pending ? EVENT_WRITABLE : 0))
                != CORE_OK)
                break;

            bool failed = false;

            for (usize i = 0; i < 64; ++i) {
                IpcReceiveStatus status;
                IpcMessage message = {0};

                error = ipc_connection_receive(
                    connection, &status, &message);

                if (error == CORE_INTERRUPTED)
                    continue;

                if (error != CORE_OK ||
                    status == IPC_RECEIVE_STATUS_PEER_CLOSED) {
                    failed = true;
                    break;
                }

                if (status == IPC_RECEIVE_STATUS_NO_MESSAGE)
                    break;

                handle_message(&message);

                (void)ipc_message_destroy(&message);
            }

            if (failed)
                break;
        }

        (void)eventloop_remove_source(loop, source);
        (void)ipc_connection_close(&connection);

        if (connected) {
            print("[LOC] Service disconnected\n");
            break;
        }

        DurationMs remaining = 0; (void)time_sleep(100, &remaining);
    }

    (void)eventloop_close(&loop);

    print("[LOC] Probe stopped\n");
    return 1;
}
