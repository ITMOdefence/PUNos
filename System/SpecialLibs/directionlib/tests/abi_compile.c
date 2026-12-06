#include <special/direction.h>

_Static_assert(sizeof(DirectionFix) == 20,
               "DirectionFix ABI mismatch");

_Static_assert(sizeof(DirectionReadStatus) == 4,
               "DirectionReadStatus ABI mismatch");

_Static_assert(DIRECTION_READ_STATUS_READY == 0,
               "Status ABI mismatch");

ErrorCode (*direction_parse_signature)(
    const char *,
    usize,
    DirectionReadStatus *,
    DirectionFix *
) = direction_parse_nmea;
