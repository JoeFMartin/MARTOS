// Sketch, a first graphical program (spec section 7): the pointer, pressed and moved
// over its window, draws lines; the key C clears them. It shows what a program does
// to appear on the screen: it opens a window, sends a picture once, and from then on
// sends everything the window shows as one set of drawing instructions.
#include "declared.h"

static uint64_t window;

// The lines drawn: points, each joined to the one before unless it begins a line.
constexpr uint64_t most_points = 2000;
static struct {
    uint16_t x, y;
    bool begins;
} points[most_points];
static uint64_t point_count;
static bool drawing;

static uint8_t request_bytes[1 << 17];

// The pen's tip is a picture: a small disc, made here and sent once.
constexpr uint64_t tip = 9;

static void send_tip(void) {
    static uint8_t pixels[tip * tip * 4];
    struct builder image = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    for (uint64_t row = 0; row < tip; row++) {
        for (uint64_t column = 0; column < tip; column++) {
            int64_t across = (int64_t)column - (int64_t)tip / 2;
            int64_t down = (int64_t)row - (int64_t)tip / 2;
            bool in_disc = across * across + down * down <= (int64_t)(tip / 2 * (tip / 2));
            // Orange inside the disc, the window's dark ground outside it.
            static const uint8_t colours[2][4] = {{0x14, 0x0f, 0x0c, 0}, {0x20, 0x90, 0xf0, 0}};
            memcpy(pixels + (row * tip + column) * 4, colours[in_disc ? 1 : 0], 4);
        }
    }
    build_record(&image, TEXT("IMAGE"));
    build_number(&image, field_mark, window);
    build_field(&image, TEXT("TIP"));
    build_number(&image, field_mark, tip);
    build_number(&image, field_mark, tip);
    build_record(&image, TEXT("PIXELS"));
    build_field(&image, (struct text){pixels, sizeof pixels});
    module_call(TEXT("DISPLAY"), built(&image));
}

// Sends the display module everything the window shows.
static void draw(void) {
    struct builder frame = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&frame, TEXT("FRAME"));
    build_number(&frame, field_mark, window);
    build_record(&frame, TEXT("TEXT"));
    build_text(&frame, TEXT("\xfe"
                            "8\xfe"
                            "8\xfe"
                            "DIM\xfe"
                            "Press and move the pointer to draw. C clears."));
    for (uint64_t index = 1; index < point_count; index++) {
        if (!points[index].begins) {
            build_record(&frame, TEXT("LINE"));
            build_number(&frame, field_mark, points[index - 1].x);
            build_number(&frame, field_mark, points[index - 1].y);
            build_number(&frame, field_mark, points[index].x);
            build_number(&frame, field_mark, points[index].y);
            build_field(&frame, TEXT("TEXT"));
        }
    }
    if (point_count > 0) {
        build_record(&frame, TEXT("IMAGE"));
        build_number(&frame, field_mark, points[point_count - 1].x - tip / 2);
        build_number(&frame, field_mark, points[point_count - 1].y - tip / 2);
        build_field(&frame, TEXT("TIP"));
    }
    module_call(TEXT("DISPLAY"), built(&frame));
}

// OPEN: what the verb SKETCH runs, in a copy of this module made for the call (its
// declaration says "lifetime: per-run"). Opens the window.
void do_open(const struct request *request, struct builder *reply) {
    struct builder open = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text why = {};
    (void)request;
    build_record(&open, TEXT("OPEN"));
    build_field(&open, TEXT("Sketch"));
    build_number(&open, field_mark, 480);
    build_number(&open, field_mark, 320);
    struct text answer = module_call(TEXT("DISPLAY"), built(&open));
    if (reply_failed(&answer, &why)) {
        reply_error(reply, why);
        module_end();
        return;
    }
    window = text_number(record_part(set_find(answer, TEXT("WINDOW")), 1, 0, 0));
    send_tip();
    draw();
}

// POINTER: from the display module, when the pointer does something over the window:
// the window's number, DOWN, UP or MOVE, and where.
void do_pointer(const struct request *request, struct builder *reply) {
    struct text what = record_part(request->record, 2, 0, 0);
    (void)reply;
    if (text_same(what, TEXT("MOVE")) && !drawing) {
        return;
    }
    drawing = !text_same(what, TEXT("UP"));
    if (point_count < most_points) {
        points[point_count].x = (uint16_t)text_number(record_part(request->record, 3, 0, 0));
        points[point_count].y = (uint16_t)text_number(record_part(request->record, 4, 0, 0));
        points[point_count++].begins = text_same(what, TEXT("DOWN"));
    }
    draw();
}

// KEY: from the display module, while the window has the keyboard.
void do_key(const struct request *request, struct builder *reply) {
    (void)reply;
    if (text_same(record_part(request->record, 1, 0, 0), TEXT("DOWN")) &&
        text_same(record_part(request->record, 2, 0, 0), TEXT("C"))) {
        point_count = 0;
        draw();
    }
}

// RESIZED: the window's size has changed, or the display module has been replaced
// and no longer has the picture.
void do_resized(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    send_tip();
    draw();
}

// CLOSED: the user has closed the window, so this copy's work is done.
void do_closed(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    module_end();
}

// CLOSING: the system is shutting down.
void do_closing(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    module_end();
}
