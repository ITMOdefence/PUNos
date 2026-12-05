#ifndef PUNOS_SPECIAL_DIRECTION_H
#define PUNOS_SPECIAL_DIRECTION_H

#include <sys/core.h>

#define DIRECTION_NMEA_MAX_LENGTH 256

typedef struct DirectionFix {
    i32 magnetic_x;
    i32 magnetic_y;
    i32 magnetic_z;
    u32 heading_cdeg;
    bool valid;
} DirectionFix;

typedef enum DirectionReadStatus {
    DIRECTION_READ_STATUS_READY = 0,
    DIRECTION_READ_STATUS_IGNORED = 1,
    DIRECTION_READ_STATUS_INVALID_SENTENCE = 2
} DirectionReadStatus;

ErrorCode direction_parse_nmea(
    const char *sentence,
    usize length,
    DirectionReadStatus *out_status,
    DirectionFix *out_fix
);

_Static_assert(sizeof(DirectionFix) == 20,
               "DirectionFix ABI mismatch");

_Static_assert(sizeof(DirectionReadStatus) == 4,
               "DirectionReadStatus ABI mismatch");

#endif
