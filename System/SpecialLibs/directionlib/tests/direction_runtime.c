#include <special/direction.h>

static usize text_length(const char *text)
{
    usize length = 0;

    while (text[length] != '\0')
        length++;

    return length;
}

static ErrorCode parse(
    const char *sentence,
    DirectionReadStatus *status,
    DirectionFix *fix)
{
    return direction_parse_nmea(
        sentence,
        text_length(sentence),
        status,
        fix
    );
}

/* Generate a valid checksum for a test sentence. */
static ErrorCode parse_payload(
    const char *payload,
    DirectionReadStatus *status,
    DirectionFix *fix)
{
    char sentence[DIRECTION_NMEA_MAX_LENGTH];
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

    return direction_parse_nmea(
        sentence, length + 4, status, fix
    );
}

static bool rejected(const char *payload)
{
    DirectionFix fix;
    DirectionReadStatus status;

    return parse_payload(payload, &status, &fix) == CORE_OK &&
           status == DIRECTION_READ_STATUS_INVALID_SENTENCE &&
           !fix.valid;
}

int main(void)
{
    DirectionFix fix;
    DirectionReadStatus status;

    /* Test 1: real magnetometer sentence. */
    if (parse(
        "$PMAG,-421,1057,1600,135.55*1C\r\n",
        &status, &fix) != CORE_OK ||
        status != DIRECTION_READ_STATUS_READY ||
        !fix.valid ||
        fix.magnetic_x != -421 ||
        fix.magnetic_y != 1057 ||
        fix.magnetic_z != 1600 ||
        fix.heading_cdeg != 13555)
        return 1;

    /* Test 2: negative axes. */
    if (parse_payload(
        "PMAG,-100,-200,-300,270.25",
        &status, &fix) != CORE_OK ||
        status != DIRECTION_READ_STATUS_READY ||
        !fix.valid ||
        fix.magnetic_x != -100 ||
        fix.magnetic_y != -200 ||
        fix.magnetic_z != -300 ||
        fix.heading_cdeg != 27025)
        return 2;

    /* Test 3: invalid checksum. */
    if (parse(
        "$PMAG,-421,1057,1600,135.55*00",
        &status, &fix) != CORE_OK ||
        status != DIRECTION_READ_STATUS_INVALID_SENTENCE ||
        fix.valid)
        return 3;

    /* Test 4: heading outside valid range. */
    if (!rejected("PMAG,100,200,300,361.00"))
        return 4;

    /* Test 5: normalize 360 degrees to zero. */
    if (parse_payload(
        "PMAG,100,200,300,360.00",
        &status, &fix) != CORE_OK ||
        status != DIRECTION_READ_STATUS_READY ||
        !fix.valid ||
        fix.heading_cdeg != 0)
        return 5;

    /* Test 6: zero magnetic vector. */
    if (!rejected("PMAG,0,0,0,90.00"))
        return 6;

    /* Test 7: missing field. */
    if (!rejected("PMAG,100,200,90.00"))
        return 7;

    /* Test 8: GPS sentence must be ignored. */
    if (parse(
        "$GPGGA,123519,4807.038,N,01131.000,E,"
        "1,08,0.9,545.4,M,46.9,M,,*47",
        &status, &fix) != CORE_OK ||
        status != DIRECTION_READ_STATUS_IGNORED ||
        fix.valid)
        return 8;

    /* Test 9: axis overflow. */
    if (!rejected("PMAG,32768,200,300,90.00") ||
        !rejected("PMAG,-32769,200,300,90.00"))
        return 9;

    /* Test 10: empty sentence. */
    if (parse("", &status, &fix) != CORE_OK ||
        status != DIRECTION_READ_STATUS_INVALID_SENTENCE ||
        fix.valid)
        return 10;

    /* Test 11: invalid argument. */
    if (direction_parse_nmea(NULL, 0, &status, &fix)
        != CORE_INVALID_ARGUMENT)
        return 11;

    /* Test 12: signed 16-bit boundaries. */
    if (parse_payload(
        "PMAG,-32768,32767,0,359.99",
        &status, &fix) != CORE_OK ||
        status != DIRECTION_READ_STATUS_READY ||
        !fix.valid ||
        fix.magnetic_x != -32768 ||
        fix.magnetic_y != 32767 ||
        fix.heading_cdeg != 35999)
        return 12;

    /* Test 13: malformed heading. */
    if (!rejected("PMAG,100,200,300,-1.00") ||
        !rejected("PMAG,100,200,300,90.123") ||
        !rejected("PMAG,100,200,300,360.01") ||
        !rejected("PMAG,100,200,300,90."))
        return 13;

    /* Test 14: extra or empty fields. */
    if (!rejected("PMAG,100,200,300,90.00,1") ||
        !rejected("PMAG,100,,300,90.00"))
        return 14;

    /* Test 15: decimal conversion. */
    if (parse_payload(
        "PMAG,100,200,300,45.5",
        &status, &fix) != CORE_OK ||
        status != DIRECTION_READ_STATUS_READY ||
        !fix.valid ||
        fix.heading_cdeg != 4550)
        return 15;

    return 0;
}
