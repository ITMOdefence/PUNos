#include "message.h"

#define MAX_DEPTH 16

struct Reader {
    const u8 *p;
    const u8 *end;
};

static int peek(const struct Reader *r)
{
    return r->p == r->end ? -1 : *r->p;
}

static int take(struct Reader *r, int expected)
{
    if (peek(r) != expected) return 0;
    r->p++;
    return 1;
}

static void whitespace(struct Reader *r)
{
    while (r->p < r->end) {
        u8 c = *r->p;
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
        r->p++;
    }
}

static int digit(int c)
{
    return c >= '0' && c <= '9';
}

static int hex4(struct Reader *r, u32 *out)
{
    u32 value = 0;
    for (unsigned i = 0; i < 4; i++) {
        int c = peek(r);
        unsigned nibble;
        if (digit(c)) nibble = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') nibble = (unsigned)(c - 'a') + 10;
        else if (c >= 'A' && c <= 'F') nibble = (unsigned)(c - 'A') + 10;
        else return 0;
        r->p++;
        value = (value << 4) | nibble;
    }
    *out = value;
    return 1;
}

static int escaped_codepoint(struct Reader *r, u32 *out)
{
    int c = peek(r);
    if (c < 0) return 0;
    r->p++;
    switch (c) {
    case '"': case '/': case '\\': *out = (u32)c; return 1;
    case 'b': *out = 8; return 1;
    case 'f': *out = 12; return 1;
    case 'n': *out = 10; return 1;
    case 'r': *out = 13; return 1;
    case 't': *out = 9; return 1;
    case 'u': break;
    default: return 0;
    }

    u32 high, low;
    if (!hex4(r, &high)) return 0;
    if (high < 0xd800 || high > 0xdfff) {
        *out = high;
        return 1;
    }
    if (high >= 0xdc00 || !take(r, '\\') || !take(r, 'u') || !hex4(r, &low) ||
        low < 0xdc00 || low > 0xdfff) return 0;
    *out = 0x10000 + ((high - 0xd800) << 10) + low - 0xdc00;
    return 1;
}

static int raw_codepoint(struct Reader *r, u32 *out)
{
    u8 first = *r->p++;
    if (first < 0x80) {
        *out = first;
        return first >= 0x20;
    }

    unsigned width;
    u32 code;
    if (first >= 0xc2 && first <= 0xdf) {
        width = 2;
        code = first & 0x1f;
    } else if (first >= 0xe0 && first <= 0xef) {
        width = 3;
        code = first & 0x0f;
    } else if (first >= 0xf0 && first <= 0xf4) {
        width = 4;
        code = first & 7;
    } else {
        return 0;
    }
    for (unsigned i = 1; i < width; i++) {
        int c = peek(r);
        if (c < 0x80 || c > 0xbf) return 0;
        r->p++;
        code = (code << 6) | (u32)(c & 63);
    }
    if ((width == 3 && code < 0x800) || (width == 4 && code < 0x10000) ||
        (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff) return 0;
    *out = code;
    return 1;
}

/* Return success for any valid JSON string. Only NetBro identifiers with
 * 1..64 UTF-8 bytes and no ASCII control characters are captured. */
static int string(struct Reader *r, char *out)
{
    if (!take(r, '"')) return 0;
    unsigned used = 0;
    while (peek(r) >= 0 && peek(r) != '"') {
        u32 code;
        if (take(r, '\\')) {
            if (!escaped_codepoint(r, &code)) return 0;
        } else if (!raw_codepoint(r, &code)) {
            return 0;
        }
        if (!out) continue;
        unsigned width = code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
        if (code < 0x20 || code == 0x7f || width > 64 - used) {
            out[0] = '\0';
            out = 0;
            continue;
        }
        for (unsigned i = width - 1; i > 0; i--) {
            out[used + i] = (char)(0x80 | (code & 63));
            code >>= 6;
        }
        static const u8 prefix[] = {0, 0, 0xc0, 0xe0, 0xf0};
        out[used] = (char)(code | prefix[width]);
        used += width;
    }
    if (out) out[used] = '\0';
    return take(r, '"');
}

static int number(struct Reader *r)
{
    take(r, '-');
    if (!digit(peek(r))) return 0;
    if (!take(r, '0')) {
        do { r->p++; } while (digit(peek(r)));
    }
    if (take(r, '.')) {
        if (!digit(peek(r))) return 0;
        do { r->p++; } while (digit(peek(r)));
    }
    if (take(r, 'e') || take(r, 'E')) {
        if (!take(r, '+')) take(r, '-');
        if (!digit(peek(r))) return 0;
        do { r->p++; } while (digit(peek(r)));
    }
    return 1;
}

static int literal(struct Reader *r, const char *word)
{
    while (*word) {
        if (!take(r, *word++)) return 0;
    }
    return 1;
}

static int skip_value(struct Reader *r, unsigned depth)
{
    int c = peek(r);
    if (c == '"') return string(r, 0);
    if (c == 't') return literal(r, "true");
    if (c == 'f') return literal(r, "false");
    if (c == 'n') return literal(r, "null");
    if (c != '{' && c != '[') return number(r);
    if (depth >= MAX_DEPTH) return 0;
    r->p++;
    int end = c == '{' ? '}' : ']';
    whitespace(r);
    if (take(r, end)) return 1;
    do {
        whitespace(r);
        if (c == '{') {
            if (!string(r, 0)) return 0;
            whitespace(r);
            if (!take(r, ':')) return 0;
            whitespace(r);
        }
        if (!skip_value(r, depth + 1)) return 0;
        whitespace(r);
        if (take(r, end)) return 1;
    } while (take(r, ','));
    return 0;
}

static int equals(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int revision(const u8 *start, const u8 *end, u64 *out)
{
    u64 value = 0;
    for (const u8 *p = start; p < end; p++) {
        if (!digit(*p)) return 0;
        unsigned next = *p - '0';
        if (value > (~(u64)0 - next) / 10) return 0;
        value = value * 10 + next;
    }
    *out = value;
    return 1;
}

int message_parse(const char *data, size_t length, struct Message *out)
{
    if (!data || !out) return -1;
    struct Reader r = {(const u8 *)data, (const u8 *)data + length};
    unsigned seen = 0;
    out->type[0] = out->request_id[0] = out->session_id[0] = '\0';
    out->has_revision = 0;
    out->revision = 0;
    whitespace(&r);
    if (!take(&r, '{')) return -1;
    whitespace(&r);
    if (!take(&r, '}')) {
        do {
            char key[65];
            whitespace(&r);
            if (!string(&r, key)) return -1;
            whitespace(&r);
            if (!take(&r, ':')) return -1;
            whitespace(&r);

            unsigned field = 0;
            char *text = 0;
            if (equals(key, "type")) { field = 1; text = out->type; }
            else if (equals(key, "request_id")) { field = 2; text = out->request_id; }
            else if (equals(key, "session_id")) { field = 4; text = out->session_id; }
            else if (equals(key, "revision")) field = 8;
            if (text && peek(&r) == '"' && !(seen & field)) {
                if (!string(&r, text)) return -1;
            } else {
                const u8 *start = r.p;
                if (!skip_value(&r, 1)) return -1;
                if (text) text[0] = '\0';
                if (field == 8) {
                    out->has_revision = !(seen & field) && revision(start, r.p, &out->revision);
                }
            }
            seen |= field;
            whitespace(&r);
            if (take(&r, '}')) break;
            if (!take(&r, ',')) return -1;
        } while (1);
    }
    whitespace(&r);
    return r.p == r.end ? 0 : -1;
}
