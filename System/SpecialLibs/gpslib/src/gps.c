#include <special/gps.h>
#include <punos/syscall/syscall.h>

static u16 network_port(u16 port)
{
    return (u16)((port << 8) | (port >> 8));
}

static void reset_buffer(GpsReceiver *receiver)
{
    receiver->length = 0;
    receiver->collecting = false;
}

static ErrorCode disconnect_client(GpsReceiver *receiver)
{
    ErrorCode result = CORE_OK;

    if (receiver->client_fd >= 0) {
        if (close(receiver->client_fd) < 0)
            result = core_error_from_errno(errno);

        receiver->client_fd = -1;
    }

    reset_buffer(receiver);
    return result;
}

ErrorCode gps_receiver_open(
    GpsReceiver *receiver,
    u16 port)
{
    if (receiver == NULL || port == 0)
        return CORE_INVALID_ARGUMENT;

    receiver->listen_fd = -1;
    receiver->client_fd = -1;
    reset_buffer(receiver);

    i32 fd = socket(
        AF_INET,
        SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
        0
    );

    if (fd < 0)
        return core_error_from_errno(errno);

    i32 reuse = 1;

    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
                   &reuse, sizeof(reuse)) < 0) {
        ErrorCode error = core_error_from_errno(errno);
        close(fd);
        return error;
    }

    struct sockaddr_in address = {0};

    address.sin_family = AF_INET;
    address.sin_port = network_port(port);
    address.sin_addr.s_addr = 0;

    if (bind(fd, (const struct sockaddr *)&address,
             sizeof(address)) < 0) {
        ErrorCode error = core_error_from_errno(errno);
        close(fd);
        return error;
    }

    if (listen(fd, 1) < 0) {
        ErrorCode error = core_error_from_errno(errno);
        close(fd);
        return error;
    }

    receiver->listen_fd = fd;

    return CORE_OK;
}

ErrorCode gps_receiver_accept(GpsReceiver *receiver)
{
    if (receiver == NULL)
        return CORE_INVALID_ARGUMENT;

    if (receiver->listen_fd < 0 ||
        receiver->client_fd >= 0)
        return CORE_INVALID_STATE;

    i32 fd = accept4(
        receiver->listen_fd,
        NULL,
        NULL,
        SOCK_NONBLOCK | SOCK_CLOEXEC
    );

    if (fd < 0)
        return core_error_from_errno(errno);

    receiver->client_fd = fd;
    reset_buffer(receiver);

    return CORE_OK;
}

ErrorCode gps_receiver_read_sentence(
    GpsReceiver *receiver,
    char *out_sentence,
    usize *out_length)
{
    if (receiver == NULL ||
        out_sentence == NULL ||
        out_length == NULL)
        return CORE_INVALID_ARGUMENT;

    *out_length = 0;

    if (receiver->client_fd < 0)
        return CORE_INVALID_STATE;

    /*
     * Limit work per call so a continuous stream
     * cannot monopolize the service event loop.
     */
    for (usize i = 0; i < 1024; i++) {
        char byte;

        ssize_t count = recv(
            receiver->client_fd,
            &byte,
            1,
            0
        );

        if (count < 0) {
            ErrorCode error = core_error_from_errno(errno);

            if (error == CORE_WOULD_BLOCK ||
                error == CORE_INTERRUPTED)
                return error;

            return error;
        }

        if (count == 0) {
            return CORE_NOT_FOUND;
        }

        /* Start or resynchronize a sentence. */
        if (byte == '$') {
            receiver->length = 0;
            receiver->collecting = true;
        }

        if (!receiver->collecting)
            continue;

        if (receiver->length >= GPS_NMEA_MAX_LENGTH) {
            reset_buffer(receiver);
            continue;
        }

        receiver->buffer[receiver->length++] = byte;

        if (byte == '\n') {
            for (usize j = 0; j < receiver->length; j++)
                out_sentence[j] = receiver->buffer[j];

            *out_length = receiver->length;

            reset_buffer(receiver);
            return CORE_OK;
        }
    }

    return CORE_WOULD_BLOCK;
}

ErrorCode gps_receiver_read(
    GpsReceiver *receiver,
    GpsReadStatus *out_status,
    GpsFix *out_fix)
{
    if (receiver == NULL ||
        out_status == NULL ||
        out_fix == NULL)
        return CORE_INVALID_ARGUMENT;

    char sentence[GPS_NMEA_MAX_LENGTH];
    usize length = 0;

    ErrorCode error = gps_receiver_read_sentence(
        receiver, sentence, &length
    );

    if (error != CORE_OK)
        return error;

    return gps_parse_nmea(
        sentence, length, out_status, out_fix
    );
}

ErrorCode gps_receiver_close(GpsReceiver *receiver)
{
    if (receiver == NULL)
        return CORE_INVALID_ARGUMENT;

    ErrorCode result = disconnect_client(receiver);

    if (receiver->listen_fd >= 0) {
        if (close(receiver->listen_fd) < 0) {
            if (result == CORE_OK)
                result = core_error_from_errno(errno);
        }

        receiver->listen_fd = -1;
    }

    return result;
}

ErrorCode gps_receiver_get_listener_fd(
    const GpsReceiver *receiver,
    i32 *out_fd)
{
    if (receiver == NULL || out_fd == NULL)
        return CORE_INVALID_ARGUMENT;

    if (receiver->listen_fd < 0)
        return CORE_INVALID_STATE;

    *out_fd = receiver->listen_fd;
    return CORE_OK;
}

ErrorCode gps_receiver_get_client_fd(
    const GpsReceiver *receiver,
    i32 *out_fd)
{
    if (receiver == NULL || out_fd == NULL)
        return CORE_INVALID_ARGUMENT;

    if (receiver->client_fd < 0)
        return CORE_INVALID_STATE;

    *out_fd = receiver->client_fd;
    return CORE_OK;
}

ErrorCode gps_receiver_disconnect(
    GpsReceiver *receiver)
{
    if (receiver == NULL)
        return CORE_INVALID_ARGUMENT;

    return disconnect_client(receiver);
}
