// The display module (spec section 7). It alone touches the screen. A program opens
// a window and sends, in one message, everything the window shows, as drawing
// instructions; the module keeps each window's last frame and puts the screen together
// from them. The terminal's window is the whole screen, and the strip at its bottom
// that holds the input line is never covered.
#include "abi.h"
#include "declared.h"

// The screen, which the core put at device_base, and the picture being put together
// for it. A pixel is 32 bits: red, green and blue in its low three bytes.
static uint32_t *const screen = (uint32_t *)device_base;
static uint32_t *picture;
static int64_t width, height, row_pixels;

// How things look (spec section 7, "Appearance"). The colours are parameters, each
// six hexadecimal digits: red, green, blue. They are read into these when they change.
static uint32_t background, text_colour, highlight, alert, dimmed;
constexpr int64_t scale = 2;  // screen pixels to one pixel of the font
constexpr int64_t strip = 22; // the height of a window's strip

static uint32_t shade(struct text digits) {
    uint32_t colour = 0;
    for (uint64_t at = 0; at < digits.length; at++) {
        uint8_t digit = digits.bytes[at];
        colour = colour << 4 | (digit <= '9' ? digit - '0' : (digit | 0x20) - 'a' + 10) % 16;
    }
    return colour;
}

static void take_colours(void) {
    background = shade(parameter_background);
    text_colour = shade(parameter_text);
    highlight = shade(parameter_highlight);
    alert = shade(parameter_alert);
    dimmed = shade(parameter_dim);
}

// The font: glyph width and height, then for each character its code point as four
// bytes and its rows, a byte each (see system/SYSTEM/FONTS).
static uint8_t font_bytes[1 << 16];
static struct text font;

constexpr uint64_t most_windows = 16;
constexpr uint64_t frame_room = 1 << 18;
struct window {
    uint64_t number; // 0 when this place is free
    uint8_t owner[32];
    uint64_t owner_length;
    uint8_t title[64];
    uint64_t title_length;
    int64_t x, y, wide, high; // where its contents are on the screen
    uint64_t raised;          // the window raised last is in front
    uint64_t frame_length;
    uint8_t frame[frame_room]; // its last frame: a set of drawing instructions
};
static struct window windows[most_windows];
static struct window *terminal; // the window that is the whole screen
static struct window *focus;    // the window that has the keyboard
static int64_t kept_clear;      // the height at the bottom that windows never cover
static uint64_t numbers;
static uint64_t raises;

// Critical alerts not yet acknowledged, oldest first (spec section 7, "Critical
// alerts"). The same alert arriving again is counted, not added.
constexpr uint64_t most_alerts = 16;
static struct {
    uint64_t event;
    uint64_t times;
    uint8_t text[150];
    uint64_t length;
} alerts[most_alerts];
static uint64_t alert_count;

// What may be drawn on just now.
static struct {
    int64_t left, top, right, bottom;
} clip;

static void fill(int64_t x, int64_t y, int64_t wide, int64_t high, uint32_t colour) {
    int64_t left = x < clip.left ? clip.left : x;
    int64_t top = y < clip.top ? clip.top : y;
    int64_t right = x + wide > clip.right ? clip.right : x + wide;
    int64_t bottom = y + high > clip.bottom ? clip.bottom : y + high;
    for (int64_t row = top; row < bottom; row++) {
        for (int64_t column = left; column < right; column++) {
            picture[row * width + column] = colour;
        }
    }
}

static int64_t magnitude(int64_t value) { return value < 0 ? -value : value; }

static void line(int64_t x, int64_t y, int64_t to_x, int64_t to_y, uint32_t colour) {
    int64_t across = magnitude(to_x - x);
    int64_t down = magnitude(to_y - y);
    int64_t steps = across > down ? across : down;
    for (int64_t step = 0; step <= steps; step++) {
        fill(x + (steps == 0 ? 0 : (to_x - x) * step / steps),
             y + (steps == 0 ? 0 : (to_y - y) * step / steps), 1, 1, colour);
    }
}

// Returns the rows of a character's picture, or of the font's mark for a missing one.
static const uint8_t *glyph(uint32_t character) {
    constexpr uint64_t code_bytes = 4;
    uint64_t glyph_bytes = code_bytes + font.bytes[1];
    const uint8_t *found = nullptr;
    for (uint64_t at = 2; at + glyph_bytes <= font.length; at += glyph_bytes) {
        uint32_t code = 0;
        memcpy(&code, font.bytes + at, code_bytes);
        if (code == character || (code == 0xfffd && found == nullptr)) {
            found = font.bytes + at + code_bytes;
        }
    }
    return found;
}

// Takes the next character off UTF-8 text.
static uint32_t next_character(struct text *text) {
    uint8_t first = *text->bytes;
    uint64_t more = first >= 0xf8   ? 0
                    : first >= 0xf0 ? 3
                    : first >= 0xe0 ? 2
                    : first >= 0xc0 ? 1
                                    : 0;
    uint32_t character = more == 0 ? first : first & (0x3f >> more);
    text->bytes++;
    text->length--;
    for (; more > 0 && text->length > 0; more--, text->bytes++, text->length--) {
        character = character << 6 | (*text->bytes & 0x3f);
    }
    return character;
}

static void write(int64_t x, int64_t y, uint32_t colour, struct text text) {
    if (font.length < 2) {
        return;
    }
    int64_t glyph_wide = font.bytes[0];
    int64_t glyph_high = font.bytes[1];
    for (; text.length > 0; x += glyph_wide * scale) {
        const uint8_t *rows = glyph(next_character(&text));
        for (int64_t row = 0; rows != nullptr && row < glyph_high; row++) {
            for (int64_t column = 0; column < glyph_wide; column++) {
                if ((rows[row] & (0x80 >> column)) != 0) {
                    fill(x + column * scale, y + row * scale, scale, scale, colour);
                }
            }
        }
    }
}

// A colour in an instruction is one of the appearance's names, or six hexadecimal
// digits: red, green, blue.
static uint32_t colour_of(struct text text) {
    if (text_same(text, TEXT("BACKGROUND"))) {
        return background;
    }
    if (text_same(text, TEXT("HIGHLIGHT"))) {
        return highlight;
    }
    if (text_same(text, TEXT("ALERT"))) {
        return alert;
    }
    if (text_same(text, TEXT("DIM"))) {
        return dimmed;
    }
    return text.length == 6 ? shade(text) : text_colour;
}

static int64_t number(struct text record, uint64_t field) {
    struct text text = record_part(record, field, 0, 0);
    bool negative = text.length > 0 && text.bytes[0] == '-';
    int64_t value =
        (int64_t)text_number(negative ? (struct text){text.bytes + 1, text.length - 1} : text);
    return negative ? -value : value;
}

// Draws a window's frame. The instructions, each a record (spec section 7, "How
// programs draw"), with positions measured from the window's top left corner:
//     RECT   x, y, width, height, colour
//     LINE   x, y, to x, to y, colour
//     TEXT   x, y, colour, the text
static void draw(const struct window *window) {
    struct text frame = {window->frame, window->frame_length};
    struct text record = {};
    while (set_next(&frame, &record)) {
        struct text kind = record_part(record, 0, 0, 0);
        int64_t x = window->x + number(record, 1);
        int64_t y = window->y + number(record, 2);
        if (text_same(kind, TEXT("RECT"))) {
            fill(x, y, number(record, 3), number(record, 4),
                 colour_of(record_part(record, 5, 0, 0)));
        } else if (text_same(kind, TEXT("LINE"))) {
            line(x, y, window->x + number(record, 3), window->y + number(record, 4),
                 colour_of(record_part(record, 5, 0, 0)));
        } else if (text_same(kind, TEXT("TEXT"))) {
            write(x, y, colour_of(record_part(record, 3, 0, 0)), record_part(record, 4, 0, 0));
        }
    }
}

// Puts the whole screen together: the terminal, then the other windows from the back
// to the front, each with its strip, none reaching into the part kept clear.
static void show(void) {
    if (picture == nullptr) {
        return;
    }
    clip.left = clip.top = 0;
    clip.right = width;
    clip.bottom = height;
    fill(0, 0, width, height, background);
    if (terminal != nullptr) {
        draw(terminal);
    }
    for (uint64_t drawn = 0, after = 0; drawn < most_windows; drawn++) {
        const struct window *next = nullptr;
        for (const struct window *window = windows; window < windows + most_windows; window++) {
            if (window->number != 0 && window != terminal && window->raised > after &&
                (next == nullptr || window->raised < next->raised)) {
                next = window;
            }
        }
        if (next == nullptr) {
            break;
        }
        after = next->raised;
        clip.left = clip.top = 0;
        clip.right = width;
        clip.bottom = height - kept_clear;
        fill(next->x - 1, next->y - strip - 1, next->wide + 2, next->high + strip + 2, dimmed);
        fill(next->x, next->y - strip, next->wide, strip, next == focus ? highlight : dimmed);
        write(next->x + 6, next->y - strip + 3, text_colour,
              (struct text){next->title, next->title_length});
        write(next->x + next->wide - 20, next->y - strip + 3, text_colour, TEXT("x"));
        fill(next->x, next->y, next->wide, next->high, background);
        clip.left = next->x < 0 ? 0 : next->x;
        clip.top = next->y < 0 ? 0 : next->y;
        clip.right = next->x + next->wide < width ? next->x + next->wide : width;
        clip.bottom =
            next->y + next->high < height - kept_clear ? next->y + next->high : height - kept_clear;
        draw(next);
    }
    if (alert_count > 0 && font.length >= 2) {
        // The newest alert, on the line above the input line, in front of everything.
        uint8_t bytes[200];
        struct builder line = {.bytes = bytes, .capacity = sizeof bytes};
        int64_t top = terminal != nullptr ? height - kept_clear : height - font.bytes[1] * scale;
        build_record(&line,
                     (struct text){alerts[alert_count - 1].text, alerts[alert_count - 1].length});
        if (alerts[alert_count - 1].times > 1) {
            build_text(&line, TEXT(" (x"));
            build_number(&line, 0, alerts[alert_count - 1].times);
            build_text(&line, TEXT(")"));
        }
        if (alert_count > 1) {
            build_text(&line, TEXT(" (+"));
            build_number(&line, 0, alert_count - 1);
            build_text(&line, TEXT(" more)"));
        }
        clip.left = clip.top = 0;
        clip.right = width;
        clip.bottom = height;
        fill(0, top, width, font.bytes[1] * scale, background);
        write(8, top, alert, (struct text){line.bytes + 4, line.length - 4});
    }
    for (int64_t row = 0; row < height; row++) {
        memcpy(screen + row * row_pixels, picture + row * width, (uint64_t)width * sizeof *picture);
    }
}

static struct window *window_of(const struct request *request, bool owned) {
    uint64_t wanted = text_number(record_part(request->record, 1, 0, 0));
    for (struct window *window = windows; window < windows + most_windows; window++) {
        if (window->number == wanted && wanted != 0 &&
            (!owned ||
             text_same((struct text){window->owner, window->owner_length}, request->module))) {
            return window;
        }
    }
    return nullptr;
}

// DRIVE: takes charge of the display. The record sent along is the device's; its field
// 5 holds width, height, row bytes and pixel bytes.
void do_drive(const struct request *request, struct builder *reply) {
    uint8_t bytes[96];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text records = request->records;
    struct text device = {};
    struct text why = {};
    set_next(&records, &device);
    width = (int64_t)text_number(record_part(device, 5, 1, 0));
    height = (int64_t)text_number(record_part(device, 5, 2, 0));
    row_pixels = (int64_t)text_number(record_part(device, 5, 3, 0)) / 4;
    if (width == 0 || height == 0 || text_number(record_part(device, 5, 4, 0)) != 4) {
        reply_error(reply, TEXT("The display must have pixels of four bytes."));
        return;
    }
    build_record(&ask, TEXT("MEMORY"));
    build_number(&ask, field_mark, (uint64_t)(width * height) * sizeof *picture);
    struct text answer = module_call(TEXT("CORE"), built(&ask));
    if (reply_failed(&answer, &why)) {
        reply_error(reply, why);
        return;
    }
    uint64_t at = text_number(record_part(set_find(answer, TEXT("AT")), 1, 0, 0));
    picture = (uint32_t *)at;
    take_colours();
    show();
}

// The font is read when it is first needed, by when the storage engine is running.
static void load_font(void) {
    uint8_t bytes[64];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    struct text record = {};
    if (font.length > 0) {
        return;
    }
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("FONTS"));
    build_part(&ask, value_mark, TEXT("SYSTEM"));
    build_field(&ask, TEXT("PLAIN8"));
    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
    if (!reply_failed(&answer, &why) && set_next(&answer, &record) &&
        record_raw(record).length <= sizeof font_bytes) {
        record = record_raw(record);
        memcpy(font_bytes, record.bytes, record.length);
        font = (struct text){font_bytes, record.length};
    }
}

// OPEN: opens a window for the calling module. Field 1 is its title, fields 2 and 3
// the width and height it would like. The terminal's window is the whole screen, and
// its field 4 is how many lines of text at the bottom must always stay in view. The reply's
// record WINDOW holds the window's number, its width and height, and the width and
// height of a character.
void do_open(const struct request *request, struct builder *reply) {
    struct window *window = windows;
    while (window < windows + most_windows && window->number != 0) {
        window++;
    }
    if (window == windows + most_windows) {
        reply_error(reply, TEXT("No more windows can be open."));
        return;
    }
    load_font();
    struct text title = record_part(request->record, 1, 0, 0);
    uint64_t open_already = 0;
    for (const struct window *other = windows; other < windows + most_windows; other++) {
        open_already += other->number != 0 && other != terminal ? 1 : 0;
    }
    window->number = ++numbers;
    window->owner_length =
        request->module.length < sizeof window->owner ? request->module.length : 0;
    memcpy(window->owner, request->module.bytes, window->owner_length);
    window->title_length =
        title.length < sizeof window->title ? title.length : sizeof window->title;
    memcpy(window->title, title.bytes, window->title_length);
    window->frame_length = 0;
    window->raised = ++raises;
    window->x = window->y = 0;
    if (text_same(request->module, TEXT("TERMINAL")) && terminal == nullptr) {
        terminal = window;
        window->wide = width;
        window->high = height;
        kept_clear = font.length < 2 ? 0 : number(request->record, 4) * font.bytes[1] * scale + 8;
    } else {
        // Each new window appears a little down and right of the one before.
        window->wide = number(request->record, 2) > 0 ? number(request->record, 2) : width / 2;
        window->high = number(request->record, 3) > 0 ? number(request->record, 3) : height / 2;
        window->x = 48 + 32 * (int64_t)(open_already % 8);
        window->y = 48 + strip + 32 * (int64_t)(open_already % 8);
    }
    focus = window; // a new program gets the keyboard at once
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("WINDOW"));
    build_number(reply, field_mark, window->number);
    build_number(reply, field_mark, (uint64_t)window->wide);
    build_number(reply, field_mark, (uint64_t)window->high);
    build_number(reply, field_mark, font.length < 2 ? 0 : font.bytes[0] * (uint64_t)scale);
    build_number(reply, field_mark, font.length < 2 ? 0 : font.bytes[1] * (uint64_t)scale);
    show();
}

// FRAME: everything a window shows, in one message. Field 1 is the window's number
// and the records sent along are drawing instructions.
void do_frame(const struct request *request, struct builder *reply) {
    struct window *window = window_of(request, true);
    if (window == nullptr || request->records.length > frame_room) {
        reply_error(reply, window == nullptr ? TEXT("That is not a window of yours.")
                                             : TEXT("That is more than a window can show."));
        return;
    }
    memcpy(window->frame, request->records.bytes, request->records.length);
    window->frame_length = request->records.length;
    show();
}

// CLOSE: closes the window whose number is field 1. The keyboard goes back to the terminal.
void do_close(const struct request *request, struct builder *reply) {
    struct window *window = window_of(request, false);
    if (window == nullptr || window == terminal) {
        reply_error(reply, TEXT("There is no such window to close."));
        return;
    }
    window->number = 0;
    focus = focus == window ? terminal : focus;
    show();
}

// KEY: what a keyboard driver posts for each key (field 1 DOWN or UP, field 2 the
// key's name, field 3 the character it makes). It goes on to the module whose window
// has the keyboard, with the window's number added as field 4. The reserved key never
// goes on: it gives the keyboard back to the terminal.
void do_key(const struct request *request, struct builder *reply) {
    uint8_t bytes[128];
    struct builder key = {.bytes = bytes, .capacity = sizeof bytes};
    (void)reply;
    if (text_same(record_part(request->record, 2, 0, 0), parameter_reservedkey)) {
        focus = terminal;
        show();
    } else if (focus != nullptr) {
        build_record(&key, TEXT("KEY"));
        build_field(&key, record_part(request->record, 1, 0, 0));
        build_field(&key, record_part(request->record, 2, 0, 0));
        build_field(&key, record_part(request->record, 3, 0, 0));
        build_number(&key, field_mark, focus->number);
        module_post((struct text){focus->owner, focus->owner_length}, built(&key));
    }
}

// SETTINGS: a parameter has changed, so the screen is put together again.
void do_settings(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    take_colours();
    show();
}

// ALERT: from the events module. Field 1 is an event's number. With text in field 2,
// the event is critical and its text is shown until it is acknowledged; with none, it
// has been acknowledged.
void do_alert(const struct request *request, struct builder *reply) {
    uint64_t event = text_number(record_part(request->record, 1, 0, 0));
    struct text text = record_part(request->record, 2, 0, 0);
    if (!text_same(request->module, TEXT("EVENTS"))) {
        reply_error(reply, TEXT("Only the events module raises alerts."));
        return;
    }
    load_font();
    text.length = text.length < sizeof alerts[0].text ? text.length : sizeof alerts[0].text;
    for (uint64_t index = 0; text.length == 0 && index < alert_count; index++) {
        if (alerts[index].event == event) {
            for (uint64_t later = index + 1; later < alert_count; later++) {
                alerts[later - 1] = alerts[later];
            }
            alert_count--;
            index--;
        }
    }
    if (text.length > 0 && alert_count > 0 &&
        text_same(text,
                  (struct text){alerts[alert_count - 1].text, alerts[alert_count - 1].length})) {
        alerts[alert_count - 1].times++;
        alerts[alert_count - 1].event = event;
    } else if (text.length > 0) {
        if (alert_count == most_alerts) {
            for (uint64_t later = 1; later < most_alerts; later++) {
                alerts[later - 1] = alerts[later];
            }
            alert_count--;
        }
        alerts[alert_count].event = event;
        alerts[alert_count].times = 1;
        alerts[alert_count].length = text.length;
        memcpy(alerts[alert_count++].text, text.bytes, text.length);
    }
    show();
}

// GIVE and TAKE: the display's state, handed from one version of the module to the
// next when it is replaced (spec section 4, "Replacing a module while running"). Only
// the manager may ask. The state is these records:
//     SCREEN  the height kept clear, the last window number, the last raise, and the
//             numbers of the window with the keyboard and of the terminal's window
//     WINDOW  its number, owner, title, place (x, y, width, height) and when raised;
//             then, if there was room, FRAME, a raw record: the window's last frame
//     ALERT   an alert not yet acknowledged: its event, how often, and its text
void do_give(const struct request *request, struct builder *reply) {
    static uint8_t bytes[1 << 20];
    const uint64_t screen_numbers[] = {(uint64_t)kept_clear, numbers, raises,
                                       focus == nullptr ? 0 : focus->number,
                                       terminal == nullptr ? 0 : terminal->number};
    if (!text_same(request->module, TEXT("MANAGER"))) {
        reply_error(reply, TEXT("Only the manager may ask that."));
        return;
    }
    *reply = (struct builder){.bytes = bytes, .capacity = sizeof bytes};
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("SCREEN"));
    for (uint64_t index = 0; index < sizeof screen_numbers / sizeof *screen_numbers; index++) {
        build_number(reply, field_mark, screen_numbers[index]);
    }
    for (const struct window *window = windows; window < windows + most_windows; window++) {
        const int64_t place[] = {window->x, window->y, window->wide, window->high};
        if (window->number == 0) {
            continue;
        }
        build_record(reply, TEXT("WINDOW"));
        build_number(reply, field_mark, window->number);
        build_field(reply, (struct text){window->owner, window->owner_length});
        build_field(reply, (struct text){window->title, window->title_length});
        for (uint64_t index = 0; index < sizeof place / sizeof *place; index++) {
            build_field(reply, place[index] < 0 ? TEXT("-") : (struct text){});
            build_number(reply, 0, (uint64_t)(place[index] < 0 ? -place[index] : place[index]));
        }
        build_number(reply, field_mark, window->raised);
        if (reply->length + window->frame_length + 64 < reply->capacity) {
            build_record(reply, TEXT("FRAME"));
            build_field(reply, (struct text){window->frame, window->frame_length});
        }
    }
    for (uint64_t index = 0; index < alert_count; index++) {
        build_record(reply, TEXT("ALERT"));
        build_number(reply, field_mark, alerts[index].event);
        build_number(reply, field_mark, alerts[index].times);
        build_field(reply, (struct text){alerts[index].text, alerts[index].length});
    }
}

void do_take(const struct request *request, struct builder *reply) {
    struct window *window = nullptr; // the window the records now being read describe
    struct text record = {};
    uint64_t with_keyboard = 0;
    uint64_t whole_screen = 0;
    if (!text_same(request->module, TEXT("MANAGER"))) {
        reply_error(reply, TEXT("Only the manager may ask that."));
        return;
    }
    for (struct text rest = request->records; set_next(&rest, &record);) {
        struct text kind = record_part(record, 0, 0, 0);
        if (text_same(kind, TEXT("SCREEN"))) {
            kept_clear = number(record, 1);
            numbers = (uint64_t)number(record, 2);
            raises = (uint64_t)number(record, 3);
            with_keyboard = (uint64_t)number(record, 4);
            whole_screen = (uint64_t)number(record, 5);
        } else if (text_same(kind, TEXT("WINDOW")) &&
                   (window == nullptr || window + 1 < windows + most_windows)) {
            struct text owner = record_part(record, 2, 0, 0);
            struct text title = record_part(record, 3, 0, 0);
            window = window == nullptr ? windows : window + 1;
            window->number = (uint64_t)number(record, 1);
            window->owner_length = owner.length <= sizeof window->owner ? owner.length : 0;
            memcpy(window->owner, owner.bytes, window->owner_length);
            window->title_length = title.length <= sizeof window->title ? title.length : 0;
            memcpy(window->title, title.bytes, window->title_length);
            window->x = number(record, 4);
            window->y = number(record, 5);
            window->wide = number(record, 6);
            window->high = number(record, 7);
            window->raised = (uint64_t)number(record, 8);
            window->frame_length = 0;
            focus = window->number == with_keyboard ? window : focus;
            terminal = window->number == whole_screen ? window : terminal;
        } else if (text_same(kind, TEXT("FRAME")) && window != nullptr &&
                   record_raw(record).length <= frame_room) {
            window->frame_length = record_raw(record).length;
            memcpy(window->frame, record_raw(record).bytes, window->frame_length);
        } else if (text_same(kind, TEXT("ALERT")) && alert_count < most_alerts) {
            struct text text = record_part(record, 3, 0, 0);
            alerts[alert_count].event = (uint64_t)number(record, 1);
            alerts[alert_count].times = (uint64_t)number(record, 2);
            alerts[alert_count].length = text.length <= sizeof alerts[0].text ? text.length : 0;
            memcpy(alerts[alert_count].text, text.bytes, alerts[alert_count].length);
            alert_count++;
        }
    }
    load_font();
    show();
}
