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
// six hexadecimal digits: red, green, blue. They are read into these when they change,
// and so are the screen pixels to one pixel of the font, and the height of a window's
// strip, which is 0 for windows without one.
static uint32_t background, text_colour, highlight, alert, dimmed;
static int64_t scale = 2;
static int64_t strip = 22;
constexpr int64_t edge = 4; // how near a window's edge the pointer takes hold of it

static uint32_t shade(struct text digits) {
    uint32_t colour = 0;
    for (uint64_t at = 0; at < digits.length; at++) {
        uint8_t digit = digits.bytes[at];
        colour = colour << 4 | (digit <= '9' ? digit - '0' : (digit | 0x20) - 'a' + 10) % 16;
    }
    return colour;
}

static void take_colours(void) {
    scale = (int64_t)parameter_scale;
    strip = (int64_t)parameter_strip;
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
    uint8_t account[32]; // the account its owner opened it for
    uint64_t account_length;
    uint8_t title[64];
    uint64_t title_length;
    int64_t x, y, wide, high; // where its contents are on the screen
    uint64_t raised;          // the window raised last is in front
    uint64_t frame_length;
    uint8_t frame[frame_room]; // its last frame: a set of drawing instructions
};
static struct window windows[most_windows];
constexpr int64_t close_mark = 20; // how far in from a strip's right end its close mark is
static struct window *terminal;    // the window that is the whole screen
static struct window *focus;       // the window that has the keyboard
static int64_t kept_clear;         // the height at the bottom that windows never cover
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
    uint8_t account[32]; // whose event it is
    uint64_t account_length;
} alerts[most_alerts];
static uint64_t alert_count;
// The account the user is working in: the one the terminal last drew for.
static uint8_t working[32];
static uint64_t working_length;

// The pointer (spec section 7, "Keyboard and mouse input"): where it is, whether its
// button is held, and the window it has taken hold of, by the strip to move it or by
// the edges named to resize it.
static int64_t pointer_x, pointer_y;
static bool pointer_seen; // there is a pointer to show
static bool pointer_held;
static struct window *taken;
static unsigned taken_edges;     // 1 left, 2 right, 4 top, 8 bottom; none to move
static int64_t taken_x, taken_y; // from the window's corner to where it was taken hold of

// Pictures (spec section 7, "How programs draw"). A program sends a picture once, by
// the operation IMAGE, and gives it a name; after that its frames draw it by name.
// A picture belongs to one window and goes when the window does.
constexpr uint64_t most_pictures = 32;
static struct {
    uint64_t window; // 0 when this place is free
    uint8_t name[16];
    uint64_t name_length;
    int64_t wide, high;
    const uint32_t *pixels;
    uint64_t room; // how many pixels the memory at pixels can hold
} pictures[most_pictures];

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
//     IMAGE  x, y, the name of a picture sent before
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
        } else if (text_same(kind, TEXT("IMAGE"))) {
            for (uint64_t index = 0; index < most_pictures; index++) {
                if (pictures[index].window != window->number ||
                    !text_same(record_part(record, 3, 0, 0),
                               (struct text){pictures[index].name, pictures[index].name_length})) {
                    continue;
                }
                for (int64_t row = 0; row < pictures[index].high; row++) {
                    for (int64_t column = 0; column < pictures[index].wide; column++) {
                        fill(x + column, y + row, 1, 1,
                             pictures[index].pixels[row * pictures[index].wide + column]);
                    }
                }
            }
        }
    }
}

// Draws the pointer's mark straight onto the screen, over the picture; or puts back
// the picture where the mark is.
constexpr int64_t mark_size = 12;

static void pointer_show(bool gone) {
    for (int64_t row = 0; pointer_seen && row < mark_size; row++) {
        for (int64_t column = 0; column <= row; column++) {
            int64_t x = pointer_x + column;
            int64_t y = pointer_y + row;
            bool rim = column == 0 || column == row || row == mark_size - 1;
            if (x < width && y < height) {
                screen[y * row_pixels + x] = gone  ? picture[y * width + x]
                                             : rim ? background
                                                   : text_colour;
            }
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
        write(next->x + next->wide - close_mark, next->y - strip + 3, text_colour, TEXT("x"));
        fill(next->x, next->y, next->wide, next->high, background);
        clip.left = next->x < 0 ? 0 : next->x;
        clip.top = next->y < 0 ? 0 : next->y;
        clip.right = next->x + next->wide < width ? next->x + next->wide : width;
        clip.bottom =
            next->y + next->high < height - kept_clear ? next->y + next->high : height - kept_clear;
        draw(next);
    }
    // Whose alerts are shown: the system account's and those of the account the user
    // is working in; or, if the parameter ALERTS says ALL, everyone's.
    uint64_t shown = 0;
    uint64_t newest = 0;
    for (uint64_t index = 0; index < alert_count; index++) {
        struct text whose = {alerts[index].account, alerts[index].account_length};
        if (text_same(parameter_alerts, TEXT("ALL")) || text_same(whose, TEXT("SYSTEM")) ||
            text_same(whose, (struct text){working, working_length})) {
            shown++;
            newest = index;
        }
    }
    if (shown > 0 && font.length >= 2) {
        // The newest alert, on the line above the input line, in front of everything.
        uint8_t bytes[200];
        struct builder line = {.bytes = bytes, .capacity = sizeof bytes};
        int64_t top = terminal != nullptr ? height - kept_clear : height - font.bytes[1] * scale;
        build_record(&line, (struct text){alerts[newest].text, alerts[newest].length});
        if (alerts[newest].times > 1) {
            build_text(&line, TEXT(" (x"));
            build_number(&line, 0, alerts[newest].times);
            build_text(&line, TEXT(")"));
        }
        if (shown > 1) {
            build_text(&line, TEXT(" (+"));
            build_number(&line, 0, shown - 1);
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
    pointer_show(false);
}

// Tells a window's owner what has happened to the window: the request named, with
// the window's number, its width and height, and the width and height of a character.
static void tell(const struct window *window, struct text what) {
    uint8_t bytes[128];
    struct builder told = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&told, what);
    build_number(&told, field_mark, window->number);
    build_number(&told, field_mark, (uint64_t)window->wide);
    build_number(&told, field_mark, (uint64_t)window->high);
    build_number(&told, field_mark, font.length < 2 ? 0 : font.bytes[0] * (uint64_t)scale);
    build_number(&told, field_mark, font.length < 2 ? 0 : font.bytes[1] * (uint64_t)scale);
    module_post((struct text){window->owner, window->owner_length}, built(&told));
}

// Closes a window, and tells its owner: the request CLOSED.
static void shut(struct window *window) {
    tell(window, TEXT("CLOSED"));
    for (uint64_t index = 0; index < most_pictures; index++) {
        pictures[index].window =
            pictures[index].window == window->number ? 0 : pictures[index].window;
    }
    window->number = 0;
    focus = focus == window ? terminal : focus;
    taken = taken == window ? nullptr : taken;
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
    build_field(&ask, parameter_font);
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
    window->account_length =
        request->account.length < sizeof window->account ? request->account.length : 0;
    memcpy(window->account, request->account.bytes, window->account_length);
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
        // Where a window first appears is the parameter PLACEMENT: CENTRE, or else
        // each a little down and right of the one before.
        window->wide = number(request->record, 2) > 0 ? number(request->record, 2) : width / 2;
        window->high = number(request->record, 3) > 0 ? number(request->record, 3) : height / 2;
        window->x = 48 + 32 * (int64_t)(open_already % 8);
        window->y = 48 + strip + 32 * (int64_t)(open_already % 8);
        if (text_same(parameter_placement, TEXT("CENTRE"))) {
            window->x = (width - window->wide) / 2;
            window->y = (height - kept_clear - window->high + strip) / 2;
        }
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
    if (window == terminal && request->account.length <= sizeof working) {
        memcpy(working, request->account.bytes, request->account.length);
        working_length = request->account.length;
    }
    show();
}

// CLOSE: closes the window whose number is field 1. The keyboard goes back to the terminal.
void do_close(const struct request *request, struct builder *reply) {
    struct window *window = window_of(request, false);
    if (window == nullptr || window == terminal) {
        reply_error(reply, TEXT("There is no such window to close."));
        return;
    }
    shut(window);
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

// SETTINGS: a parameter has changed, so the screen is put together again. The font may
// be another, or its characters another size: every window's owner is told the size of
// a character now, as if its window had been resized.
void do_settings(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    take_colours();
    font.length = 0;
    load_font();
    for (const struct window *window = windows; window < windows + most_windows; window++) {
        if (window->number != 0) {
            tell(window, TEXT("RESIZED"));
        }
    }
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
    struct text whose = record_part(request->record, 3, 0, 0);
    text.length = text.length < sizeof alerts[0].text ? text.length : sizeof alerts[0].text;
    whose.length = whose.length <= sizeof alerts[0].account ? whose.length : 0;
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
        alerts[alert_count].account_length = whose.length;
        memcpy(alerts[alert_count].account, whose.bytes, whose.length);
        memcpy(alerts[alert_count++].text, text.bytes, text.length);
    }
    show();
}

// GIVE and TAKE: the display's state, handed from one version of the module to the
// next when it is replaced (spec section 4, "Replacing a module while running"). Only
// the manager may ask. The state is these records:
//     SCREEN  the height kept clear, the last window number, the last raise, and the
//             numbers of the window with the keyboard and of the terminal's window
//     WINDOW  its number, owner, title, place (x, y, width, height), when raised and
//             account; then, if there was room, FRAME, a raw record: its last frame
//     ALERT   an alert not yet acknowledged: its event, how often, its text and account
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
        build_field(reply, (struct text){window->account, window->account_length});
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
        build_field(reply, (struct text){alerts[index].account, alerts[index].account_length});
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
            window->account_length = record_part(record, 9, 0, 0).length <= sizeof window->account
                                         ? record_part(record, 9, 0, 0).length
                                         : 0;
            memcpy(window->account, record_part(record, 9, 0, 0).bytes, window->account_length);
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
            struct text whose = record_part(record, 4, 0, 0);
            alerts[alert_count].length = text.length <= sizeof alerts[0].text ? text.length : 0;
            memcpy(alerts[alert_count].text, text.bytes, alerts[alert_count].length);
            alerts[alert_count].account_length =
                whose.length <= sizeof alerts[0].account ? whose.length : 0;
            memcpy(alerts[alert_count].account, whose.bytes, alerts[alert_count].account_length);
            alert_count++;
        }
    }
    load_font();
    // The pictures did not come across: every owner is told, as if its window had
    // been resized, and sends its pictures again.
    for (const struct window *told = windows; told < windows + most_windows; told++) {
        if (told->number != 0) {
            tell(told, TEXT("RESIZED"));
        }
    }
    show();
}

// Keeps a window where the pointer can still reach its strip, and no smaller than
// can be taken hold of.
static void confine(struct window *window) {
    constexpr int64_t least = 64;
    window->wide = window->wide < least ? least : window->wide;
    window->high = window->high < least ? least : window->high;
    window->x = window->x > width - least ? width - least : window->x;
    window->x = window->x < least - window->wide ? least - window->wide : window->x;
    window->y = window->y > height - kept_clear - least ? height - kept_clear - least : window->y;
    window->y = window->y < strip ? strip : window->y;
}

// Posts a window's owner what the pointer does over the window's contents: POINTER,
// then the window's number, DOWN, UP or MOVE, and where, from the window's corner.
static void pass_pointer(const struct window *window, struct text what) {
    uint8_t bytes[96];
    struct builder told = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&told, TEXT("POINTER"));
    build_number(&told, field_mark, window->number);
    build_field(&told, what);
    build_number(&told, field_mark, (uint64_t)(pointer_x - window->x));
    build_number(&told, field_mark, (uint64_t)(pointer_y - window->y));
    module_post((struct text){window->owner, window->owner_length}, built(&told));
}

// POINTER: what a pointer's driver posts each time the pointer moves or its button
// changes. Fields 1 and 2 are how far it moved, right and down, and field 3 is 1 while
// its first button is held. Pressing on a window brings it to the front and gives it
// the keyboard; pressing on the terminal gives the keyboard back to it. The strip
// moves the window, its close mark closes it, an edge resizes it; anything else over
// a window's contents is passed to the window's owner (spec section 7).
void do_pointer(const struct request *request, struct builder *reply) {
    bool held = number(request->record, 3) % 2 != 0;
    bool changed = false;
    struct window *over = nullptr;
    (void)reply;
    if (!text_same(request->module, TEXT("HID")) || picture == nullptr) {
        return;
    }
    pointer_show(true);
    pointer_seen = true;
    pointer_x += number(request->record, 1);
    pointer_y += number(request->record, 2);
    pointer_x = pointer_x < 0 ? 0 : pointer_x >= width ? width - 1 : pointer_x;
    pointer_y = pointer_y < 0 ? 0 : pointer_y >= height ? height - 1 : pointer_y;
    // The window under the pointer: the one in front, with its strip and edges.
    for (struct window *window = windows; window < windows + most_windows; window++) {
        if (window->number != 0 && window != terminal && pointer_y < height - kept_clear &&
            pointer_x >= window->x - edge && pointer_x < window->x + window->wide + edge &&
            pointer_y >= window->y - strip - edge && pointer_y < window->y + window->high + edge &&
            (over == nullptr || window->raised > over->raised)) {
            over = window;
        }
    }
    bool inside = over != nullptr && pointer_x >= over->x && pointer_x < over->x + over->wide &&
                  pointer_y >= over->y && pointer_y < over->y + over->high;
    if (held && !pointer_held) {
        changed = true;
        focus = over == nullptr ? terminal : over;
        if (over == nullptr) {
            // Nothing to take hold of.
        } else if (pointer_y < over->y && pointer_y >= over->y - strip &&
                   pointer_x >= over->x + over->wide - close_mark - edge &&
                   pointer_x < over->x + over->wide) {
            shut(over);
        } else {
            over->raised = ++raises;
            taken = inside ? nullptr : over;
            taken_x = pointer_x - over->x;
            taken_y = pointer_y - over->y;
            bool on_strip = pointer_y < over->y && pointer_y >= over->y - strip &&
                            pointer_x >= over->x && pointer_x < over->x + over->wide;
            taken_edges = on_strip ? 0
                                   : (pointer_x < over->x ? 1u : 0) |
                                         (pointer_x >= over->x + over->wide ? 2u : 0) |
                                         (pointer_y < over->y - strip ? 4u : 0) |
                                         (pointer_y >= over->y + over->high ? 8u : 0);
            taken = on_strip || taken_edges != 0 ? over : nullptr;
            if (inside) {
                pass_pointer(over, TEXT("DOWN"));
            }
        }
    } else if (held && taken != nullptr) {
        int64_t right = taken->x + taken->wide;
        int64_t bottom = taken->y + taken->high;
        changed = true;
        if (taken_edges == 0) {
            taken->x = pointer_x - taken_x;
            taken->y = pointer_y - taken_y;
        }
        if ((taken_edges & 1) != 0) {
            taken->x = pointer_x < right - 64 ? pointer_x : right - 64;
            taken->wide = right - taken->x;
        }
        if ((taken_edges & 2) != 0) {
            taken->wide = pointer_x - taken->x;
        }
        if ((taken_edges & 4) != 0) {
            taken->y = pointer_y + strip < bottom - 64 ? pointer_y + strip : bottom - 64;
            taken->high = bottom - taken->y;
        }
        if ((taken_edges & 8) != 0) {
            taken->high = pointer_y - taken->y;
        }
        confine(taken);
    } else if (!held && pointer_held) {
        if (taken != nullptr && taken_edges != 0) {
            tell(taken, TEXT("RESIZED"));
        } else if (taken == nullptr && inside) {
            pass_pointer(over, TEXT("UP"));
        }
        taken = nullptr;
    } else if (inside) {
        pass_pointer(over, TEXT("MOVE"));
    }
    pointer_held = held;
    if (changed) {
        show();
    } else {
        pointer_show(false);
    }
}

// The display serves the system file WINDOWS (spec section 7, "What the screen
// shows"): a record for each window, which is its number, then its title, the module
// and the account that own it, where it is (x, y), its width and height, its place in
// the stack (the highest is in front), and YES if it has the keyboard. An account
// sees and changes its own windows, the system account all of them. Writing a record
// moves, resizes or raises its window, or gives it the keyboard; deleting it closes
// the window. The terminal's window stays as it is.
static bool reaches(const struct request *request, const struct window *window) {
    return window->number != 0 &&
           (text_same(request->account, TEXT("SYSTEM")) ||
            text_same(request->account, (struct text){window->account, window->account_length}));
}

static void serve(const struct request *request, struct builder *reply) {
    static uint8_t reply_bytes[1 << 14];
    struct text wanted = record_part(request->record, 2, 0, 0);
    struct text operation = record_part(request->record, 0, 0, 0);
    bool closing = text_same(operation, TEXT("DELETE"));
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    if (!text_same(record_part(request->record, 1, 1, 0), TEXT("WINDOWS"))) {
        reply_error(reply, TEXT("The display has no such file."));
        return;
    }
    for (struct window *window = windows; window < windows + most_windows; window++) {
        const int64_t place[] = {window->x, window->y, window->wide, window->high};
        bool asked = text_same(operation, TEXT("SCAN"));
        for (uint64_t index = 1; record_part(wanted, 0, index, 0).length > 0; index++) {
            asked = asked || text_number(record_part(wanted, 0, index, 0)) == window->number;
        }
        if (!asked || !reaches(request, window)) {
            continue;
        }
        if (closing) {
            if (window != terminal) {
                shut(window);
            }
            continue;
        }
        build_record(reply, (struct text){});
        build_number(reply, 0, window->number);
        build_field(reply, (struct text){window->title, window->title_length});
        build_field(reply, (struct text){window->owner, window->owner_length});
        build_field(reply, (struct text){window->account, window->account_length});
        for (uint64_t index = 0; index < sizeof place / sizeof *place; index++) {
            build_field(reply, place[index] < 0 ? TEXT("-") : (struct text){});
            build_number(reply, 0, (uint64_t)(place[index] < 0 ? -place[index] : place[index]));
        }
        build_number(reply, field_mark, window->raised);
        build_field(reply, window == focus ? TEXT("YES") : (struct text){});
    }
    if (closing) {
        show();
    }
}

void do_read(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_scan(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_delete(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_write(const struct request *request, struct builder *reply) {
    struct text record = {};
    for (struct text rest = request->records; set_next(&rest, &record);) {
        struct window *window = windows;
        while (window < windows + most_windows &&
               (window->number != text_number(record_part(record, 0, 0, 0)) ||
                !reaches(request, window))) {
            window++;
        }
        if (window == windows + most_windows || window == terminal) {
            reply_error(reply, TEXT("There is no such window of yours to change."));
            return;
        }
        int64_t *const place[] = {&window->x, &window->y, &window->wide, &window->high};
        int64_t wide = window->wide;
        int64_t high = window->high;
        for (uint64_t index = 0; index < sizeof place / sizeof *place; index++) {
            if (record_part(record, 4 + index, 0, 0).length > 0) {
                *place[index] = number(record, 4 + index);
            }
        }
        confine(window);
        if (number(record, 8) != (int64_t)window->raised && number(record, 8) > 0) {
            window->raised = (uint64_t)number(record, 8);
            raises = window->raised > raises ? window->raised : raises;
        }
        focus = text_same(record_part(record, 9, 0, 0), TEXT("YES")) ? window : focus;
        if (wide != window->wide || high != window->high) {
            tell(window, TEXT("RESIZED"));
        }
    }
    show();
}

// IMAGE: sends a picture for a window's frames to draw by name. Field 1 is the
// window's number, field 2 the picture's name, fields 3 and 4 its width and height.
// The raw record sent along is its pixels, row by row, four bytes each: blue, green,
// red and one unused. Sending a name again replaces the picture. A program sends its
// pictures again when it is told its window is RESIZED.
void do_image(const struct request *request, struct builder *reply) {
    uint8_t bytes[48];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    const struct window *window = window_of(request, true);
    struct text name = record_part(request->record, 2, 0, 0);
    struct text records = request->records;
    struct text pixels = {};
    struct text why = {};
    int64_t wide = number(request->record, 3);
    int64_t high = number(request->record, 4);
    uint64_t count = (uint64_t)(wide * high);
    set_next(&records, &pixels);
    pixels = record_raw(pixels);
    if (window == nullptr || wide <= 0 || high <= 0 || name.length > sizeof pictures[0].name ||
        pixels.length != count * sizeof(uint32_t)) {
        reply_error(
            reply,
            TEXT(
                "A picture needs a window of yours, a short name, and four bytes for each pixel."));
        return;
    }
    // The place it had before, or a free one: best one whose memory is big enough.
    uint64_t place = most_pictures;
    for (uint64_t index = 0; index < most_pictures; index++) {
        bool same =
            pictures[index].window == window->number &&
            text_same(name, (struct text){pictures[index].name, pictures[index].name_length});
        bool better = place == most_pictures || pictures[index].room >= count;
        if (same) {
            place = index;
            break;
        }
        if (pictures[index].window == 0 && better) {
            place = index;
        }
    }
    if (place == most_pictures) {
        reply_error(reply, TEXT("No more pictures can be kept."));
        return;
    }
    if (pictures[place].room < count) {
        build_record(&ask, TEXT("MEMORY"));
        build_number(&ask, field_mark, pixels.length);
        struct text answer = module_call(TEXT("CORE"), built(&ask));
        if (reply_failed(&answer, &why)) {
            reply_error(reply, why);
            return;
        }
        uint64_t at = text_number(record_part(set_find(answer, TEXT("AT")), 1, 0, 0));
        pictures[place].pixels = (const uint32_t *)at;
        pictures[place].room = count;
    }
    memcpy((void *)(uintptr_t)pictures[place].pixels, pixels.bytes, pixels.length);
    pictures[place].window = window->number;
    pictures[place].name_length = name.length;
    memcpy(pictures[place].name, name.bytes, name.length);
    pictures[place].wide = wide;
    pictures[place].high = high;
}

// GONE: the manager's word that a module, or a copy of one, is no more. Field 1 is
// its name. The windows that were its are closed.
void do_gone(const struct request *request, struct builder *reply) {
    bool closed = false;
    (void)reply;
    for (struct window *window = windows; window < windows + most_windows; window++) {
        if (window->number != 0 && text_same(request->module, TEXT("MANAGER")) &&
            text_same(record_part(request->record, 1, 0, 0),
                      (struct text){window->owner, window->owner_length})) {
            terminal = terminal == window ? nullptr : terminal;
            shut(window);
            closed = true;
        }
    }
    if (closed) {
        show();
    }
}
