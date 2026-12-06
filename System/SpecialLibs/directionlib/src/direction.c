#include <special/direction.h>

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

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

/* Parse a signed 16-bit magnetometer value. */
static bool parse_axis(
    const char *s,
    usize length,
    i32 *out)
{
    if (length == 0)
        return false;

    usize i = 0;
    bool negative = false;
    i32 value = 0;

    if (s[i] == '-') {
        negative = true;
        i++;
    }

    if (i == length)
        return false;

    for (; i < length; i++) {
        if (!is_digit(s[i]))
            return false;

        value = value * 10 + (s[i] - '0');

        if (value > 32768)
            return false;
    }

    if (!negative && value > 32767)
        return false;

    *out = negative ? -value : value;

    return true;
}

/* Convert decimal degrees to centidegrees. */
static bool parse_heading(
    const char *s,
    usize length,
    u32 *out)
{
    usize i = 0;
    u32 whole = 0;
    u32 fraction = 0;
    u32 digits = 0;

    if (length == 0 || !is_digit(s[0]))
        return false;

    while (i < length && is_digit(s[i])) {
        whole = whole * 10 + (s[i] - '0');

        if (whole > 360)
            return false;

        i++;
    }

    if (i < length) {
        if (s[i++] != '.')
            return false;

        while (i < length) {
            if (!is_digit(s[i]) || digits >= 2)
                return false;

            fraction = fraction * 10 + (s[i] - '0');
            digits++;
            i++;
        }

        if (digits == 0)
            return false;
    }

    if (digits == 1)
        fraction *= 10;

    u32 value = whole * 100 + fraction;

    if (value > 36000)
        return false;

    /* 360 degrees is equivalent to 0 degrees. */
    *out = value == 36000 ? 0 : value;

    return true;
}

ErrorCode direction_parse_nmea(
    const char *sentence,
    usize length,
    DirectionReadStatus *out_status,
    DirectionFix *out_fix)
{
    if (sentence == NULL ||
        out_status == NULL ||
        out_fix == NULL)
        return CORE_INVALID_ARGUMENT;

    *out_fix = (DirectionFix){0};
    *out_status = DIRECTION_READ_STATUS_INVALID_SENTENCE;

    if (length > DIRECTION_NMEA_MAX_LENGTH)
        return CORE_OK;

    while (length > 0 &&
           (sentence[length - 1] == '\r' ||
            sentence[length - 1] == '\n'))
        length--;

    if (length < 9 || sentence[0] != '$')
        return CORE_OK;

    usize star = length - 3;

    if (sentence[star] != '*')
        return CORE_OK;

    i32 high = hex_value(sentence[star + 1]);
    i32 low = hex_value(sentence[star + 2]);

    if (high < 0 || low < 0)
        return CORE_OK;

    u8 checksum = 0;

    for (usize i = 1; i < star; i++) {
        if (sentence[i] < 32 ||
            sentence[i] > 126 ||
            sentence[i] == '$' ||
            sentence[i] == '*')
            return CORE_OK;

        checksum ^= (u8)sentence[i];
    }

    if (checksum != (u8)((high << 4) | low))
        return CORE_OK;

    /* Ignore other NMEA message types. */
    if (star < 5 ||
        sentence[1] != 'P' ||
        sentence[2] != 'M' ||
        sentence[3] != 'A' ||
        sentence[4] != 'G' ||
        (star > 5 && sentence[5] != ',')) {
        *out_status = DIRECTION_READ_STATUS_IGNORED;
        return CORE_OK;
    }

    if (star <= 6)
        return CORE_OK;

    const char *fields[4];
    usize sizes[4];
    usize count = 0;
    usize start = 6;

    for (usize i = start; i <= star; i++) {
        if (i == star || sentence[i] == ',') {
            if (count >= 4)
                return CORE_OK;

            fields[count] = sentence + start;
            sizes[count] = i - start;

            count++;
            start = i + 1;
        }
    }

    if (count != 4)
        return CORE_OK;

    DirectionFix fix = {0};

    if (!parse_axis(fields[0], sizes[0], &fix.magnetic_x) ||
        !parse_axis(fields[1], sizes[1], &fix.magnetic_y) ||
        !parse_axis(fields[2], sizes[2], &fix.magnetic_z) ||
        !parse_heading(fields[3], sizes[3], &fix.heading_cdeg))
        return CORE_OK;

    if (fix.magnetic_x == 0 &&
        fix.magnetic_y == 0 &&
        fix.magnetic_z == 0)
        return CORE_OK;

    fix.valid = true;

    *out_fix = fix;
    *out_status = DIRECTION_READ_STATUS_READY;

    return CORE_OK;
}
