#include <special/gps.h>

typedef struct NmeaField {
    const char *data;
    usize length;
} NmeaField;

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static i32 hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';

    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;

    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;

    return -1;
}

static bool parse_uint(NmeaField field, u32 *out)
{
    u32 value = 0;

    if (field.length == 0 || field.length > 9)
        return false;

    for (usize i = 0; i < field.length; i++) {
        if (!is_digit(field.data[i]))
            return false;

        value = value * 10 + (u32)(field.data[i] - '0');
    }

    *out = value;
    return true;
}

static bool parse_coordinate(
    NmeaField field,
    NmeaField hemisphere,
    bool latitude,
    i32 *out)
{
    usize degree_digits = latitude ? 2 : 3;
    u32 max_degrees = latitude ? 90 : 180;
    u32 degrees = 0;
    u64 minutes = 0;
    u64 scale = 1;

    if (field.length < degree_digits + 2 ||
        hemisphere.length != 1)
        return false;

    for (usize i = 0; i < degree_digits; i++) {
        if (!is_digit(field.data[i]))
            return false;

        degrees = degrees * 10 +
                  (u32)(field.data[i] - '0');
    }

    usize pos = degree_digits;

    for (usize i = 0; i < 2; i++, pos++) {
        if (!is_digit(field.data[pos]))
            return false;

        minutes = minutes * 10 +
                  (u64)(field.data[pos] - '0');
    }

    if (pos < field.length) {
        if (field.data[pos++] != '.' ||
            pos == field.length)
            return false;

        for (; pos < field.length; pos++) {
            if (!is_digit(field.data[pos]))
                return false;

            if (scale < 10000000ULL) {
                minutes = minutes * 10 +
                          (u64)(field.data[pos] - '0');
                scale *= 10;
            }
        }
    }

    if (degrees > max_degrees ||
        minutes >= 60 * scale)
        return false;

    if (degrees == max_degrees && minutes != 0)
        return false;

    i64 value = (i64)degrees * 10000000LL +
        (i64)((minutes * 10000000ULL + 30 * scale)
              / (60 * scale));

    char h = hemisphere.data[0];

    if (latitude) {
        if (h != 'N' && h != 'S')
            return false;
    } else {
        if (h != 'E' && h != 'W')
            return false;
    }

    if (h == 'S' || h == 'W')
        value = -value;

    *out = (i32)value;
    return true;
}

static bool parse_altitude(NmeaField field, i32 *out)
{
    usize pos = 0;
    bool negative = false;
    i64 whole = 0;
    i64 fraction = 0;
    i64 scale = 100;

    if (field.length == 0)
        return false;

    if (field.data[pos] == '-') {
        negative = true;
        pos++;
    }

    if (pos == field.length ||
        !is_digit(field.data[pos]))
        return false;

    while (pos < field.length &&
           is_digit(field.data[pos])) {
        whole = whole * 10 + field.data[pos++] - '0';

        if (whole > 2147483LL)
            return false;
    }

    if (pos < field.length) {
        if (field.data[pos++] != '.' ||
            pos == field.length)
            return false;

        while (pos < field.length) {
            if (!is_digit(field.data[pos]))
                return false;

            if (scale > 0) {
                fraction +=
                    (field.data[pos] - '0') * scale;
                scale /= 10;
            }

            pos++;
        }
    }

    i64 value = whole * 1000 + fraction;

    if (negative)
        value = -value;

    if (value < -2147483648LL ||
        value > 2147483647LL)
        return false;

    *out = (i32)value;
    return true;
}

ErrorCode gps_parse_nmea(
    const char *sentence,
    usize length,
    GpsReadStatus *out_status,
    GpsFix *out_fix)
{
    if (sentence == NULL ||
        out_status == NULL ||
        out_fix == NULL)
        return CORE_INVALID_ARGUMENT;

    *out_fix = (GpsFix){0};
    *out_status = GPS_READ_STATUS_INVALID_SENTENCE;

    if (length == 0 || length > GPS_NMEA_MAX_LENGTH)
        return CORE_OK;

    while (length > 0 &&
           (sentence[length - 1] == '\r' ||
            sentence[length - 1] == '\n'))
        length--;

    if (length < 9 || sentence[0] != '$')
        return CORE_OK;

    usize star = 1;
    u8 checksum = 0;

    while (star < length && sentence[star] != '*') {
        if (sentence[star] < 32 ||
            sentence[star] > 126 ||
            sentence[star] == '$')
            return CORE_OK;

        checksum ^= (u8)sentence[star];
        star++;
    }

    if (star + 3 != length)
        return CORE_OK;

    i32 high = hex_value(sentence[star + 1]);
    i32 low = hex_value(sentence[star + 2]);

    if (high < 0 || low < 0 ||
        checksum != (u8)(high * 16 + low))
        return CORE_OK;

    if (sentence[6] != ',')
        return CORE_OK;

    if (sentence[3] != 'G' ||
        sentence[4] != 'G' ||
        sentence[5] != 'A') {
        *out_status = GPS_READ_STATUS_IGNORED;
        return CORE_OK;
    }

    NmeaField fields[20];
    usize count = 0;
    usize start = 7;

    for (usize i = start; i <= star; i++) {
        if (i == star || sentence[i] == ',') {
            if (count >= 20)
                return CORE_OK;

            fields[count].data = sentence + start;
            fields[count].length = i - start;
            count++;
            start = i + 1;
        }
    }

    if (count < 10)
        return CORE_OK;

    u32 quality;

    if (!parse_uint(fields[5], &quality))
        return CORE_OK;

    if (quality == 0) {
        *out_status = GPS_READ_STATUS_NO_FIX;
        return CORE_OK;
    }

    /* Autonomous, differential and RTK fixes. */
    if (quality != 1 && quality != 2 &&
        quality != 4 && quality != 5) {
        *out_status = GPS_READ_STATUS_NO_FIX;
        return CORE_OK;
    }

    GpsFix fix = {0};

    if (!parse_coordinate(fields[1], fields[2],
                          true, &fix.latitude_e7))
        return CORE_OK;

    if (!parse_coordinate(fields[3], fields[4],
                          false, &fix.longitude_e7))
        return CORE_OK;

    if (!parse_uint(fields[6], &fix.satellites) ||
        fix.satellites > 99)
        return CORE_OK;

    if (fields[8].length != 0) {
        if (fields[9].length != 1 ||
            fields[9].data[0] != 'M' ||
            !parse_altitude(fields[8], &fix.altitude_mm))
            return CORE_OK;

        fix.has_altitude = true;
    }

    fix.valid = true;

    *out_fix = fix;
    *out_status = GPS_READ_STATUS_FIX_READY;

    return CORE_OK;
}
