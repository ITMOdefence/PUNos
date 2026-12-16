#include <appframework/app.h>
#include <uilib/ui.h>
#include <punos/syscall/syscall.h>

typedef struct Demo {
    AppHandle app;
    UiViewHandle view;
    bool configured;
    bool frame_submitted;
} Demo;

static void report(const char *text)
{
    usize length = 0;
    while (text[length] != '\0') ++length;
    (void)write(STDERR_FILENO, text, length);
}

static void fill_rect(UiMappedBuffer *mapping, u32 x0, u32 y0, u32 x1, u32 y1,
                      u8 red, u8 green, u8 blue)
{
    u32 y;

    if (x1 > mapping->width) x1 = mapping->width;
    if (y1 > mapping->height) y1 = mapping->height;
    for (y = y0; y < y1; ++y) {
        u8 *row = mapping->data + (usize)y * mapping->width * 4;
        u32 x;
        for (x = x0; x < x1; ++x) {
            row[x * 4] = blue;
            row[x * 4 + 1] = green;
            row[x * 4 + 2] = red;
            row[x * 4 + 3] = 0xff;
        }
    }
}

static void fill_circle(UiMappedBuffer *mapping, u32 cx, u32 cy, u32 radius,
                        u8 red, u8 green, u8 blue)
{
    i32 y;
    i32 r = (i32)radius;

    for (y = -r; y <= r; ++y) {
        i32 x;
        for (x = -r; x <= r; ++x) {
            u32 px;
            u32 py;
            u8 *pixel;
            if (x * x + y * y > r * r) continue;
            px = (u32)((i32)cx + x);
            py = (u32)((i32)cy + y);
            if (px >= mapping->width || py >= mapping->height) continue;
            pixel = mapping->data + ((usize)py * mapping->width + px) * 4;
            pixel[0] = blue;
            pixel[1] = green;
            pixel[2] = red;
            pixel[3] = 0xff;
        }
    }
}

static void draw_if_possible(Demo *demo)
{
    UiMappedBuffer mapping;
    GuiRect full;
    u32 width;
    u32 height;

    if (!demo->configured || demo->frame_submitted ||
        ui_view_acquire_buffer(demo->view, &mapping) != CORE_OK) return;
    report("PUNos guidemo: drawing\n");
    width = mapping.width;
    height = mapping.height;

    /* A deliberately simple but recognizable screen: dark background,
     * accent header, a content card with rows and a circular action button. */
    fill_rect(&mapping, 0, 0, width, height, 0x20, 0x28, 0x38);
    fill_rect(&mapping, 0, 0, width, height / 8, 0xe0, 0x90, 0x40);
    fill_rect(&mapping, 0, height / 8, width, height / 8 + 8,
              0xb0, 0x70, 0x30);
    fill_rect(&mapping, width / 10, height / 4, width - width / 10,
              height * 5 / 8, 0xf2, 0xf2, 0xf2);
    fill_rect(&mapping, width / 10, height / 4, width - width / 10,
              height / 4 + height / 20, 0x30, 0x80, 0x90);
    fill_rect(&mapping, width / 7, height * 17 / 40, width - width / 7,
              height * 17 / 40 + height / 32, 0xd8, 0xd8, 0xd8);
    fill_rect(&mapping, width / 7, height * 21 / 40, width - width / 7,
              height * 21 / 40 + height / 32, 0xd8, 0xd8, 0xd8);
    fill_rect(&mapping, width / 7, height * 25 / 40, width * 4 / 7,
              height * 25 / 40 + height / 32, 0xd8, 0xd8, 0xd8);
    fill_circle(&mapping, width / 2, height * 9 / 16, height / 24,
                0xe0, 0x90, 0x40);
    fill_rect(&mapping, 0, height - height / 12, width, height,
              0x18, 0x1c, 0x24);
    fill_rect(&mapping, width / 8, height - height / 16, width / 8 + 80,
              height - height / 16 + 80, 0xe0, 0x90, 0x40);
    fill_rect(&mapping, width * 3 / 8, height - height / 16,
              width * 3 / 8 + 80, height - height / 16 + 80,
              0x50, 0x58, 0x68);
    fill_rect(&mapping, width * 5 / 8, height - height / 16,
              width * 5 / 8 + 80, height - height / 16 + 80,
              0x50, 0x58, 0x68);
    fill_rect(&mapping, width * 7 / 8 - 80, height - height / 16,
              width * 7 / 8, height - height / 16 + 80,
              0x50, 0x58, 0x68);

    full = (GuiRect){ 0, 0, mapping.width, mapping.height };
    if (ui_view_damage(demo->view, &full, 1) == CORE_OK &&
        ui_view_present(demo->view, mapping.buffer) == CORE_OK)
        demo->frame_submitted = true;
}

static void on_ui_event(UiViewHandle view, const UiEvent *event, void *opaque)
{
    Demo *demo = opaque;
    (void)view;
    if (event->kind == UI_EVENT_READY) {
        report("PUNos guidemo: view ready\n");
        (void)ui_view_publish(demo->view);
    } else if (event->kind == UI_EVENT_CONFIGURE) {
        report(event->error == CORE_OK ?
               "PUNos guidemo: configured\n" :
               "PUNos guidemo: configure failed\n");
        demo->configured = event->error == CORE_OK;
        draw_if_possible(demo);
    } else if (event->kind == UI_EVENT_BUFFER_AVAILABLE) {
        draw_if_possible(demo);
    } else if (event->kind == UI_EVENT_REDRAW) {
        demo->frame_submitted = false;
        draw_if_possible(demo);
    } else if (event->kind == UI_EVENT_FRAME_DONE) {
        /* Keep the demo alive so the displayed frame remains observable in
         * the graphical profile and can be captured by the software backend. */
        (void)event;
    } else if (event->kind == UI_EVENT_CLOSE_REQUESTED) {
        (void)ui_view_respond_close(demo->view, event->close.close_serial,
                                    GUI_CLOSE_ALLOW);
        (void)app_request_quit(demo->app);
    } else if (event->kind == UI_EVENT_SERVICE_ERROR) {
        report("PUNos guidemo: service error\n");
        (void)app_request_quit(demo->app);
    }
}

int main(void)
{
    AppConfig app_config = { "hello-ui", "hello-ui" };
    UiConfig ui_config = { UI_BUFFER_COUNT_DEFAULT };
    UiViewConfig view_config = {
        .title = "PUNos UI demo",
        .role = UI_VIEW_ROLE_APP,
        .handler = on_ui_event
    };
    UiContextHandle ui = NULL;
    Demo demo = { 0 };
    report("PUNos guidemo: starting\n");
    ErrorCode result = app_create(&app_config, &demo.app);
    if (result == CORE_OK) report("PUNos guidemo: app created\n");
    else report("PUNos guidemo: app create failed\n");

    if (result == CORE_OK) result = ui_initialize(demo.app, &ui_config, &ui);
    if (result == CORE_OK) report("PUNos guidemo: ui initialized\n");
    else report("PUNos guidemo: ui initialize failed\n");
    view_config.context = &demo;
    if (result == CORE_OK) result = ui_view_create(ui, &view_config, &demo.view);
    if (result == CORE_OK) report("PUNos guidemo: view created\n");
    else report("PUNos guidemo: view create failed\n");
    if (result == CORE_OK) result = app_run(demo.app);
    if (demo.view != NULL) (void)ui_view_destroy(&demo.view);
    if (ui != NULL) (void)ui_shutdown(&ui);
    if (demo.app != NULL) (void)app_destroy(&demo.app);
    if (result != CORE_OK) report("PUNos guidemo: failed\n");
    return result == CORE_OK ? 0 : 1;
}
