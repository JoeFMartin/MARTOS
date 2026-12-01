// The desktop (spec section 14): what is always on the screen when the system starts
// to a desktop. Its window is the whole screen, behind every other, if the display's
// parameter GROUND names this module; if not, it does nothing. A bar runs along the
// top, with the account and the date and time; a dock runs down the left, with a mark
// for each program of the file DOCK. Pressing a mark starts the program, by the
// sentence its record holds, or brings its window to the front; pressing the mark of
// the window that has the keyboard puts that window out of sight. The rest of the
// screen is the work area, which the display keeps other windows within.
#include "declared.h"

constexpr uint64_t bar_high = 30;
constexpr uint64_t dock_wide = 68;
constexpr uint64_t mark = 44; // a program's mark: a square of this side
constexpr uint64_t gap = 12;
constexpr uint64_t most_marks = 16;

static uint64_t window, wide, high, cell_wide, cell_high;
static uint8_t request_bytes[1 << 16];
static uint8_t dock_bytes[1 << 12]; // the records of DOCK
static struct text dock;
static uint8_t windows_bytes[1 << 13]; // the windows there are, as the display lists them
static struct text windows;
static uint64_t minute_shown;

// Asks a module something in this module's own name, and keeps the records of the
// reply where later calls leave them. Returns false if it failed or is too long.
static bool asked(struct text module, const struct builder *ask, uint8_t *bytes, uint64_t room,
                  struct text *kept) {
    struct text why = {};
    struct text answer = module_call_own(module, built(ask));
    if (reply_failed(&answer, &why) || answer.length > room) {
        return false;
    }
    memcpy(bytes, answer.bytes, answer.length);
    *kept = (struct text){bytes, answer.length};
    return true;
}

// Reads the windows there are. Returns whether anything of them has changed.
static bool windows_read(void) {
    static uint8_t now_bytes[sizeof windows_bytes];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text now = {};
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("WINDOWS"));
    if (!asked(TEXT("DISPLAY"), &ask, now_bytes, sizeof now_bytes, &now) ||
        text_same(now, windows)) {
        return false;
    }
    memcpy(windows_bytes, now.bytes, now.length);
    windows = (struct text){windows_bytes, now.length};
    return true;
}

// The window of a program, if it has one open: the one with the keyboard, if any of
// its windows has. A program's windows are its module's, or a copy's of it, whose name
// goes on with # or @.
static struct text window_of(struct text module) {
    struct text found = {};
    struct text record = {};
    for (struct text rest = windows; set_next(&rest, &record);) {
        struct text owner = record_part(record, 2, 0, 0);
        bool its = owner.length >= module.length &&
                   text_same((struct text){owner.bytes, module.length}, module) &&
                   (owner.length == module.length || owner.bytes[module.length] == '#' ||
                    owner.bytes[module.length] == '@');
        if (its && (found.length == 0 || text_same(record_part(record, 9, 0, 0), TEXT("YES")))) {
            found = record;
        }
    }
    return found;
}

// The record of the dock's mark at a place, counted from 1, or nothing.
static struct text mark_at(uint64_t place) {
    uint8_t bytes[8];
    struct builder number = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&number, (struct text){});
    build_number(&number, 0, place);
    return set_find(dock, (struct text){bytes + 4, number.length - 4});
}

// Adds a rectangle to a frame; its colour is a name or digits, as the display takes them.
static void build_rect(struct builder *frame, uint64_t x, uint64_t y, uint64_t across,
                       uint64_t down, struct text colour) {
    build_record(frame, TEXT("RECT"));
    build_number(frame, field_mark, x);
    build_number(frame, field_mark, y);
    build_number(frame, field_mark, across);
    build_number(frame, field_mark, down);
    build_field(frame, colour);
}

static void build_words(struct builder *frame, uint64_t x, uint64_t y, struct text colour,
                        struct text words) {
    build_record(frame, TEXT("TEXT"));
    build_number(frame, field_mark, x);
    build_number(frame, field_mark, y);
    build_field(frame, colour);
    build_field(frame, words);
}

// Draws the ground: the background, shaded from one colour at the top to another at
// the bottom; the bar; and the dock.
static void draw(void) {
    static const uint8_t from[3] = {0x2b, 0x21, 0x3f};
    static const uint8_t to[3] = {0x8c, 0x3f, 0x5e};
    constexpr uint64_t bands = 48;
    struct builder frame = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text record = {};
    build_record(&ask, TEXT("TIME"));
    struct text answer = module_call_own(TEXT("CORE"), built(&ask));
    uint64_t seconds = text_number(record_part(set_find(answer, TEXT("TIME")), 2, 0, 0));
    struct text when = text_time(seconds); // 2024-03-05 14:07:09: the date and the minute are shown
    minute_shown = seconds / 60;
    build_record(&frame, TEXT("FRAME"));
    build_number(&frame, field_mark, window);
    for (uint64_t band = 0; band < bands; band++) {
        uint8_t colour[6];
        for (uint64_t part = 0; part < 3; part++) {
            uint64_t shade = (from[part] * (bands - 1 - band) + to[part] * band) / (bands - 1);
            colour[2 * part] = (uint8_t)"0123456789ABCDEF"[shade >> 4];
            colour[2 * part + 1] = (uint8_t)"0123456789ABCDEF"[shade & 15];
        }
        build_rect(&frame, 0, high * band / bands, wide,
                   high * (band + 1) / bands - high * band / bands,
                   (struct text){colour, sizeof colour});
    }
    uint64_t text_down = bar_high > cell_high ? (bar_high - cell_high) / 2 : 0;
    build_rect(&frame, 0, 0, wide, bar_high, TEXT("111118"));
    // The account is the one this module's own window is of.
    for (struct text rest = windows; set_next(&rest, &record);) {
        if (text_number(record_part(record, 0, 0, 0)) == window) {
            build_words(&frame, 12, text_down, TEXT("TEXT"), record_part(record, 3, 0, 0));
        }
    }
    build_words(&frame, wide > 16 * cell_wide ? (wide - 16 * cell_wide) / 2 : 0, text_down,
                TEXT("TEXT"), (struct text){when.bytes, when.length < 16 ? when.length : 16});
    build_rect(&frame, 0, bar_high, dock_wide, high - bar_high, TEXT("111118D8"));
    for (uint64_t place = 1; place <= most_marks && (record = mark_at(place)).length > 0; place++) {
        struct text title = record_part(record, 1, 0, 0);
        struct text colour = record_part(record, 4, 0, 0);
        struct text open = window_of(record_part(record, 2, 0, 0));
        uint64_t x = (dock_wide - mark) / 2;
        uint64_t y = bar_high + gap + (place - 1) * (mark + gap);
        build_rect(&frame, x, y, mark, mark, colour.length > 0 ? colour : TEXT("HIGHLIGHT"));
        build_words(&frame, x + (mark > cell_wide ? (mark - cell_wide) / 2 : 0),
                    y + (mark > cell_high ? (mark - cell_high) / 2 : 0), TEXT("F4F4F6"),
                    (struct text){title.bytes, title.length > 0 ? 1 : 0});
        if (open.length > 0) {
            // Running: a sign beside the mark, longer if its window has the keyboard.
            bool keys = text_same(record_part(open, 9, 0, 0), TEXT("YES"));
            build_rect(&frame, 3, y + mark / 2 - (keys ? 12 : 3), 4, keys ? 24 : 6, TEXT("F4F4F6"));
        }
    }
    module_call_own(TEXT("DISPLAY"), built(&frame));
}

// BEGIN: the manager's request once the system is up. The whole screen is asked for,
// and with it the top and the left of it for the bar and the dock.
void do_begin(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text why = {};
    (void)reply;
    (void)request;
    build_record(&ask, TEXT("OPEN"));
    build_field(&ask, TEXT("Desktop"));
    build_field(&ask, (struct text){});
    build_field(&ask, (struct text){});
    build_number(&ask, field_mark, 0);
    build_number(&ask, field_mark, 0);
    build_number(&ask, field_mark, bar_high);
    build_number(&ask, field_mark, dock_wide);
    build_field(&ask, TEXT("GROUND"));
    struct text answer = module_call_own(TEXT("DISPLAY"), built(&ask));
    if (reply_failed(&answer, &why)) {
        return; // the screen is the terminal's: there is no desktop to show
    }
    struct text made = set_find(answer, TEXT("WINDOW"));
    window = text_number(record_part(made, 1, 0, 0));
    wide = text_number(record_part(made, 2, 0, 0));
    high = text_number(record_part(made, 3, 0, 0));
    cell_wide = text_number(record_part(made, 4, 0, 0));
    cell_high = text_number(record_part(made, 5, 0, 0));
    ask.length = 0;
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("DOCK"));
    build_part(&ask, value_mark, TEXT("SYSTEM"));
    asked(TEXT("STORAGE"), &ask, dock_bytes, sizeof dock_bytes, &dock);
    windows_read();
    draw();
    // Twice a second, to see what windows have come and gone and what the time is.
    ask.length = 0;
    build_record(&ask, TEXT("TIMER"));
    build_number(&ask, field_mark, 50);
    build_field(&ask, TEXT("EVERY"));
    module_call_own(TEXT("CORE"), built(&ask));
}

// TIMER: the ground is drawn again if the windows have changed, or the minute has.
void do_timer(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    (void)reply;
    if (window == 0 || !text_same(request->module, TEXT("CORE"))) {
        return;
    }
    build_record(&ask, TEXT("TIME"));
    struct text answer = module_call_own(TEXT("CORE"), built(&ask));
    uint64_t seconds = text_number(record_part(set_find(answer, TEXT("TIME")), 2, 0, 0));
    if (windows_read() || seconds / 60 != minute_shown) {
        draw();
    }
}

// POINTER: from the display, when the pointer is pressed or let go on the ground: the
// window's number, DOWN or UP, and where. A press on a mark of the dock acts on it.
void do_pointer(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    uint64_t x = text_number(record_part(request->record, 3, 0, 0));
    uint64_t y = text_number(record_part(request->record, 4, 0, 0));
    (void)reply;
    if (window == 0 || !text_same(record_part(request->record, 2, 0, 0), TEXT("DOWN")) ||
        x >= dock_wide || y < bar_high + gap / 2) {
        return;
    }
    struct text record = mark_at((y - bar_high - gap / 2) / (mark + gap) + 1);
    if (record.length == 0) {
        return;
    }
    windows_read();
    struct text open = window_of(record_part(record, 2, 0, 0));
    if (open.length > 0) {
        // Its window comes to the front and has the keyboard; or, if it has the
        // keyboard already, goes out of sight.
        bool keys = text_same(record_part(open, 9, 0, 0), TEXT("YES"));
        build_record(&ask, TEXT("WRITE"));
        build_field(&ask, TEXT("WINDOWS"));
        build_record(&ask, record_part(open, 0, 0, 0));
        for (uint64_t field = 1; field <= 8; field++) {
            build_field(&ask, (struct text){});
        }
        build_field(&ask, keys ? (struct text){} : TEXT("YES"));
        build_field(&ask, keys ? TEXT("SMALL") : (struct text){});
        module_call_own(TEXT("DISPLAY"), built(&ask));
    } else if (record_part(record, 3, 0, 0).length > 0) {
        // It is started as it would be at the terminal: by its sentence.
        build_record(&ask, TEXT("SENTENCE"));
        build_field(&ask, record_part(record, 3, 0, 0));
        module_call_own(TEXT("READER"), built(&ask));
    }
    windows_read();
    draw();
}

// KEY: the ground has the keyboard when no window has. Nothing is done with it yet.
void do_key(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
}
