#include <locationserv/protocol.h>
#include <special/gps.h>
#include <special/direction.h>
#include <special/ipc.h>
#include <sys/eventloop.h>
#include <sys/memory.h>
#include <sys/process.h>
#include <sys/string.h>
#include <sys/time.h>
#include <punos/syscall/syscall.h>
#include "../../common/logger.h"
#include "../../common/wire.h"

#ifndef LOC_ENDPOINT
#define LOC_ENDPOINT "/run/punos/locationserv.sock"
#endif

#define LOC_GPS_PORT 9000u
#define LOC_FIX_TIMEOUT_MS 3000u
#define LOC_DIRECTION_TIMEOUT_MS 3000u
#define LOC_TIMER_INTERVAL_MS 250u
#define LOC_MAX_CLIENTS 32u

typedef struct Client {
    MemoryBlock block;
    struct Client *next;
    IpcConnectionHandle connection;
    EventSourceId source;
    bool subscribed;
    bool direction_subscribed;
    bool buffered;
} Client;

typedef struct LocationService {
    EventLoopHandle loop;
    IpcServerHandle server;

    EventSourceId listener;
    EventSourceId gps_listener;
    EventSourceId gps_client;
    EventSourceId timer;

    GpsReceiver gps;
    GpsFix fix;

    DirectionFix direction;
    MonotonicTime direction_timestamp_ms;

    MonotonicTime timestamp_ms;
    u8 state;

    Client *clients;
    usize client_count;

    ServiceLogger logger;
    bool failed;
} LocationService;

static volatile i32 stopping;

static void stop_signal(i32 number)
{
    (void)number;
    stopping = 1;
}

static void close_client(
    LocationService *service,
    Client **link)
{
    Client *client = *link;

    (void)eventloop_remove_source(
        service->loop, client->source);

    (void)ipc_connection_close(
        &client->connection);

    *link = client->next;

    MemoryBlock block = client->block;
    (void)memory_free(&block);

    service->client_count--;
}

static ErrorCode accept_clients(
    LocationService *service)
{
    for (usize i = 0; i < LOC_MAX_CLIENTS && !stopping; ++i) {
        IpcConnectionHandle connection;

        ErrorCode error = ipc_server_accept(
            service->server, &connection);

        if (error == CORE_WOULD_BLOCK ||
            error == CORE_INTERRUPTED)
            return CORE_OK;

        if (error != CORE_OK)
            return error;

        if (service->client_count >= LOC_MAX_CLIENTS) {
            (void)ipc_connection_close(&connection);
            continue;
        }

        MemoryBlock block;

        error = memory_allocate(
            sizeof(Client), &block);

        if (error != CORE_OK) {
            (void)ipc_connection_close(&connection);
            return error;
        }

        Client *client = (Client *)block.data;

        *client = (Client){
            .block = block,
            .connection = connection
        };

        i32 fd;

        error = ipc_connection_get_fd(
            connection, &fd);

        if (error == CORE_OK)
            error = eventloop_add_fd(
                service->loop,
                fd,
                EVENT_READABLE,
                &client->source);

        if (error != CORE_OK) {
            (void)ipc_connection_close(&connection);
            (void)memory_free(&block);
            return error;
        }

        client->next = service->clients;
        service->clients = client;
        service->client_count++;
    }

    return CORE_OK;
}

static ErrorCode queue(
    Client *client,
    u32 type,
    u8 *bytes,
    usize size)
{
    IpcMessage message = {
        type, {bytes, size}
    };

    return ipc_connection_send(
        client->connection, &message);
}

static ErrorCode flush_client(
    LocationService *service,
    Client *client)
{
    bool pending;

    ErrorCode error = ipc_connection_flush(
        client->connection, &pending);

    if (error != CORE_OK)
        return error;

    return eventloop_update_fd(
        service->loop,
        client->source,
        EVENT_READABLE |
        (pending ? EVENT_WRITABLE : 0));
}

static void broadcast(
    LocationService *service,
    u32 type,
    u8 *bytes,
    usize size)
{
    Client **link = &service->clients;

    while (*link) {
        Client *client = *link;
        ErrorCode error = CORE_OK;

        bool direction_message =
            type == LOC_DIRECTION_UPDATE ||
            type == LOC_DIRECTION_LOST;

        if (direction_message
                ? client->direction_subscribed
                : client->subscribed) {
            error = queue(client, type, bytes, size);

            if (error == CORE_OK)
                error = flush_client(service, client);
        }

        if (error != CORE_OK) {
            (void)service_logger_record(
                &service->logger,
                "slow or failed client",
                error);

            close_client(service, link);
        } else {
            link = &client->next;
        }
    }
}

static u8 direction_state(
    const LocationService *service)
{
    if (service->gps.client_fd < 0)
        return LOC_STATE_DISCONNECTED;

    return service->direction.valid
        ? LOC_STATE_VALID
        : LOC_STATE_NO_FIX;
}

static void publish_direction(
    LocationService *service,
    u32 type)
{
    u8 bytes[LOC_DIRECTION_SIZE];

    loc_encode_direction(
        bytes,
        direction_state(service),
        service->direction_timestamp_ms,
        &service->direction);

    broadcast(service, type, bytes, sizeof(bytes));
}

static void invalidate_direction(
    LocationService *service)
{
    bool was_valid = service->direction.valid;

    service->direction = (DirectionFix){0};
    service->direction_timestamp_ms = 0;

    publish_direction(
        service,
        was_valid
            ? LOC_DIRECTION_LOST
            : LOC_DIRECTION_UPDATE);
}

static ErrorCode request(
    LocationService *service,
    Client *client,
    const IpcMessage *message)
{
    u32 result_type;

    ErrorCode error = loc_request_error(
        message, &result_type);

    u8 bytes[
        LOC_FIX_RESULT_SIZE > LOC_DIRECTION_RESULT_SIZE
            ? LOC_FIX_RESULT_SIZE
            : LOC_DIRECTION_RESULT_SIZE];
    usize size = 4;

    if (error == CORE_OK &&
        message->type == LOC_SUBSCRIBE &&
        client->subscribed)
        error = CORE_INVALID_STATE;

    if (error == CORE_OK &&
        message->type == LOC_UNSUBSCRIBE &&
        !client->subscribed)
        error = CORE_INVALID_STATE;

    if (error == CORE_OK &&
        message->type == LOC_SUBSCRIBE_DIRECTION &&
        client->direction_subscribed)
        error = CORE_INVALID_STATE;

    if (error == CORE_OK &&
        message->type == LOC_UNSUBSCRIBE_DIRECTION &&
        !client->direction_subscribed)
        error = CORE_INVALID_STATE;

    if (result_type == LOC_GET_DIRECTION_RESULT) {
        loc_encode_direction_result(
            bytes,
            error,
            direction_state(service),
            service->direction_timestamp_ms,
            &service->direction);

        size = LOC_DIRECTION_RESULT_SIZE;

    } else if (result_type == LOC_GET_FIX_RESULT) {
        loc_encode_result(
            bytes,
            error,
            service->state,
            service->timestamp_ms,
            &service->fix);

        size = LOC_FIX_RESULT_SIZE;
    } else {
        wire_write(bytes, 4, error);
    }

    ErrorCode sent = queue(
        client, result_type, bytes, size);

    if (sent != CORE_OK)
        return sent;

    if (error != CORE_OK)
        return CORE_OK;

    if (message->type == LOC_SUBSCRIBE) {
        loc_encode_fix(
            bytes,
            service->state,
            service->timestamp_ms,
            &service->fix);

        sent = queue(
            client,
            LOC_UPDATE,
            bytes,
            LOC_FIX_SIZE);

        if (sent == CORE_OK)
            client->subscribed = true;

    } else if (message->type == LOC_UNSUBSCRIBE) {
        client->subscribed = false;

    } else if (message->type == LOC_SUBSCRIBE_DIRECTION) {
        loc_encode_direction(
            bytes,
            direction_state(service),
            service->direction_timestamp_ms,
            &service->direction);

        sent = queue(
            client,
            LOC_DIRECTION_UPDATE,
            bytes,
            LOC_DIRECTION_SIZE);

        if (sent == CORE_OK)
            client->direction_subscribed = true;

    } else if (message->type == LOC_UNSUBSCRIBE_DIRECTION) {
        client->direction_subscribed = false;
    }

    return sent;
}

static ErrorCode serve_client(
    LocationService *service,
    Client *client)
{
    client->buffered = true;

    for (usize i = 0; i < 64 && !stopping; ++i) {
        IpcReceiveStatus status;
        IpcMessage message = {0};

        ErrorCode error = ipc_connection_receive(
            client->connection,
            &status,
            &message);

        if (error != CORE_OK)
            return error;

        if (status == IPC_RECEIVE_STATUS_PEER_CLOSED)
            return CORE_NOT_FOUND;

        if (status == IPC_RECEIVE_STATUS_NO_MESSAGE) {
            client->buffered = false;
            break;
        }

        error = request(
            service, client, &message);

        (void)ipc_message_destroy(&message);

        if (error != CORE_OK)
            return error;
    }

    return flush_client(service, client);
}

static void publish_state(
    LocationService *service,
    u32 type)
{
    u8 bytes[LOC_FIX_SIZE];

    loc_encode_fix(
        bytes,
        service->state,
        service->timestamp_ms,
        &service->fix);

    broadcast(service, type, bytes, sizeof(bytes));
}

static void invalidate_fix(
    LocationService *service,
    u8 state)
{
    u8 previous = service->state;

    service->state = state;
    service->fix = (GpsFix){0};
    service->timestamp_ms = 0;

    if (previous != state) {
        publish_state(
            service,
            previous == LOC_STATE_VALID
                ? LOC_FIX_LOST
                : LOC_UPDATE);
    }
}

static ErrorCode watch_gps_listener(
    LocationService *service)
{
    i32 fd;

    ErrorCode error = gps_receiver_get_listener_fd(
        &service->gps, &fd);

    if (error != CORE_OK)
        return error;

    return eventloop_add_fd(
        service->loop,
        fd,
        EVENT_READABLE,
        &service->gps_listener);
}

static void disconnect_gps(
    LocationService *service)
{
    if (service->gps_client) {
        (void)eventloop_remove_source(
            service->loop,
            service->gps_client);

        service->gps_client = 0;
    }

    (void)gps_receiver_disconnect(&service->gps);

    invalidate_direction(service);

    invalidate_fix(
        service, LOC_STATE_DISCONNECTED);

    (void)service_logger_record(
        &service->logger,
        "GPS bridge disconnected",
        CORE_OK);

    if (!service->gps_listener &&
        watch_gps_listener(service) != CORE_OK)
        service->failed = true;
}

static ErrorCode accept_gps(
    LocationService *service)
{
    ErrorCode error = gps_receiver_accept(
        &service->gps);

    if (error == CORE_WOULD_BLOCK ||
        error == CORE_INTERRUPTED)
        return CORE_OK;

    if (error != CORE_OK)
        return error;

    i32 fd;

    error = gps_receiver_get_client_fd(
        &service->gps, &fd);

    if (error == CORE_OK)
        error = eventloop_add_fd(
            service->loop,
            fd,
            EVENT_READABLE,
            &service->gps_client);

    if (error != CORE_OK) {
        (void)gps_receiver_disconnect(&service->gps);
        return error;
    }

    error = eventloop_remove_source(
        service->loop,
        service->gps_listener);

    if (error != CORE_OK)
        return error;

    service->gps_listener = 0;

    invalidate_fix(service, LOC_STATE_NO_FIX);
    publish_direction(service, LOC_DIRECTION_UPDATE);

    (void)service_logger_record(
        &service->logger,
        "GPS bridge connected",
        CORE_OK);

    return CORE_OK;
}

static void read_gps(LocationService *service)
{
    for (usize i = 0; i < 64 && !stopping; ++i) {
        char sentence[GPS_NMEA_MAX_LENGTH];
        usize length = 0;

        ErrorCode error = gps_receiver_read_sentence(
            &service->gps,
            sentence,
            &length);

        if (error == CORE_WOULD_BLOCK ||
            error == CORE_INTERRUPTED)
            return;

        if (error != CORE_OK) {
            disconnect_gps(service);
            return;
        }

        DirectionFix direction = {0};
        DirectionReadStatus direction_status;

        error = direction_parse_nmea(
            sentence,
            length,
            &direction_status,
            &direction);

        if (error != CORE_OK) {
            service->failed = true;
            return;
        }

        if (direction_status == DIRECTION_READ_STATUS_READY) {
            MonotonicTime now;

            error = time_monotonic_now(&now);

            if (error != CORE_OK) {
                service->failed = true;
                return;
            }

            service->direction = direction;
            service->direction_timestamp_ms = now;

            publish_direction(
                service, LOC_DIRECTION_UPDATE);

            continue;
        }

        GpsFix fix = {0};
        GpsReadStatus status;

        error = gps_parse_nmea(
            sentence,
            length,
            &status,
            &fix);

        if (error != CORE_OK) {
            service->failed = true;
            return;
        }

        if (status == GPS_READ_STATUS_NO_FIX) {
            invalidate_fix(
                service, LOC_STATE_NO_FIX);
            continue;
        }

        if (status != GPS_READ_STATUS_FIX_READY)
            continue;

        MonotonicTime now;

        error = time_monotonic_now(&now);

        if (error != CORE_OK) {
            service->failed = true;
            return;
        }

        service->fix = fix;
        service->timestamp_ms = now;
        service->state = LOC_STATE_VALID;

        publish_state(service, LOC_UPDATE);
    }
}

static void check_direction_timeout(
    LocationService *service)
{
    if (!service->direction.valid)
        return;

    MonotonicTime now;

    ErrorCode error = time_monotonic_now(&now);

    if (error != CORE_OK) {
        service->failed = true;
        return;
    }

    if (now - service->direction_timestamp_ms >=
        LOC_DIRECTION_TIMEOUT_MS) {

        invalidate_direction(service);

        (void)service_logger_record(
            &service->logger,
            "Direction measurement expired",
            CORE_TIMEOUT);
    }
}

static void check_fix_timeout(
    LocationService *service)
{
    if (service->state != LOC_STATE_VALID)
        return;

    MonotonicTime now;

    ErrorCode error = time_monotonic_now(&now);

    if (error != CORE_OK) {
        service->failed = true;
        return;
    }

    if (now - service->timestamp_ms >=
        LOC_FIX_TIMEOUT_MS) {

        invalidate_fix(
            service, LOC_STATE_NO_FIX);

        (void)service_logger_record(
            &service->logger,
            "GPS fix expired",
            CORE_TIMEOUT);
    }
}

int main(int argc, char **argv, char **envp)
{
    (void)argv;
    (void)envp;

    if (argc != 1)
        return PROCESS_EXIT_INVALID_ARGUMENT;

    LocationService service = {0};

    service.gps.listen_fd = -1;
    service.gps.client_fd = -1;
    service.state = LOC_STATE_DISCONNECTED;

    int result = PROCESS_EXIT_INITIALIZATION_FAILED;
    ErrorCode error;

    struct sigaction action = {
        .sa_handler = stop_signal
    };

    String endpoint = {
        (char *)LOC_ENDPOINT,
        sizeof(LOC_ENDPOINT) - 1
    };

    if (sigaction(SIGTERM, &action, NULL) != 0 ||
        sigaction(SIGINT, &action, NULL) != 0)
        goto cleanup;

    error = eventloop_create(&service.loop);

    if (error != CORE_OK)
        goto cleanup;

    error = service_logger_open(
        &service.logger,
        service.loop,
        "locationserv");

    if (error != CORE_OK)
        goto cleanup;

    /* Wait for logserv connection. */
    for (usize tries = 0;
         !service.logger.connected &&
         tries < 50 && !stopping;
         ++tries) {

        Event events[4];
        usize count;

        error = eventloop_wait(
            service.loop, events, 4, 100, &count);

        if (error == CORE_INTERRUPTED)
            continue;

        if (error != CORE_OK)
            goto cleanup;

        for (usize i = 0; i < count; ++i) {
            if (events[i].source_id ==
                service.logger.source) {

                error = service_logger_event(
                    &service.logger);

                if (error != CORE_OK)
                    goto cleanup;
            }
        }
    }

    if (!service.logger.connected || stopping)
        goto cleanup;

    /* Start TCP receiver. */
    error = gps_receiver_open(
        &service.gps, LOC_GPS_PORT);

    if (error != CORE_OK) {
        (void)service_logger_record(
            &service.logger,
            "GPS receiver open failed",
            error);
        goto cleanup;
    }

    error = watch_gps_listener(&service);

    if (error != CORE_OK)
        goto cleanup;

    /* Start local IPC server. */
    error = ipc_server_create(
        &endpoint, &service.server);

    if (error != CORE_OK)
        goto cleanup;

    i32 fd;

    error = ipc_server_get_fd(
        service.server, &fd);

    if (error == CORE_OK)
        error = eventloop_add_fd(
            service.loop,
            fd,
            EVENT_READABLE,
            &service.listener);

    if (error != CORE_OK)
        goto cleanup;

    /* Start periodic fix expiration timer. */
    error = eventloop_create_timer(
        service.loop,
        LOC_TIMER_INTERVAL_MS,
        LOC_TIMER_INTERVAL_MS,
        &service.timer);

    if (error != CORE_OK)
        goto cleanup;

    (void)service_logger_record(
        &service.logger,
        "locationserv started",
        CORE_OK);

    result = PROCESS_EXIT_SUCCESS;

    /* Main event loop. */
    while (!stopping && !service.failed) {
        Event events[32];
        usize count;
        bool buffered = false;

        for (Client *c = service.clients;
             c; c = c->next) {
            if (c->buffered)
                buffered = true;
        }

        error = eventloop_wait(
            service.loop,
            events,
            32,
            buffered ? 0 : 100,
            &count);

        if (error == CORE_INTERRUPTED)
            continue;

        if (error != CORE_OK) {
            service.failed = true;
            break;
        }

        check_fix_timeout(&service);
        check_direction_timeout(&service);

        for (usize i = 0;
             i < count && !stopping &&
             !service.failed;
             ++i) {

            EventSourceId source =
                events[i].source_id;

            if (source == service.listener) {
                if (accept_clients(&service)
                    != CORE_OK)
                    service.failed = true;

            } else if (source ==
                       service.gps_listener) {

                if (accept_gps(&service)
                    != CORE_OK)
                    service.failed = true;

            } else if (source ==
                       service.gps_client) {

                read_gps(&service);

            } else if (source == service.timer) {

                check_fix_timeout(&service);
                check_direction_timeout(&service);

            } else if (source ==
                       service.logger.source) {

                (void)service_logger_event(
                    &service.logger);

            } else {
                Client **link = &service.clients;

                while (*link &&
                       (*link)->source != source)
                    link = &(*link)->next;

                if (*link &&
                    serve_client(&service, *link)
                    != CORE_OK)
                    close_client(&service, link);
            }
        }

        Client **link = &service.clients;

        while (*link && !stopping &&
               !service.failed) {

            Client *client = *link;

            if (client->buffered &&
                serve_client(&service, client)
                != CORE_OK)
                close_client(&service, link);
            else
                link = &client->next;
        }
    }

    if (service.failed)
        result = PROCESS_EXIT_FAILURE;

cleanup:

    if (service.listener)
        (void)eventloop_remove_source(
            service.loop, service.listener);

    while (service.clients)
        close_client(&service, &service.clients);

    if (service.gps_client)
        (void)eventloop_remove_source(
            service.loop, service.gps_client);

    if (service.gps_listener)
        (void)eventloop_remove_source(
            service.loop, service.gps_listener);

    if (service.timer)
        (void)eventloop_remove_source(
            service.loop, service.timer);

    (void)gps_receiver_close(&service.gps);

    if (service.server)
        (void)ipc_server_close(&service.server);

    if (service.logger.connected) {
        (void)service_logger_record(
            &service.logger,
            "locationserv stopped",
            result == PROCESS_EXIT_SUCCESS
                ? CORE_OK : CORE_IO_ERROR);

        service_logger_drain(&service.logger);
    }

    if (service.logger.connection)
        service_logger_close(&service.logger);

    if (service.loop)
        (void)eventloop_close(&service.loop);

    return result;
}
