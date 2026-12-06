#include <locationserv/protocol.h>
#include "../../common/wire.h"

int main(void)
{
    u32 result_type;
    u8 version[2] = {1, 0};

    IpcMessage request = {
        LOC_GET_FIX, {NULL, 0}
    };

    if (loc_request_error(&request, &result_type)
        != CORE_OK)
        return 1;

    if (result_type != LOC_GET_FIX_RESULT)
        return 2;

    request.type = LOC_SUBSCRIBE;
    request.payload.data = version;
    request.payload.size = 2;

    if (loc_request_error(&request, &result_type)
        != CORE_OK)
        return 3;

    version[0] = 2;

    if (loc_request_error(&request, &result_type)
        != CORE_UNSUPPORTED)
        return 4;

    request.payload.size = 1;

    if (loc_request_error(&request, &result_type)
        != CORE_INVALID_ARGUMENT)
        return 5;

    GpsFix fix = {
        .latitude_e7 = 481173000,
        .longitude_e7 = 115166667,
        .altitude_mm = 545400,
        .satellites = 8,
        .valid = true,
        .has_altitude = true
    };

    u8 bytes[LOC_FIX_SIZE];

    loc_encode_fix(bytes, LOC_STATE_VALID, 12345, &fix);

    if (bytes[0] != LOC_STATE_VALID)
        return 6;

    if (bytes[1] != 1)
        return 7;

    if (wire_read(bytes + 2, 8) != 12345)
        return 8;

    if (wire_read(bytes + 10, 4) != 481173000)
        return 9;

    if (wire_read(bytes + 14, 4) != 115166667)
        return 10;

    if (wire_read(bytes + 18, 4) != 545400)
        return 11;

    if (wire_read(bytes + 22, 4) != 8)
        return 12;

    loc_encode_fix(bytes, LOC_STATE_NO_FIX, 0, NULL);

    if (bytes[0] != LOC_STATE_NO_FIX)
        return 13;

    for (usize i = 1; i < LOC_FIX_SIZE; ++i)
        if (bytes[i] != 0)
            return 14;

    /* Direction request validation. */
    request.type = LOC_GET_DIRECTION;
    request.payload.data = NULL;
    request.payload.size = 0;

    if (loc_request_error(&request, &result_type)
        != CORE_OK ||
        result_type != LOC_GET_DIRECTION_RESULT)
        return 15;

    request.payload.size = 1;

    if (loc_request_error(&request, &result_type)
        != CORE_INVALID_ARGUMENT)
        return 16;

    request.type = LOC_SUBSCRIBE_DIRECTION;
    version[0] = 1;
    request.payload.data = version;
    request.payload.size = 2;

    if (loc_request_error(&request, &result_type)
        != CORE_OK ||
        result_type != LOC_SUBSCRIBE_DIRECTION_RESULT)
        return 17;

    version[0] = 2;

    if (loc_request_error(&request, &result_type)
        != CORE_UNSUPPORTED)
        return 18;

    request.payload.size = 1;

    if (loc_request_error(&request, &result_type)
        != CORE_INVALID_ARGUMENT)
        return 19;

    request.type = LOC_UNSUBSCRIBE_DIRECTION;
    request.payload.data = NULL;
    request.payload.size = 0;

    if (loc_request_error(&request, &result_type)
        != CORE_OK ||
        result_type != LOC_UNSUBSCRIBE_DIRECTION_RESULT)
        return 20;

    /* Direction snapshot encoding. */
    DirectionFix direction = {
        .magnetic_x = -421,
        .magnetic_y = 1057,
        .magnetic_z = 1600,
        .heading_cdeg = 13555,
        .valid = true
    };

    u8 dir_bytes[LOC_DIRECTION_SIZE];

    loc_encode_direction(
        dir_bytes,
        LOC_STATE_VALID,
        54321,
        &direction);

    if (dir_bytes[0] != LOC_STATE_VALID)
        return 21;

    if (wire_read(dir_bytes + 1, 8) != 54321)
        return 22;

    if ((i32)wire_read(dir_bytes + 9, 4) != -421)
        return 23;

    if ((i32)wire_read(dir_bytes + 13, 4) != 1057)
        return 24;

    if ((i32)wire_read(dir_bytes + 17, 4) != 1600)
        return 25;

    if (wire_read(dir_bytes + 21, 4) != 13555)
        return 26;

    /* Invalid measurement must contain no stale data. */
    loc_encode_direction(
        dir_bytes,
        LOC_STATE_NO_FIX,
        54321,
        &direction);

    if (dir_bytes[0] != LOC_STATE_NO_FIX)
        return 27;

    for (usize i = 1; i < LOC_DIRECTION_SIZE; ++i)
        if (dir_bytes[i] != 0)
            return 28;

    /* Successful IPC result. */
    u8 result[LOC_DIRECTION_RESULT_SIZE];

    loc_encode_direction_result(
        result,
        CORE_OK,
        LOC_STATE_VALID,
        54321,
        &direction);

    if (wire_read(result, 4) != CORE_OK ||
        result[4] != LOC_STATE_VALID ||
        wire_read(result + 25, 4) != 13555)
        return 29;

    /* Failed IPC result. */
    loc_encode_direction_result(
        result,
        CORE_INVALID_ARGUMENT,
        LOC_STATE_VALID,
        54321,
        &direction);

    if (wire_read(result, 4) != CORE_INVALID_ARGUMENT ||
        result[4] != LOC_STATE_DISCONNECTED)
        return 30;

    for (usize i = 5; i < LOC_DIRECTION_RESULT_SIZE; ++i)
        if (result[i] != 0)
            return 31;

    return 0;
}
