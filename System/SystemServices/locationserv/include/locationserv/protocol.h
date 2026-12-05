#ifndef PUNOS_LOCATIONSERV_PROTOCOL_H
#define PUNOS_LOCATIONSERV_PROTOCOL_H

#include <special/gps.h>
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

#endif
