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

    return 0;
}
