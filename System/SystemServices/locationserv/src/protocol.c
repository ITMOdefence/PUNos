#include <locationserv/protocol.h>
#include "../../common/wire.h"

ErrorCode loc_request_error(
    const IpcMessage *request,
    u32 *out_result_type)
{
    if (request == NULL || out_result_type == NULL)
        return CORE_INVALID_ARGUMENT;

    switch (request->type) {
    case LOC_GET_FIX:
        *out_result_type = LOC_GET_FIX_RESULT;
        return request->payload.size == 0
            ? CORE_OK : CORE_INVALID_ARGUMENT;

    case LOC_SUBSCRIBE:
        *out_result_type = LOC_SUBSCRIBE_RESULT;

        if (request->payload.size != 2 ||
            request->payload.data == NULL)
            return CORE_INVALID_ARGUMENT;

        return wire_read(request->payload.data, 2)
            == LOC_PROTOCOL_VERSION
            ? CORE_OK : CORE_UNSUPPORTED;

    case LOC_UNSUBSCRIBE:
        *out_result_type = LOC_UNSUBSCRIBE_RESULT;
        return request->payload.size == 0
            ? CORE_OK : CORE_INVALID_ARGUMENT;

    default:
        *out_result_type = LOC_ERROR;
        return CORE_INVALID_ARGUMENT;
    }
}

void loc_encode_fix(
    u8 out[LOC_FIX_SIZE],
    u8 state,
    u64 timestamp_ms,
    const GpsFix *fix)
{
    for (usize i = 0; i < LOC_FIX_SIZE; ++i)
        out[i] = 0;

    if (state == LOC_STATE_VALID &&
        (fix == NULL || !fix->valid))
        state = LOC_STATE_NO_FIX;

    out[0] = state;

    if (state != LOC_STATE_VALID)
        return;

    out[1] = fix->has_altitude ? 1u : 0u;

    wire_write(out + 2, 8, timestamp_ms);
    wire_write(out + 10, 4, (u32)fix->latitude_e7);
    wire_write(out + 14, 4, (u32)fix->longitude_e7);
    wire_write(out + 18, 4,
        fix->has_altitude ? (u32)fix->altitude_mm : 0u);
    wire_write(out + 22, 4, fix->satellites);
}

void loc_encode_result(
    u8 out[LOC_FIX_RESULT_SIZE],
    ErrorCode error,
    u8 state,
    u64 timestamp_ms,
    const GpsFix *fix)
{
    wire_write(out, 4, error);

    if (error != CORE_OK) {
        loc_encode_fix(out + 4,
            LOC_STATE_DISCONNECTED, 0, NULL);
        return;
    }

    loc_encode_fix(out + 4, state, timestamp_ms, fix);
}
