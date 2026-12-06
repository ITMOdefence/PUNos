#include <special/gps.h>

static usize text_length(const char *text)
{
    usize length = 0;

    while (text[length] != '\0')
        length++;

    return length;
}

static ErrorCode parse(
    const char *sentence,
    GpsReadStatus *status,
    GpsFix *fix)
{
    return gps_parse_nmea(
        sentence,
        text_length(sentence),
        status,
        fix
    );
}

/* Generate a valid checksum for a test sentence. */
static ErrorCode parse_payload(
    const char *payload,
    GpsReadStatus *status,
    GpsFix *fix)
{
    char sentence[GPS_NMEA_MAX_LENGTH];
    const char hex[] = "0123456789ABCDEF";
    usize length = text_length(payload);
    u8 checksum = 0;

    if (length + 4 > sizeof(sentence))
        return CORE_INVALID_ARGUMENT;

    sentence[0] = '$';

    for (usize i = 0; i < length; i++) {
        sentence[i + 1] = payload[i];
        checksum ^= (u8)payload[i];
    }

    sentence[length + 1] = '*';
    sentence[length + 2] = hex[checksum >> 4];
    sentence[length + 3] = hex[checksum & 15];

    return gps_parse_nmea(
        sentence, length + 4, status, fix
    );
}

int main(void)
{
    GpsFix fix;
    GpsReadStatus status;

    /* Test 1: valid GGA sentence. */
    const char *valid =
        "$GPGGA,123519,4807.038,N,01131.000,E,"
        "1,08,0.9,545.4,M,46.9,M,,*47";

    if (parse(valid, &status, &fix) != CORE_OK)
        return 1;

    if (status != GPS_READ_STATUS_FIX_READY)
        return 2;

    if (!fix.valid || !fix.has_altitude)
        return 3;

    if (fix.latitude_e7 != 481173000)
        return 4;

    if (fix.longitude_e7 != 115166667)
        return 5;

    if (fix.altitude_mm != 545400)
        return 6;

    if (fix.satellites != 8)
        return 7;

    /* Test 2: invalid checksum. */
    const char *bad =
        "$GPGGA,123519,4807.038,N,01131.000,E,"
        "1,08,0.9,545.4,M,46.9,M,,*00";

    if (parse(bad, &status, &fix) != CORE_OK ||
        status != GPS_READ_STATUS_INVALID_SENTENCE ||
        fix.valid)
        return 8;

    /* Test 3: empty sentence. */
    if (parse("", &status, &fix) != CORE_OK ||
        status != GPS_READ_STATUS_INVALID_SENTENCE)
        return 9;

    /* Test 4: invalid argument. */
    if (gps_parse_nmea(NULL, 0, &status, &fix)
        != CORE_INVALID_ARGUMENT)
        return 10;

    /* Test 5: southern and western hemispheres. */
    if (parse_payload(
        "GNGGA,123519,4807.038,S,01131.000,W,"
        "1,08,0.9,-12.5,M,46.9,M,,",
        &status, &fix) != CORE_OK ||
        status != GPS_READ_STATUS_FIX_READY ||
        fix.latitude_e7 != -481173000 ||
        fix.longitude_e7 != -115166667 ||
        fix.altitude_mm != -12500)
        return 11;

    /* Test 6: no GPS fix. */
    if (parse_payload(
        "GNGGA,123519,,,,,0,00,99.9,,M,,M,,",
        &status, &fix) != CORE_OK ||
        status != GPS_READ_STATUS_NO_FIX ||
        fix.valid)
        return 12;

    /* Test 7: invalid latitude. */
    if (parse_payload(
        "GNGGA,123519,9100.000,N,01131.000,E,"
        "1,08,0.9,545.4,M,46.9,M,,",
        &status, &fix) != CORE_OK ||
        status != GPS_READ_STATUS_INVALID_SENTENCE)
        return 13;

    /* Test 8: unsupported sentence type. */
    if (parse_payload(
        "GNRMC,123519,V,,,,,,,",
        &status, &fix) != CORE_OK ||
        status != GPS_READ_STATUS_IGNORED)
        return 14;

    return 0;
}
