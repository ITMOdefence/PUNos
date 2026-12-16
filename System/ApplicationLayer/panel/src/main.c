#include <appframework/app.h>
#include <uilib/ui.h>

#include <camserv/wire.h>
#include <special/ipc.h>

#include <sys/db.h>
#include <sys/file.h>
#include <sys/memory.h>
#include <sys/string.h>
#include <sys/time.h>

#include <punos/syscall/syscall.h>

#define PANEL_DB_DIRECTORY "/data/punos"
#define PANEL_DB_PATH "/data/punos/system.db"
#define CAMERA_ENDPOINT "/run/punos/camserv.sock"
#define CAMERA_BUFFER_WIDTH 640u
#define CAMERA_BUFFER_HEIGHT 480u
#define CAMERA_BUFFER_SIZE ((usize)CAMERA_BUFFER_WIDTH * CAMERA_BUFFER_HEIGHT * 2u)
#define CAMERA_RETRY_INTERVAL_MS ((DurationMs)1000)

typedef enum Page {
    PAGE_STATUS = 0,
    PAGE_CAMERA = 1,
    PAGE_SETTINGS = 2,
    PAGE_ABOUT = 3
} Page;

typedef struct Rgb {
    u8 r;
    u8 g;
    u8 b;
} Rgb;

typedef struct Rect {
    u32 x;
    u32 y;
    u32 w;
    u32 h;
} Rect;

typedef struct Panel {
    AppHandle app;
    UiViewHandle view;
    UiContextHandle ui;
    DbHandle db;
    bool db_ready;
    bool configured;
    bool redraw_pending;
    bool reported_draw;
    bool reported_camera_frame;
    bool reported_camera_presented;
    bool frame_in_flight;
    bool in_flight_has_camera;
    Page page;
    u32 view_width;
    u32 view_height;
    u32 accent_index;
    u32 refresh_seconds;
    AppEventSourceId timer_source;
    u64 boot_count;
    u64 frames_presented;
    u64 start_ms;
    u64 camera_frames;
    u64 camera_sequence;
    i32 camera_width;
    i32 camera_height;
    u64 camera_fps;
    bool camera_online;
    bool camera_connected;
    bool camera_subscribed;
    IpcConnectionHandle camera;
    AppEventSourceId camera_source;
    DurationMs camera_next_retry;
    u8 *camera_frame;
    usize camera_frame_size;
} Panel;

static Panel panel_state;

static const Rgb ACCENTS[4] = {
    { 224, 144, 64 },
    { 40, 152, 168 },
    { 64, 112, 216 },
    { 144, 96, 200 }
};

static const char *const ACCENT_NAMES[4] = {
    "ORANGE", "TEAL", "BLUE", "PURPLE"
};

static const u32 REFRESH_OPTIONS[3] = { 1, 2, 5 };
static const char *const REFRESH_NAMES[3] = { "1 SECOND", "2 SECONDS", "5 SECONDS" };

/* ------------------------------------------------------------------------ */
/* Small utilities                                                          */
/* ------------------------------------------------------------------------ */

static void report(const char *text)
{
    usize length = 0;
    while (text[length] != '\0') ++length;
    (void)write(STDERR_FILENO, text, length);
}

static u64 now_ms(void)
{
    MonotonicTime value = 0;
    if (time_monotonic_now(&value) != CORE_OK) return 0;
    return value;
}

static String make_string(const char *text)
{
    String result = { NULL, 0 };
    if (string_from_c_str(text, &result) != CORE_OK) {
        result.data = NULL;
        result.length = 0;
    }
    return result;
}

typedef struct Builder {
    char *data;
    usize length;
    usize capacity;
} Builder;

static void builder_init(Builder *builder, char *data, usize capacity)
{
    builder->data = data;
    builder->length = 0;
    builder->capacity = capacity;
    if (capacity != 0) data[0] = '\0';
}

static void builder_char(Builder *builder, char value)
{
    if (builder->length + 1 < builder->capacity)
        builder->data[builder->length++] = value;
    if (builder->capacity != 0) builder->data[builder->length] = '\0';
}

static void builder_text(Builder *builder, const char *text)
{
    while (*text != '\0') builder_char(builder, *text++);
}

static void builder_u64(Builder *builder, u64 value)
{
    char digits[24];
    usize count = 0;
    do {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0);
    while (count != 0) builder_char(builder, digits[--count]);
}

static const char *format_u64(char *buffer, usize capacity, u64 value)
{
    Builder builder;
    builder_init(&builder, buffer, capacity);
    builder_u64(&builder, value);
    return buffer;
}

static u32 text_length(const char *text)
{
    u32 length = 0;
    while (text[length] != '\0') ++length;
    return length;
}

static u32 text_width(const char *text, u32 scale)
{
    return text_length(text) * 6u * scale;
}

/* ------------------------------------------------------------------------ */
/* Persistent settings                                                      */
/* ------------------------------------------------------------------------ */

static bool load_u64_setting(Panel *panel, const char *name, u64 *out_value)
{
    String key;
    u8 buffer[32];
    usize size = 0;

    if (!panel->db_ready) return false;
    key = make_string(name);
    if (key.data == NULL) return false;
    ErrorCode error = db_get(panel->db, &key, (Bytes){ buffer, sizeof(buffer) - 1 }, &size);
    (void)string_destroy(&key);
    if (error != CORE_OK || size == 0) return false;
    u64 value = 0;
    for (usize i = 0; i < size; ++i) {
        if (buffer[i] < '0' || buffer[i] > '9') return false;
        u64 digit = (u64)(buffer[i] - '0');
        if (value > (0xffffffffffffffffULL - digit) / 10u) return false;
        value = value * 10u + digit;
    }
    *out_value = value;
    return true;
}

static bool store_u64_setting(Panel *panel, const char *name, u64 value)
{
    char buffer[32];
    String key;
    usize length = text_length(format_u64(buffer, sizeof(buffer), value));

    if (!panel->db_ready) return false;
    key = make_string(name);
    if (key.data == NULL) return false;
    ErrorCode error = db_put(panel->db, &key, (Bytes){ (u8 *)buffer, length });
    (void)string_destroy(&key);
    return error == CORE_OK;
}

static void start_database(Panel *panel)
{
    String directory = make_string(PANEL_DB_DIRECTORY);
    String path = make_string(PANEL_DB_PATH);

    if (directory.data == NULL || path.data == NULL) {
        if (directory.data != NULL) (void)string_destroy(&directory);
        if (path.data != NULL) (void)string_destroy(&path);
        return;
    }
    ErrorCode created = directory_create(&directory, DIRECTORY_DEFAULT_PERMISSIONS);
    if ((created == CORE_OK || created == CORE_ALREADY_EXISTS) &&
        db_open(&path, &panel->db) == CORE_OK) {
        panel->db_ready = true;
        report("PUNos panel: database ready\n");
        u64 previous = 0;
        (void)load_u64_setting(panel, "boot.count", &previous);
        panel->boot_count = previous + 1;
        (void)store_u64_setting(panel, "boot.count", panel->boot_count);
        u64 value = 0;
        if (load_u64_setting(panel, "ui.accent", &value) && value < 4) panel->accent_index = (u32)value;
        if (load_u64_setting(panel, "ui.refresh.seconds", &value)) {
            for (usize i = 0; i < 3; ++i)
                if (REFRESH_OPTIONS[i] == value) panel->refresh_seconds = (u32)value;
        }
    } else {
        report("PUNos panel: database unavailable\n");
    }
    (void)string_destroy(&directory);
    (void)string_destroy(&path);
}

/* ------------------------------------------------------------------------ */
/* Drawing primitives                                                       */
/* ------------------------------------------------------------------------ */

static void fill_rect(UiMappedBuffer *mapping, u32 x, u32 y, u32 w, u32 h,
                      u8 red, u8 green, u8 blue)
{
    if (x >= mapping->width || y >= mapping->height) return;
    if (w > mapping->width - x) w = mapping->width - x;
    if (h > mapping->height - y) h = mapping->height - y;
    for (u32 row = 0; row < h; ++row) {
        u8 *line = mapping->data + (usize)(y + row) * mapping->stride + (usize)x * 4;
        for (u32 column = 0; column < w; ++column) {
            line[column * 4] = blue;
            line[column * 4 + 1] = green;
            line[column * 4 + 2] = red;
            line[column * 4 + 3] = 0xff;
        }
    }
}

static const u8 *glyph_rows(char raw)
{
    static const u8 SPACE[7] = { 0, 0, 0, 0, 0, 0, 0 };
    static const u8 A[7] = { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 };
    static const u8 B[7] = { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E };
    static const u8 C[7] = { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E };
    static const u8 D[7] = { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E };
    static const u8 E[7] = { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F };
    static const u8 F[7] = { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 };
    static const u8 G[7] = { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F };
    static const u8 H[7] = { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 };
    static const u8 I[7] = { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E };
    static const u8 J[7] = { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C };
    static const u8 K[7] = { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 };
    static const u8 L[7] = { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F };
    static const u8 M[7] = { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 };
    static const u8 N[7] = { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 };
    static const u8 O[7] = { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E };
    static const u8 P[7] = { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 };
    static const u8 Q[7] = { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D };
    static const u8 R[7] = { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 };
    static const u8 S[7] = { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E };
    static const u8 T[7] = { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 };
    static const u8 U[7] = { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E };
    static const u8 V[7] = { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 };
    static const u8 W[7] = { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 };
    static const u8 X[7] = { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 };
    static const u8 Y[7] = { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 };
    static const u8 Z[7] = { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F };
    static const u8 D0[7] = { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E };
    static const u8 D1[7] = { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E };
    static const u8 D2[7] = { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F };
    static const u8 D3[7] = { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E };
    static const u8 D4[7] = { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 };
    static const u8 D5[7] = { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E };
    static const u8 D6[7] = { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E };
    static const u8 D7[7] = { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 };
    static const u8 D8[7] = { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E };
    static const u8 D9[7] = { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C };
    static const u8 DOT[7] = { 0, 0, 0, 0, 0, 0x06, 0x06 };
    static const u8 COLON[7] = { 0, 0x0C, 0x0C, 0, 0x0C, 0x0C, 0 };
    static const u8 SLASH[7] = { 0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10 };
    static const u8 DASH[7] = { 0, 0, 0, 0x1F, 0, 0, 0 };
    static const u8 EQUALS[7] = { 0, 0, 0x1F, 0, 0x1F, 0, 0 };
    static const u8 UNDER[7] = { 0, 0, 0, 0, 0, 0, 0x1F };
    static const u8 PLUS[7] = { 0, 0x04, 0x04, 0x1F, 0x04, 0x04, 0 };
    static const u8 GT[7] = { 0x10, 0x08, 0x04, 0x02, 0x04, 0x08, 0x10 };
    static const u8 PERCENT[7] = { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 };
    static const u8 LPAREN[7] = { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 };
    static const u8 RPAREN[7] = { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 };
    static const u8 COMMA[7] = { 0, 0, 0, 0, 0, 0x04, 0x08 };
    static const u8 BANG[7] = { 0x04, 0x04, 0x04, 0x04, 0x04, 0, 0x04 };
    static const u8 QUESTION[7] = { 0x0E, 0x11, 0x01, 0x06, 0x04, 0, 0x04 };

    if (raw >= 'a' && raw <= 'z') raw = (char)(raw - 'a' + 'A');
    switch (raw) {
    case 'A': return A; case 'B': return B; case 'C': return C; case 'D': return D;
    case 'E': return E; case 'F': return F; case 'G': return G; case 'H': return H;
    case 'I': return I; case 'J': return J; case 'K': return K; case 'L': return L;
    case 'M': return M; case 'N': return N; case 'O': return O; case 'P': return P;
    case 'Q': return Q; case 'R': return R; case 'S': return S; case 'T': return T;
    case 'U': return U; case 'V': return V; case 'W': return W; case 'X': return X;
    case 'Y': return Y; case 'Z': return Z;
    case '0': return D0; case '1': return D1; case '2': return D2; case '3': return D3;
    case '4': return D4; case '5': return D5; case '6': return D6; case '7': return D7;
    case '8': return D8; case '9': return D9;
    case '.': return DOT; case ':': return COLON; case '/': return SLASH;
    case '-': return DASH; case '=': return EQUALS; case '_': return UNDER;
    case '+': return PLUS; case '>': return GT; case '%': return PERCENT;
    case '(': return LPAREN;
    case ')': return RPAREN; case ',': return COMMA; case '!': return BANG;
    case '?': return QUESTION; default: return SPACE;
    }
}

static void draw_text(UiMappedBuffer *mapping, u32 x, u32 y, const char *text,
                      u32 scale, u8 red, u8 green, u8 blue)
{
    u32 cursor = x;
    while (*text != '\0') {
        const u8 *rows = glyph_rows(*text++);
        for (u32 row = 0; row < 7; ++row) {
            u8 bits = rows[row];
            for (u32 column = 0; column < 5; ++column) {
                if ((bits & (u8)(1u << (4u - column))) != 0)
                    fill_rect(mapping, cursor + column * scale, y + row * scale,
                              scale, scale, red, green, blue);
            }
        }
        cursor += 6u * scale;
    }
}

static Rgb accent_color(const Panel *panel)
{
    return ACCENTS[panel->accent_index < 4 ? panel->accent_index : 0];
}

static Rgb accent_dark(Rgb color)
{
    Rgb result = { (u8)(color.r * 3 / 4), (u8)(color.g * 3 / 4), (u8)(color.b * 3 / 4) };
    return result;
}

/* ------------------------------------------------------------------------ */
/* Camera preview                                                           */
/* ------------------------------------------------------------------------ */

static u8 clamp_byte(i32 value)
{
    if (value < 0) return 0;
    if (value > 255) return 255;
    return (u8)value;
}

static void draw_camera_preview(Panel *panel, UiMappedBuffer *mapping,
                                u32 x, u32 y, u32 w, u32 h)
{
    fill_rect(mapping, x, y, w, h, 10, 14, 22);
    if (!panel->camera_online || panel->camera_frame == NULL ||
        panel->camera_width <= 0 || panel->camera_height <= 0 ||
        panel->camera_frame_size == 0) {
        u32 tw = text_width("WAITING FOR CAMERA", 2);
        draw_text(mapping, x + (w > tw ? (w - tw) / 2 : 0), y + h / 2 - 7,
                  "WAITING FOR CAMERA", 2, 120, 136, 160);
        return;
    }

    u32 cw = (u32)panel->camera_width;
    u32 ch = (u32)panel->camera_height;
    u32 scale = w / cw;
    u32 vertical = h / ch;
    if (vertical < scale) scale = vertical;
    if (scale == 0) scale = 1;
    u32 dest_w = cw * scale;
    u32 dest_h = ch * scale;
    u32 offset_x = x + (w - dest_w) / 2;
    u32 offset_y = y + (h - dest_h) / 2;
    usize expected = (usize)cw * ch * 2;
    if (panel->camera_frame_size < expected) return;

    for (u32 sy = 0; sy < ch; ++sy) {
        const u8 *source_row = panel->camera_frame + (usize)sy * cw * 2;
        for (u32 sx = 0; sx < cw; ++sx) {
            usize pair = (usize)(sx & ~1u) * 2;
            i32 luma = source_row[pair + ((sx & 1u) ? 2 : 0)];
            i32 u = (i32)source_row[pair + 1] - 128;
            i32 v = (i32)source_row[pair + 3] - 128;
            i32 c = luma - 16;
            u8 red = clamp_byte((298 * c + 409 * v + 128) >> 8);
            u8 green = clamp_byte((298 * c - 100 * u - 208 * v + 128) >> 8);
            u8 blue = clamp_byte((298 * c + 516 * u + 128) >> 8);
            for (u32 dy = 0; dy < scale; ++dy) {
                u32 py = offset_y + sy * scale + dy;
                if (py >= mapping->height) continue;
                u8 *line = mapping->data + (usize)py * mapping->stride;
                for (u32 dx = 0; dx < scale; ++dx) {
                    u32 px = offset_x + sx * scale + dx;
                    if (px >= mapping->width) continue;
                    u8 *pixel = line + (usize)px * 4;
                    pixel[0] = blue;
                    pixel[1] = green;
                    pixel[2] = red;
                    pixel[3] = 0xff;
                }
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Layout helpers shared by drawing and touch handling                      */
/* ------------------------------------------------------------------------ */

static u32 content_width(const Panel *panel)
{
    return panel->view_width > 80 ? panel->view_width - 80 : 1000;
}

static void swatch_rect(const Panel *panel, u32 index, Rect *out)
{
    u32 card_x = 40;
    u32 card_w = content_width(panel);
    u32 inner_x = card_x + 40;
    u32 inner_w = card_w - 80;
    u32 gap = 32;
    u32 width = (inner_w - 3 * gap) / 4;
    u32 total = width * 4 + gap * 3;
    u32 start = inner_x + (inner_w - total) / 2;
    out->x = start + index * (width + gap);
    out->y = 220 + 190;
    out->w = width;
    out->h = 130;
}

static void interval_rect(const Panel *panel, u32 index, Rect *out)
{
    u32 card_x = 40;
    u32 card_w = content_width(panel);
    u32 inner_x = card_x + 40;
    u32 inner_w = card_w - 80;
    u32 gap = 32;
    u32 width = (inner_w - 2 * gap) / 3;
    u32 total = width * 3 + gap * 2;
    u32 start = inner_x + (inner_w - total) / 2;
    out->x = start + index * (width + gap);
    out->y = 220 + 478;
    out->w = width;
    out->h = 110;
}

static Rect reset_rect(const Panel *panel)
{
    Rect rect = { 80, 220 + 650, 360, 100 };
    (void)panel;
    return rect;
}

static bool inside_rect(Rect rect, i32 x, i32 y)
{
    if (x < 0 || y < 0) return false;
    return (u32)x >= rect.x && (u32)x < rect.x + rect.w &&
           (u32)y >= rect.y && (u32)y < rect.y + rect.h;
}

/* ------------------------------------------------------------------------ */
/* Pages                                                                    */
/* ------------------------------------------------------------------------ */

static void draw_header(Panel *panel, UiMappedBuffer *mapping)
{
    Rgb accent = accent_color(panel);
    Rgb dark = accent_dark(accent);
    char boot_text[32];
    Builder builder;

    fill_rect(mapping, 0, 0, mapping->width, 200, accent.r, accent.g, accent.b);
    fill_rect(mapping, 0, 194, mapping->width, 6, dark.r, dark.g, dark.b);
    draw_text(mapping, 48, 36, "PUNOS SYSTEM", 8, 255, 255, 255);
    draw_text(mapping, 50, 130, "PERSISTENT SYSTEM PANEL", 2, 255, 255, 255);

    builder_init(&builder, boot_text, sizeof(boot_text));
    builder_text(&builder, "BOOT ");
    builder_u64(&builder, panel->boot_count);
    u32 width = text_width(boot_text, 3);
    if (mapping->width > width + 48)
        draw_text(mapping, mapping->width - width - 48, 48, boot_text, 3,
                  255, 255, 255);
}

static void draw_navigation(Panel *panel, UiMappedBuffer *mapping)
{
    static const char *const labels[4] = { "STATUS", "CAMERA", "SETTINGS", "ABOUT" };
    u32 height = mapping->height;
    u32 top = height >= 160 ? height - 160 : 0;
    u32 button_width = mapping->width / 4;
    Rgb accent = accent_color(panel);

    fill_rect(mapping, 0, top, mapping->width, height - top, 14, 20, 30);
    for (u32 i = 0; i < 4; ++i) {
        u32 x = i * button_width;
        bool active = (u32)panel->page == i;
        if (active) {
            fill_rect(mapping, x + 8, top + 8, button_width - 16, 144, 36, 46, 64);
            fill_rect(mapping, x + 8, top + 8, button_width - 16, 6,
                      accent.r, accent.g, accent.b);
        }
        u32 tw = text_width(labels[i], 3);
        u32 tx = x + (button_width > tw ? (button_width - tw) / 2 : 0);
        if (active)
            draw_text(mapping, tx, top + 70, labels[i], 3, 245, 247, 250);
        else
            draw_text(mapping, tx, top + 70, labels[i], 3, 120, 138, 164);
    }
}

static void draw_row(UiMappedBuffer *mapping, u32 x, u32 y, u32 w, u32 h,
                     const char *label, const char *value)
{
    draw_text(mapping, x + 32, y + h / 2 - 7, label, 2, 150, 168, 192);
    u32 vw = text_width(value, 3);
    u32 vx = w > vw + 64 ? x + w - vw - 32 : x + 32;
    draw_text(mapping, vx, y + h / 2 - 11, value, 3, 240, 244, 248);
    fill_rect(mapping, x + 32, y + h - 1, w - 64, 1, 52, 66, 88);
}

static void draw_status_page(Panel *panel, UiMappedBuffer *mapping)
{
    u32 width = mapping->width;
    u32 card_x = 40;
    u32 card_y = 220;
    u32 card_w = width - 80;
    u32 card_h = 900;
    Rgb accent = accent_color(panel);
    Rgb dark = accent_dark(accent);
    char value[48];
    Builder builder;
    u64 uptime = now_ms() > panel->start_ms ? (now_ms() - panel->start_ms) / 1000u : 0;
    usize db_keys = 0;
    bool db_count_ok = panel->db_ready && db_count(panel->db, &db_keys) == CORE_OK;

    fill_rect(mapping, card_x, card_y, card_w, card_h, 32, 42, 58);
    fill_rect(mapping, card_x, card_y, card_w, 96, dark.r, dark.g, dark.b);
    draw_text(mapping, card_x + 32, card_y + 28, "SYSTEM STATUS", 4, 255, 255, 255);

    u32 row_y = card_y + 96;
    u32 row_h = 88;

    builder_init(&builder, value, sizeof(value));
    builder_u64(&builder, width);
    builder_text(&builder, " X ");
    builder_u64(&builder, mapping->height);
    draw_row(mapping, card_x, row_y, card_w, row_h, "DISPLAY", value);
    row_y += row_h;

    builder_init(&builder, value, sizeof(value));
    builder_u64(&builder, uptime);
    builder_text(&builder, " S");
    draw_row(mapping, card_x, row_y, card_w, row_h, "UPTIME", value);
    row_y += row_h;

    draw_row(mapping, card_x, row_y, card_w, row_h, "BOOT COUNT",
             format_u64(value, sizeof(value), panel->boot_count));
    row_y += row_h;

    builder_init(&builder, value, sizeof(value));
    if (db_count_ok) {
        builder_text(&builder, "OK ");
        builder_u64(&builder, (u64)db_keys);
        builder_text(&builder, " KEYS");
    } else {
        builder_text(&builder, "UNAVAILABLE");
    }
    draw_row(mapping, card_x, row_y, card_w, row_h, "DATABASE", value);
    row_y += row_h;

    draw_row(mapping, card_x, row_y, card_w, row_h, "CAMERA",
             panel->camera_online ? "STREAMING" : "OFFLINE");
    row_y += row_h;

    builder_init(&builder, value, sizeof(value));
    if (panel->camera_online) {
        builder_u64(&builder, (u64)panel->camera_width);
        builder_text(&builder, " X ");
        builder_u64(&builder, (u64)panel->camera_height);
        builder_text(&builder, " YUYV");
    } else {
        builder_text(&builder, "VIVID WAITING");
    }
    draw_row(mapping, card_x, row_y, card_w, row_h, "CAM FORMAT", value);
    row_y += row_h;

    draw_row(mapping, card_x, row_y, card_w, row_h, "CAM FRAMES",
             format_u64(value, sizeof(value), panel->camera_frames));
    row_y += row_h;

    draw_row(mapping, card_x, row_y, card_w, row_h, "STORE FILE",
             db_count_ok ? "DATA/PUNOS/SYSTEM.DB" : "NOT MOUNTED");
    row_y += row_h;

    draw_row(mapping, card_x, row_y, card_w, row_h, "GUI PROFILE",
             "SOFTWARE GUI");

    u32 preview_y = 1150;
    u32 preview_h = 560;
    fill_rect(mapping, card_x, preview_y, card_w, preview_h, 32, 42, 58);
    draw_text(mapping, card_x + 24, preview_y + 20, "CAMERA PREVIEW", 3,
              accent.r, accent.g, accent.b);
    draw_camera_preview(panel, mapping, card_x + 24, preview_y + 76, 640, 480);

    u32 info_x = card_x + 688;
    draw_text(mapping, info_x, preview_y + 92, "LIVE FEED", 3, 240, 244, 248);
    draw_text(mapping, info_x, preview_y + 160, "SOURCE: CAMSERV", 2, 160, 178, 202);
    draw_text(mapping, info_x, preview_y + 200, "DEVICE: VIVID V4L2", 2, 160, 178, 202);
    builder_init(&builder, value, sizeof(value));
    builder_text(&builder, "FRAME: ");
    builder_u64(&builder, panel->camera_frames);
    draw_text(mapping, info_x, preview_y + 250, value, 2, 240, 244, 248);
    builder_init(&builder, value, sizeof(value));
    builder_text(&builder, "SEQ: ");
    builder_u64(&builder, panel->camera_sequence);
    draw_text(mapping, info_x, preview_y + 290, value, 2, 240, 244, 248);
    draw_text(mapping, info_x, preview_y + 340, "YUYV > RGB888", 2,
              accent.r, accent.g, accent.b);
    draw_text(mapping, info_x, preview_y + 420, "TOUCH PREVIEW FOR", 2, 120, 138, 164);
    draw_text(mapping, info_x, preview_y + 456, "FULL CAMERA VIEW", 2, 120, 138, 164);
}

static void draw_camera_page(Panel *panel, UiMappedBuffer *mapping)
{
    u32 width = mapping->width;
    u32 card_x = 40;
    u32 card_y = 220;
    u32 card_w = width - 80;
    u32 card_h = 1400;
    Rgb accent = accent_color(panel);
    Rgb dark = accent_dark(accent);
    char value[48];
    Builder builder;

    fill_rect(mapping, card_x, card_y, card_w, card_h, 32, 42, 58);
    fill_rect(mapping, card_x, card_y, card_w, 96, dark.r, dark.g, dark.b);
    draw_text(mapping, card_x + 32, card_y + 28, "CAMERA MODULE", 4, 255, 255, 255);

    draw_camera_preview(panel, mapping, card_x + 20, card_y + 116,
                        card_w - 40, 720);

    u32 row_y = card_y + 870;
    u32 row_h = 80;
    draw_row(mapping, card_x, row_y, card_w, row_h, "CAMSERV LINK",
             panel->camera_connected ? "CONNECTED" : "DISCONNECTED");
    row_y += row_h;
    draw_row(mapping, card_x, row_y, card_w, row_h, "CAMERA STATE",
             panel->camera_online ? "STREAMING" : "OFFLINE");
    row_y += row_h;
    draw_row(mapping, card_x, row_y, card_w, row_h, "PIXEL FORMAT",
             panel->camera_online ? "YUYV 4:2:2" : "UNKNOWN");
    row_y += row_h;
    builder_init(&builder, value, sizeof(value));
    if (panel->camera_online) {
        builder_u64(&builder, (u64)panel->camera_width);
        builder_text(&builder, " X ");
        builder_u64(&builder, (u64)panel->camera_height);
    } else {
        builder_text(&builder, "NO FRAME");
    }
    draw_row(mapping, card_x, row_y, card_w, row_h, "RESOLUTION", value);
    row_y += row_h;
    draw_row(mapping, card_x, row_y, card_w, row_h, "FRAMES PROCESSED",
             format_u64(value, sizeof(value), panel->camera_frames));
    row_y += row_h;
    draw_row(mapping, card_x, row_y, card_w, row_h, "LAST SEQUENCE",
             format_u64(value, sizeof(value), panel->camera_sequence));
    row_y += row_h + 8;
    draw_text(mapping, card_x + 32, row_y,
              "RAW YUYV FRAMES FROM CAMSERV ARE CONVERTED TO RGB ON CPU",
              2, 150, 168, 192);
}

static void draw_settings_page(Panel *panel, UiMappedBuffer *mapping)
{
    u32 width = mapping->width;
    u32 card_x = 40;
    u32 card_y = 220;
    u32 card_w = width - 80;
    u32 card_h = 1250;
    Rgb accent = accent_color(panel);
    Rgb dark = accent_dark(accent);
    char value[48];
    Builder builder;

    fill_rect(mapping, card_x, card_y, card_w, card_h, 32, 42, 58);
    fill_rect(mapping, card_x, card_y, card_w, 96, dark.r, dark.g, dark.b);
    draw_text(mapping, card_x + 32, card_y + 28, "PANEL SETTINGS", 4, 255, 255, 255);

    draw_text(mapping, card_x + 40, card_y + 130, "ACCENT COLOR", 3,
              accent.r, accent.g, accent.b);
    for (u32 i = 0; i < 4; ++i) {
        Rect rect;
        swatch_rect(panel, i, &rect);
        Rgb color = ACCENTS[i];
        if (panel->accent_index == i) {
            fill_rect(mapping, rect.x - 6, rect.y - 6, rect.w + 12, rect.h + 12,
                      245, 247, 250);
        }
        fill_rect(mapping, rect.x, rect.y, rect.w, rect.h, color.r, color.g, color.b);
        u32 tw = text_width(ACCENT_NAMES[i], 2);
        draw_text(mapping, rect.x + (rect.w > tw ? (rect.w - tw) / 2 : 0),
                  rect.y + rect.h + 14, ACCENT_NAMES[i], 2, 210, 220, 236);
    }

    draw_text(mapping, card_x + 40, card_y + 420, "REFRESH INTERVAL", 3,
              accent.r, accent.g, accent.b);
    for (u32 i = 0; i < 3; ++i) {
        Rect rect;
        interval_rect(panel, i, &rect);
        bool selected = panel->refresh_seconds == REFRESH_OPTIONS[i];
        if (selected) {
            fill_rect(mapping, rect.x, rect.y, rect.w, rect.h,
                      accent.r, accent.g, accent.b);
        } else {
            fill_rect(mapping, rect.x, rect.y, rect.w, rect.h, 48, 60, 82);
        }
        u32 tw = text_width(REFRESH_NAMES[i], 3);
        draw_text(mapping, rect.x + (rect.w > tw ? (rect.w - tw) / 2 : 0),
                  rect.y + 44, REFRESH_NAMES[i], 3,
                  selected ? 255 : 220, selected ? 255 : 228, selected ? 255 : 240);
    }

    Rect reset = reset_rect(panel);
    fill_rect(mapping, reset.x, reset.y, reset.w, reset.h, 120, 52, 52);
    draw_text(mapping, reset.x + 42, reset.y + 36, "RESET SETTINGS", 3, 255, 255, 255);

    draw_text(mapping, card_x + 40, card_y + 820, "SETTINGS ARE STORED IN", 2,
              150, 168, 192);
    draw_text(mapping, card_x + 40, card_y + 858, "/DATA/PUNOS/SYSTEM.DB", 3,
              240, 244, 248);
    draw_text(mapping, card_x + 40, card_y + 912, "AND SURVIVE REBOOTS.", 2,
              150, 168, 192);
    draw_text(mapping, card_x + 40, card_y + 956, "TOUCH A SWATCH OR INTERVAL", 2,
              150, 168, 192);
    draw_text(mapping, card_x + 40, card_y + 992, "OR USE ARROW KEYS TO SAVE.", 2,
              150, 168, 192);

    usize keys = 0;
    builder_init(&builder, value, sizeof(value));
    if (panel->db_ready && db_count(panel->db, &keys) == CORE_OK) {
        builder_text(&builder, "DATABASE READY: ");
        builder_u64(&builder, (u64)keys);
        builder_text(&builder, " KEYS");
    } else {
        builder_text(&builder, "DATABASE NOT AVAILABLE");
    }
    draw_text(mapping, card_x + 40, card_y + 1080, value, 2,
              accent.r, accent.g, accent.b);
}

static void draw_about_page(Panel *panel, UiMappedBuffer *mapping)
{
    u32 width = mapping->width;
    u32 card_x = 40;
    u32 card_y = 220;
    u32 card_w = width - 80;
    u32 card_h = 1100;
    Rgb accent = accent_color(panel);
    Rgb dark = accent_dark(accent);
    char value[48];
    Builder builder;

    fill_rect(mapping, card_x, card_y, card_w, card_h, 32, 42, 58);
    fill_rect(mapping, card_x, card_y, card_w, 96, dark.r, dark.g, dark.b);
    draw_text(mapping, card_x + 32, card_y + 28, "ABOUT PUNOS", 4, 255, 255, 255);

    u32 y = card_y + 140;
    draw_text(mapping, card_x + 40, y, "PUNOS GRAPHICAL PLATFORM", 3,
              accent.r, accent.g, accent.b);
    y += 70;
    static const char *const lines[] = {
        "FREESTANDING X86_64 USERSPACE",
        "LINUX 6.12 LTS KERNEL",
        "UI: UILIB + COMPOSITORSERV + DISPLAYSERV",
        "WINDOWING: WINDOWSERV + INPUTLIB",
        "DATABASE: LIBDB + EXT4 /DATA",
        "CAMERA: CAMSERV + VIVID V4L2",
        "PROCESS MODEL: APPSERV + INITSERV",
        "MESSAGING: MSGSERV + LOGSERV"
    };
    for (usize i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i) {
        draw_text(mapping, card_x + 40, y, lines[i], 2, 190, 204, 224);
        y += 58;
    }
    y += 30;
    builder_init(&builder, value, sizeof(value));
    builder_text(&builder, "BOOT COUNT: ");
    builder_u64(&builder, panel->boot_count);
    draw_text(mapping, card_x + 40, y, value, 3, 240, 244, 248);
    y += 60;
    builder_init(&builder, value, sizeof(value));
    builder_text(&builder, "FRAMES PRESENTED: ");
    builder_u64(&builder, panel->frames_presented);
    draw_text(mapping, card_x + 40, y, value, 2, 150, 168, 192);
}

static void draw_panel(Panel *panel, UiMappedBuffer *mapping)
{
    fill_rect(mapping, 0, 0, mapping->width, mapping->height, 20, 26, 38);
    draw_header(panel, mapping);
    switch (panel->page) {
    case PAGE_STATUS:
        draw_status_page(panel, mapping);
        break;
    case PAGE_CAMERA:
        draw_camera_page(panel, mapping);
        break;
    case PAGE_SETTINGS:
        draw_settings_page(panel, mapping);
        break;
    case PAGE_ABOUT:
        draw_about_page(panel, mapping);
        break;
    default:
        break;
    }
    draw_navigation(panel, mapping);
}

static void draw_if_possible(Panel *panel)
{
    UiMappedBuffer mapping;

    if (panel->view == NULL || !panel->configured || !panel->redraw_pending ||
        panel->frame_in_flight) return;
    if (ui_view_acquire_buffer(panel->view, &mapping) != CORE_OK) return;
    panel->redraw_pending = false;
    draw_panel(panel, &mapping);
    GuiRect full = { 0, 0, mapping.width, mapping.height };
    if (ui_view_damage(panel->view, &full, 1) == CORE_OK &&
        ui_view_present(panel->view, mapping.buffer) == CORE_OK) {
        panel->frame_in_flight = true;
        panel->in_flight_has_camera = panel->camera_online;
        panel->frames_presented++;
        if (!panel->reported_draw) {
            report("PUNos panel: drawing\n");
            panel->reported_draw = true;
        }
        if (panel->camera_online && !panel->reported_camera_frame) {
            report("PUNos panel: camera frame\n");
            panel->reported_camera_frame = true;
        }
    } else {
        (void)ui_view_release_buffer(panel->view, mapping.buffer);
        panel->redraw_pending = true;
    }
}

/* ------------------------------------------------------------------------ */
/* Camera service client                                                    */
/* ------------------------------------------------------------------------ */

static u32 read_u32(const u8 *bytes)
{
    return (u32)bytes[0] | ((u32)bytes[1] << 8) |
           ((u32)bytes[2] << 16) | ((u32)bytes[3] << 24);
}

static u64 read_u64(const u8 *bytes)
{
    u64 value = 0;
    for (usize i = 0; i < 8; ++i) value |= (u64)bytes[i] << (i * 8);
    return value;
}

static void camera_disconnect(Panel *panel, bool allow_remove)
{
    if (panel->camera != NULL) {
        if (allow_remove && panel->camera_source != 0)
            (void)app_event_remove(panel->app, panel->camera_source);
        panel->camera_source = 0;
        (void)ipc_connection_close(&panel->camera);
    }
    panel->camera_connected = false;
    panel->camera_subscribed = false;
    panel->camera_online = false;
    panel->camera_next_retry = now_ms() + CAMERA_RETRY_INTERVAL_MS;
}

static void camera_flush(Panel *panel)
{
    bool pending = false;
    if (panel->camera == NULL) return;
    ErrorCode error = ipc_connection_flush(panel->camera, &pending);
    if (error != CORE_OK) {
        camera_disconnect(panel, true);
        panel->redraw_pending = true;
        return;
    }
    if (panel->camera_source != 0) {
        EventMask mask = EVENT_READABLE | (pending ? EVENT_WRITABLE : 0);
        (void)app_event_update_fd(panel->app, panel->camera_source, mask);
    }
}

static void camera_handle_message(Panel *panel, const IpcMessage *message)
{
    if (message->type == CAM_SUBSCRIBE_RESULT) {
        if (message->payload.size < 4) return;
        u32 result = read_u32(message->payload.data);
        if (result != (u32)CORE_OK) {
            report("PUNos camera: subscribe rejected\n");
            camera_disconnect(panel, true);
            return;
        }
        panel->camera_subscribed = true;
        report("PUNos camera: subscribed\n");
        panel->redraw_pending = true;
        return;
    }
    if (message->type == CAM_READY) {
        if (message->payload.size < 20) return;
        i32 width = (i32)read_u32(message->payload.data + 4);
        i32 height = (i32)read_u32(message->payload.data + 8);
        if (width > 0 && height > 0 &&
            (u64)width <= CAMERA_BUFFER_WIDTH &&
            (u64)height <= CAMERA_BUFFER_HEIGHT) {
            panel->camera_width = width;
            panel->camera_height = height;
        }
        panel->camera_fps = read_u32(message->payload.data + 12);
        report("PUNos camera: ready\n");
        panel->redraw_pending = true;
        return;
    }
    if (message->type == CAM_FRAME) {
        if (message->payload.size < CAM_FRAME_HEADER_SIZE) return;
        u64 sequence = read_u64(message->payload.data);
        usize bytes = (usize)read_u32(message->payload.data + 16);
        if (panel->camera_frame == NULL || panel->camera_width <= 0 ||
            panel->camera_height <= 0) return;
        usize expected = (usize)panel->camera_width * (usize)panel->camera_height * 2u;
        if (bytes < expected || bytes > CAMERA_BUFFER_SIZE ||
            message->payload.size < CAM_FRAME_HEADER_SIZE + bytes) return;
        for (usize i = 0; i < expected; ++i)
            panel->camera_frame[i] = message->payload.data[CAM_FRAME_HEADER_SIZE + i];
        panel->camera_frame_size = expected;
        panel->camera_sequence = sequence;
        panel->camera_frames++;
        panel->camera_online = true;
        panel->redraw_pending = true;
        return;
    }
    if (message->type == CAM_DEVICE_LOST || message->type == CAM_ERROR) {
        report("PUNos camera: device lost\n");
        camera_disconnect(panel, true);
        panel->redraw_pending = true;
    }
}

static void camera_on_event(AppHandle app, AppEventSourceId source, EventMask mask,
                            void *context)
{
    Panel *panel = context;
    (void)app;
    (void)source;

    if (panel->camera == NULL) return;
    if ((mask & EVENT_WRITABLE) != 0) camera_flush(panel);
    if (panel->camera == NULL) return;
    if ((mask & (EVENT_READABLE | EVENT_HANGUP | EVENT_ERROR)) != 0) {
        for (usize i = 0; i < 64 && panel->camera != NULL; ++i) {
            IpcReceiveStatus status = IPC_RECEIVE_STATUS_NO_MESSAGE;
            IpcMessage message = { 0 };
            ErrorCode error = ipc_connection_receive(panel->camera, &status, &message);
            if (error != CORE_OK) {
                camera_disconnect(panel, true);
                panel->redraw_pending = true;
                break;
            }
            if (status == IPC_RECEIVE_STATUS_NO_MESSAGE) break;
            if (status == IPC_RECEIVE_STATUS_PEER_CLOSED) {
                camera_disconnect(panel, true);
                panel->redraw_pending = true;
                break;
            }
            camera_handle_message(panel, &message);
            (void)ipc_message_destroy(&message);
        }
    }
    if (panel->camera != NULL && panel->redraw_pending) draw_if_possible(panel);
}

static void camera_try_connect(Panel *panel)
{
    String endpoint;
    IpcConnectionHandle connection = NULL;
    IpcConnectionState state = IPC_CONNECTION_STATE_CONNECTING;
    i32 fd;

    if (panel->camera != NULL || panel->app == NULL) return;
    if (now_ms() < panel->camera_next_retry) return;
    endpoint = make_string(CAMERA_ENDPOINT);
    if (endpoint.data == NULL) return;
    ErrorCode error = ipc_connection_begin_connect(&endpoint, &connection);
    (void)string_destroy(&endpoint);
    if (error != CORE_OK) {
        panel->camera_next_retry = now_ms() + CAMERA_RETRY_INTERVAL_MS;
        return;
    }
    error = ipc_connection_finish_connect(connection, &state);
    if (error != CORE_OK || state != IPC_CONNECTION_STATE_OPEN) {
        (void)ipc_connection_close(&connection);
        panel->camera_next_retry = now_ms() + CAMERA_RETRY_INTERVAL_MS;
        return;
    }
    error = ipc_connection_get_fd(connection, &fd);
    if (error != CORE_OK) {
        (void)ipc_connection_close(&connection);
        panel->camera_next_retry = now_ms() + CAMERA_RETRY_INTERVAL_MS;
        return;
    }
    panel->camera = connection;
    error = app_event_add_fd(panel->app, fd, EVENT_READABLE, camera_on_event,
                             panel, &panel->camera_source);
    if (error != CORE_OK) {
        panel->camera_source = 0;
        (void)ipc_connection_close(&panel->camera);
        panel->camera_next_retry = now_ms() + CAMERA_RETRY_INTERVAL_MS;
        return;
    }
    panel->camera_connected = true;
    report("PUNos camera: connected\n");

    u8 payload[2] = { 1, 0 }; /* v1 subscription: inline YUYV frames. */
    IpcMessage message = { CAM_SUBSCRIBE, { payload, sizeof(payload) } };
    error = ipc_connection_send(panel->camera, &message);
    if (error != CORE_OK) {
        camera_disconnect(panel, true);
        panel->redraw_pending = true;
        return;
    }
    camera_flush(panel);
    panel->redraw_pending = true;
}

/* ------------------------------------------------------------------------ */
/* Settings changes                                                         */
/* ------------------------------------------------------------------------ */

static void on_timer(AppHandle app, AppEventSourceId source, EventMask mask,
                     void *context);

static void restart_timer(Panel *panel)
{
    u64 period = (u64)panel->refresh_seconds * 1000u;
    if (panel->timer_source != 0)
        (void)app_event_remove(panel->app, panel->timer_source);
    panel->timer_source = 0;
    (void)app_event_create_timer(panel->app, period, period, on_timer, panel,
                                 &panel->timer_source);
}

static void change_refresh(Panel *panel, u32 seconds)
{
    if (panel->refresh_seconds == seconds) return;
    panel->refresh_seconds = seconds;
    (void)store_u64_setting(panel, "ui.refresh.seconds", seconds);
    report("PUNos panel: settings saved\n");
    restart_timer(panel);
}

static void change_accent(Panel *panel, u32 index)
{
    if (panel->accent_index == index || index >= 4) return;
    panel->accent_index = index;
    (void)store_u64_setting(panel, "ui.accent", index);
    report("PUNos panel: settings saved\n");
}

/* ------------------------------------------------------------------------ */
/* Events                                                                   */
/* ------------------------------------------------------------------------ */

static void on_timer(AppHandle app, AppEventSourceId source, EventMask mask,
                     void *context)
{
    Panel *panel = context;
    (void)app;
    (void)source;
    (void)mask;
    camera_try_connect(panel);
    panel->redraw_pending = true;
    draw_if_possible(panel);
}

static void handle_pointer(Panel *panel, i32 x, i32 y)
{
    u32 width = panel->view_width;
    u32 height = panel->view_height;
    u32 nav_top = height >= 160 ? height - 160 : 0;

    if ((u32)y >= nav_top) {
        u32 button = width / 4;
        if (button != 0) {
            u32 index = (u32)x / button;
            if (index > 3) index = 3;
            panel->page = (Page)index;
            panel->redraw_pending = true;
        }
        return;
    }
    if (panel->page == PAGE_SETTINGS) {
        for (u32 i = 0; i < 4; ++i) {
            Rect rect;
            swatch_rect(panel, i, &rect);
            if (inside_rect(rect, x, y)) {
                change_accent(panel, i);
                panel->redraw_pending = true;
                return;
            }
        }
        for (u32 i = 0; i < 3; ++i) {
            Rect rect;
            interval_rect(panel, i, &rect);
            if (inside_rect(rect, x, y)) {
                change_refresh(panel, REFRESH_OPTIONS[i]);
                panel->redraw_pending = true;
                return;
            }
        }
        Rect reset = reset_rect(panel);
        if (inside_rect(reset, x, y)) {
            change_accent(panel, 0);
            change_refresh(panel, 1);
            panel->redraw_pending = true;
            return;
        }
    }
    if (panel->page == PAGE_STATUS) {
        Rect preview = { 64, 1150 + 76, 640, 480 };
        if (inside_rect(preview, x, y)) {
            panel->page = PAGE_CAMERA;
            panel->redraw_pending = true;
        }
    }
}

static void handle_touch(Panel *panel, const GuiWindowTouchEvent *touch)
{
    if (touch->phase != GUI_TOUCH_DOWN) return;
    handle_pointer(panel, touch->x, touch->y);
}

static void on_ui_event(UiViewHandle view, const UiEvent *event, void *opaque)
{
    Panel *panel = opaque;
    (void)view;

    if (event->kind == UI_EVENT_READY) {
        report("PUNos panel: view ready\n");
        (void)ui_view_publish(panel->view);
    } else if (event->kind == UI_EVENT_CONFIGURE) {
        panel->configured = event->error == CORE_OK;
        if (panel->configured) {
            if (event->configure.width != 0) panel->view_width = event->configure.width;
            if (event->configure.height != 0) panel->view_height = event->configure.height;
            report("PUNos panel: configured\n");
            camera_try_connect(panel);
            panel->redraw_pending = true;
            draw_if_possible(panel);
        } else {
            report("PUNos panel: configure failed\n");
        }
    } else if (event->kind == UI_EVENT_BUFFER_AVAILABLE) {
        if (panel->redraw_pending) draw_if_possible(panel);
    } else if (event->kind == UI_EVENT_FRAME_DONE) {
        if (panel->frame_in_flight) {
            panel->frame_in_flight = false;
            if (panel->in_flight_has_camera &&
                !panel->reported_camera_presented) {
                report("PUNos panel: camera frame presented\n");
                panel->reported_camera_presented = true;
            }
        }
        if (panel->redraw_pending) draw_if_possible(panel);
    } else if (event->kind == UI_EVENT_REDRAW) {
        panel->redraw_pending = true;
        draw_if_possible(panel);
    } else if (event->kind == UI_EVENT_TOUCH) {
        handle_touch(panel, &event->touch);
        draw_if_possible(panel);
    } else if (event->kind == UI_EVENT_POINTER) {
        if (event->pointer.phase == GUI_POINTER_DOWN) {
            handle_pointer(panel, event->pointer.x, event->pointer.y);
            draw_if_possible(panel);
        }
    } else if (event->kind == UI_EVENT_KEY) {
        /* Linux evdev codes: KEY_1..KEY_4 (2..5) select the four pages. */
        if (event->key.phase == GUI_KEY_DOWN ||
            event->key.phase == GUI_KEY_REPEAT) {
            u32 code = event->key.key_code;
            if (code >= 2 && code <= 5) {
                panel->page = (Page)(code - 2);
                panel->redraw_pending = true;
                draw_if_possible(panel);
            } else if (panel->page == PAGE_SETTINGS &&
                       event->key.phase == GUI_KEY_DOWN) {
                if (code == 105) { /* KEY_LEFT */
                    change_accent(panel,
                                  (panel->accent_index + 3u) % 4u);
                    panel->redraw_pending = true;
                    draw_if_possible(panel);
                } else if (code == 106) { /* KEY_RIGHT */
                    change_accent(panel,
                                  (panel->accent_index + 1u) % 4u);
                    panel->redraw_pending = true;
                    draw_if_possible(panel);
                } else if (code == 103 || code == 108) { /* KEY_UP/DOWN */
                    u32 current = 0;
                    for (u32 i = 0; i < 3; ++i) {
                        if (panel->refresh_seconds == REFRESH_OPTIONS[i])
                            current = i;
                    }
                    if (code == 103)
                        current = (current + 2u) % 3u;
                    else
                        current = (current + 1u) % 3u;
                    change_refresh(panel, REFRESH_OPTIONS[current]);
                    panel->redraw_pending = true;
                    draw_if_possible(panel);
                }
            }
        }
    } else if (event->kind == UI_EVENT_CLOSE_REQUESTED) {
        (void)ui_view_respond_close(panel->view, event->close.close_serial,
                                    GUI_CLOSE_ALLOW);
        (void)app_request_quit(panel->app);
    } else if (event->kind == UI_EVENT_SERVICE_ERROR) {
        panel->frame_in_flight = false;
        if (!event->recoverable) {
            report("PUNos panel: service error\n");
            (void)app_request_quit(panel->app);
        }
    }
}

int main(int argc, char **argv, char **envp)
{
    Panel *panel = &panel_state;
    MemoryBlock frame_block = { NULL, 0 };
    UiConfig ui_config = { UI_BUFFER_COUNT_MAX };
    UiViewConfig view_config = {
        .title = "PUNos System Panel",
        .role = UI_VIEW_ROLE_APP,
        .flags = UI_VIEW_ACCEPTS_KEYBOARD,
        .handler = on_ui_event,
        .context = panel
    };
    AppConfig app_config = { "system-panel", "system-panel" };
    ErrorCode result;
    int exit_code = 1;

    (void)argc;
    (void)argv;
    (void)envp;
    *panel = (Panel){ .page = PAGE_STATUS, .refresh_seconds = 1,
                      .view_width = 1080, .view_height = 1920,
                      .start_ms = now_ms() };
    report("PUNos panel: starting\n");

    start_database(panel);
    if (memory_allocate(CAMERA_BUFFER_SIZE, &frame_block) == CORE_OK)
        panel->camera_frame = frame_block.data;
    if (panel->camera_frame != NULL)
        panel->camera_frame_size = 0;

    result = app_create(&app_config, &panel->app);
    if (result == CORE_OK) result = ui_initialize(panel->app, &ui_config, &panel->ui);
    if (result == CORE_OK) {
        result = ui_view_create(panel->ui, &view_config, &panel->view);
        if (result == CORE_OK)
            report("PUNos panel: view created\n");
    }
    if (result == CORE_OK) {
        restart_timer(panel);
        result = app_run(panel->app);
    }
    if (result != CORE_OK) report("PUNos panel: failed\n");

    if (panel->app != NULL) {
        if (panel->timer_source != 0)
            (void)app_event_remove(panel->app, panel->timer_source);
        camera_disconnect(panel, true);
    }
    if (panel->view != NULL) (void)ui_view_destroy(&panel->view);
    if (panel->ui != NULL) (void)ui_shutdown(&panel->ui);
    if (panel->app != NULL) (void)app_destroy(&panel->app);
    if (panel->db != NULL) (void)db_close(&panel->db);
    if (frame_block.data != NULL) (void)memory_free(&frame_block);
    exit_code = result == CORE_OK ? 0 : 1;
    return exit_code;
}
