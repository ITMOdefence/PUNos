#ifndef PUNOS_LOCATIONSERV_PROTOCOL_H
#define PUNOS_LOCATIONSERV_PROTOCOL_H

#include <special/gps.h>
#include <special/direction.h>
#include <special/ipc.h>
#include <locationserv/wire.h>

ErrorCode loc_request_error(
    const IpcMessage *request,
    u32 *out_result_type
);

void loc_encode_fix(
    u8 out[LOC_FIX_SIZE],
    u8 state,
    u64 timestamp_ms,
    const GpsFix *fix
);

void loc_encode_result(
    u8 out[LOC_FIX_RESULT_SIZE],
    ErrorCode error,
    u8 state,
    u64 timestamp_ms,
    const GpsFix *fix
);

void loc_encode_direction(
    u8 out[LOC_DIRECTION_SIZE],
    u8 state,
    u64 timestamp_ms,
    const DirectionFix *direction
);

void loc_encode_direction_result(
    u8 out[LOC_DIRECTION_RESULT_SIZE],
    ErrorCode error,
    u8 state,
    u64 timestamp_ms,
    const DirectionFix *direction
);

#endif
