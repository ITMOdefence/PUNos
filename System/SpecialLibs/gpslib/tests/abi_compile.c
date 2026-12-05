#include <special/gps.h>

_Static_assert(sizeof(GpsFix) == 20,
               "GpsFix ABI mismatch");

_Static_assert(sizeof(GpsReadStatus) == 4,
               "GpsReadStatus ABI mismatch");

_Static_assert(GPS_READ_STATUS_FIX_READY == 0,
               "Status ABI mismatch");

ErrorCode (*gps_parse_signature)(
    const char *,
    usize,
    GpsReadStatus *,
    GpsFix *
) = gps_parse_nmea;
