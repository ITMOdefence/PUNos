#ifndef PUNOS_SPECIAL_GPS_H
#define PUNOS_SPECIAL_GPS_H

#include <sys/core.h>

#define GPS_NMEA_MAX_LENGTH 256

typedef struct GpsFix {
    i32 latitude_e7;
    i32 longitude_e7;
    i32 altitude_mm;
    u32 satellites;
    bool valid;
    bool has_altitude;
} GpsFix;

typedef enum GpsReadStatus {
    GPS_READ_STATUS_FIX_READY = 0,
    GPS_READ_STATUS_NO_FIX = 1,
    GPS_READ_STATUS_IGNORED = 2,
    GPS_READ_STATUS_INVALID_SENTENCE = 3
} GpsReadStatus;

ErrorCode gps_parse_nmea(
    const char *sentence,
    usize length,
    GpsReadStatus *out_status,
    GpsFix *out_fix
);

_Static_assert(sizeof(GpsFix) == 20,
               "GpsFix ABI mismatch");

_Static_assert(sizeof(GpsReadStatus) == 4,
               "GpsReadStatus ABI mismatch");


/* TCP receiver context, owned by its caller. */
typedef struct GpsReceiver {
    i32 listen_fd;
    i32 client_fd;
    char buffer[GPS_NMEA_MAX_LENGTH];
    usize length;
    bool collecting;
} GpsReceiver;

ErrorCode gps_receiver_open(
    GpsReceiver *receiver,
    u16 port
);

ErrorCode gps_receiver_accept(
    GpsReceiver *receiver
);

/* out_sentence must hold GPS_NMEA_MAX_LENGTH bytes. */
ErrorCode gps_receiver_read_sentence(
    GpsReceiver *receiver,
    char *out_sentence,
    usize *out_length
);

ErrorCode gps_receiver_read(
    GpsReceiver *receiver,
    GpsReadStatus *out_status,
    GpsFix *out_fix
);

ErrorCode gps_receiver_close(
    GpsReceiver *receiver
);


ErrorCode gps_receiver_get_listener_fd(
    const GpsReceiver *receiver,
    i32 *out_fd
);

ErrorCode gps_receiver_get_client_fd(
    const GpsReceiver *receiver,
    i32 *out_fd
);

ErrorCode gps_receiver_disconnect(
    GpsReceiver *receiver
);

#endif
