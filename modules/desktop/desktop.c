// The desktop (spec section 14): what is always on the screen when the system starts
// to a desktop. Its window is the whole screen, behind every other, if the display's
// parameter GROUND names this module; if not, it does nothing. A bar runs along the
// top, with a corner that shows the overview (every window at once, to pick one from),
// the date and time, and the account, which is pressed to enter another; a dock runs down the left,
// with a mark for each program of the file DOCK, with its picture. Pressing a mark starts the
// program, by the sentence its record holds, or brings its window to the front; pressing the mark
// of the window that has the keyboard puts that window out of sight. The rest of the screen is the
// work area, which the display keeps other windows within.
#include "declared.h"

// How the desktop looks is its parameters (the declaration says what each starts as):
// the bar's height (BAR) and the dock's width (DOCK), a mark's side (MARK) and the room
// between marks (GAP); the colours of the ground at its top and its bottom (TOP,
// BOTTOM), of the bar and the dock (BARCOLOUR, DOCKCOLOUR), of what is written on them
// (INK) and of the line an account is typed in (ENTRYCOLOUR); how often it looks at
// what windows there are (PERIOD), and how long the bar says why an account was not
// entered (NOTICE). The size of its words is the display module's parameter
// INTERFACESIZE, which the display gives with the window.
constexpr uint64_t most_marks = 16;
constexpr uint64_t icon_side = 12; // a mark's picture is so many dots each way
static uint64_t text_size = 15;    // the size of the interface's words

// The bar's corner that shows the overview, and how much of the bar's end the line an
// account is typed in takes: both as wide as so many words need.
static uint64_t corner_wide(void) { return 7 * text_size; }

static uint64_t entry_wide(void) { return 21 * text_size; }

static uint64_t window, wide, high;
static uint8_t request_bytes[1 << 16];
static uint8_t dock_bytes[1 << 12]; // the records of DOCK
static struct text dock;
static uint8_t windows_bytes[1 << 13]; // the windows there are, as the display lists them
static struct text windows;
static uint64_t minute_shown;

// Entering an account (spec section 2, "Entering an account"): a press on the account
// at the end of the bar turns it into a line to type in. The account wanted is typed
// there, and then its password if it has one, which the accounts module checks; that
// module has the desktop moved to the account, and what the dock starts from then on
// is started for it. While the line is there the keyboard is the ground's.
constexpr uint64_t no_entry = 0; // the bar shows the account
constexpr uint64_t naming = 1;   // the account wanted is being typed,
constexpr uint64_t passing = 2;  // or its password;
constexpr uint64_t told = 3;     // or the bar says why the account was not entered
static uint64_t entry;
static uint8_t typed[32];
static uint64_t typed_length;
static uint8_t wanted[32]; // the account named, while its password is typed
static uint64_t wanted_length;
static uint8_t said[80]; // what the accounts module said
static uint64_t said_length;
static uint64_t said_ticks; // how long it has been shown
static uint64_t before;     // the window that had the keyboard
static uint8_t account_bytes[32];
static struct text account; // the account the desktop is working in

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

// Adds a box to a frame, its corners rounded by the radius given; its colour is a name
// or digits, as the display takes them.
static void build_box(struct builder *frame, uint64_t x, uint64_t y, uint64_t across, uint64_t down,
                      uint64_t radius, struct text colour) {
    build_record(frame, radius > 0 ? TEXT("ROUND") : TEXT("RECT"));
    build_number(frame, field_mark, x);
    build_number(frame, field_mark, y);
    build_number(frame, field_mark, across);
    build_number(frame, field_mark, down);
    if (radius > 0) {
        build_number(frame, field_mark, radius);
    }
    build_field(frame, colour);
}

// Adds words to a frame, in the interface's font at the size given: from the place
// given, or about it (CENTRE), or up to it (RIGHT), as where says.
static void build_words(struct builder *frame, uint64_t x, uint64_t y, struct text words,
                        uint64_t size, struct text where) {
    build_record(frame, TEXT("TEXT"));
    build_number(frame, field_mark, x);
    build_number(frame, field_mark, y);
    build_field(frame, parameter_ink);
    build_field(frame, words);
    build_field(frame, TEXT("INTERFACE"));
    build_number(frame, field_mark, size);
    build_field(frame, where);
}

// One of the three parts of a colour, which is six hexadecimal digits.
static uint64_t colour_part(struct text colour, uint64_t part) {
    uint64_t value = 0;
    for (uint64_t digit = 2 * part; digit < 2 * part + 2 && digit < colour.length; digit++) {
        uint8_t byte = colour.bytes[digit];
        value = 16 * value + (byte <= '9' ? byte - '0' : (byte | 0x20) - 'a' + 10u);
    }
    return value;
}

// Draws the ground: the background, shaded from one colour at the top to another at
// the bottom; the bar; and the dock.
static void draw(void) {
    static const uint8_t months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    constexpr uint64_t bands = 48;
    uint64_t bar_text = text_size;
    // A dot of a mark's picture: the picture takes a little over half the mark's side.
    uint64_t dot =
        6 * parameter_mark / 11 / icon_side > 0 ? 6 * parameter_mark / 11 / icon_side : 1;
    uint8_t date_bytes[32];
    struct builder date = {.bytes = date_bytes, .capacity = sizeof date_bytes};
    struct builder frame = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text record = {};
    build_record(&ask, TEXT("TIME"));
    struct text answer = module_call_own(TEXT("CORE"), built(&ask));
    uint64_t seconds = text_number(record_part(set_find(answer, TEXT("TIME")), 2, 0, 0));
    // 2024-03-05 14:07:09 is shown as Mar 5 and the hour and minute.
    struct text when = text_time(seconds);
    uint64_t month = text_number((struct text){when.bytes + 5, when.length >= 16 ? 2 : 0});
    build_record(&date, (struct text){months + 3 * ((month + 11) % 12), 3});
    build_text(&date, TEXT(" "));
    build_number(&date, 0, text_number((struct text){when.bytes + 8, when.length >= 16 ? 2 : 0}));
    build_text(&date, TEXT("   "));
    build_text(&date, (struct text){when.bytes + 11, when.length >= 16 ? 5 : 0});
    minute_shown = seconds / 60;
    build_record(&frame, TEXT("FRAME"));
    build_number(&frame, field_mark, window);
    for (uint64_t band = 0; band < bands; band++) {
        uint8_t colour[6];
        for (uint64_t part = 0; part < 3; part++) {
            uint64_t shade = (colour_part(parameter_top, part) * (bands - 1 - band) +
                              colour_part(parameter_bottom, part) * band) /
                             (bands - 1);
            colour[2 * part] = (uint8_t)"0123456789ABCDEF"[shade >> 4];
            colour[2 * part + 1] = (uint8_t)"0123456789ABCDEF"[shade & 15];
        }
        build_box(&frame, 0, high * band / bands, wide,
                  high * (band + 1) / bands - high * band / bands, 0,
                  (struct text){colour, sizeof colour});
    }
    // The bar: the corner that shows the overview, the date and time, and the account
    // the desktop is working in; or, in the account's place, the line to enter one.
    uint64_t text_down = (parameter_bar - bar_text) / 2 - 1;
    build_box(&frame, 0, 0, wide, parameter_bar, 0, parameter_barcolour);
    build_words(&frame, 14, text_down, TEXT("Activities"), bar_text, (struct text){});
    build_words(&frame, wide / 2, text_down, (struct text){date_bytes + 4, date.length - 4},
                bar_text, TEXT("CENTRE"));
    if (entry == no_entry) {
        build_words(&frame, wide - 14, text_down, account, bar_text, TEXT("RIGHT"));
    } else {
        // What is typed has a bar after it; a password is shown as stars.
        uint8_t line_bytes[160];
        struct builder line = {.bytes = line_bytes, .capacity = sizeof line_bytes};
        build_record(&line, entry == naming    ? TEXT("Account: ")
                            : entry == passing ? TEXT("Password for ")
                                               : (struct text){said, said_length});
        if (entry == passing) {
            build_text(&line, (struct text){wanted, wanted_length});
            build_text(&line, TEXT(": "));
        }
        for (uint64_t at = 0; entry != told && at < typed_length; at++) {
            if (entry == naming) {
                build_text(&line, (struct text){typed + at, 1});
            } else if ((typed[at] & 0xc0) != 0x80) {
                build_text(&line, TEXT("*"));
            }
        }
        build_text(&line, entry == told ? (struct text){} : TEXT("|"));
        build_box(&frame, wide - entry_wide() - 6, 3, entry_wide(), parameter_bar - 6, 6,
                  parameter_entrycolour);
        build_words(&frame, wide - entry_wide() + 6, text_down,
                    (struct text){line_bytes + 4, line.length - 4}, bar_text, (struct text){});
    }
    build_box(&frame, 0, parameter_bar, parameter_dock, high - parameter_bar, 0,
              parameter_dockcolour);
    for (uint64_t place = 1; place <= most_marks && (record = mark_at(place)).length > 0; place++) {
        struct text title = record_part(record, 1, 0, 0);
        struct text colour = record_part(record, 4, 0, 0);
        struct text open = window_of(record_part(record, 2, 0, 0));
        uint64_t x = (parameter_dock - parameter_mark) / 2;
        uint64_t y = parameter_bar + parameter_gap + (place - 1) * (parameter_mark + parameter_gap);
        build_box(&frame, x, y, parameter_mark, parameter_mark, parameter_mark / 4,
                  colour.length > 0 ? colour : TEXT("HIGHLIGHT"));
        // The mark's picture, if it has one: a row of dots is three hexadecimal
        // digits, and each run of dots in it a box. If not, the title's first letter.
        struct text icon = record_part(record, 5, 0, 0);
        for (uint64_t row = 0; icon.length == 3 * icon_side && row < icon_side; row++) {
            uint64_t dots = 0;
            for (uint64_t digit = 0; digit < 3; digit++) {
                uint8_t byte = icon.bytes[3 * row + digit];
                dots = dots << 4 | (byte <= '9' ? byte - '0' : (byte | 0x20) - 'a' + 10u);
            }
            for (uint64_t first = 0, after = 0; first < icon_side; first = after + 1) {
                for (after = first;
                     after < icon_side && (dots >> (icon_side - 1 - after) & 1) != 0;) {
                    after++;
                }
                if (after > first) {
                    build_box(&frame, x + (parameter_mark - dot * icon_side) / 2 + dot * first,
                              y + (parameter_mark - dot * icon_side) / 2 + dot * row,
                              dot * (after - first), dot, 0, parameter_ink);
                }
            }
        }
        if (icon.length != 3 * icon_side) {
            build_words(&frame, x + parameter_mark / 2, y + parameter_mark / 4 - 2,
                        (struct text){title.bytes, title.length > 0 ? 1 : 0}, parameter_mark / 2,
                        TEXT("CENTRE"));
        }
        if (open.length > 0) {
            // Running: a dot beside the mark, longer if its window has the keyboard.
            bool keys = text_same(record_part(open, 9, 0, 0), TEXT("YES"));
            build_box(&frame, 4, y + parameter_mark / 2 - (keys ? 9 : 3), 5, keys ? 18 : 5, 2,
                      parameter_ink);
        }
    }
    module_call_own(TEXT("DISPLAY"), built(&frame));
}

// Gives a window the keyboard, by a write to the display's file WINDOWS.
static void give_keys(uint64_t number) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&ask, TEXT("WRITE"));
    build_field(&ask, TEXT("WINDOWS"));
    build_record(&ask, (struct text){});
    build_number(&ask, 0, number);
    for (uint64_t field = 1; field <= 8; field++) {
        build_field(&ask, (struct text){});
    }
    build_field(&ask, TEXT("YES"));
    module_call_own(TEXT("DISPLAY"), built(&ask));
}

// Asks the accounts module which account the desktop is working in.
static void learn_account(void) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&ask, TEXT("WHO"));
    struct text answer = module_call_own(TEXT("ACCOUNTS"), built(&ask));
    struct text name = record_part(set_find(answer, TEXT("OK")), 1, 0, 0);
    account = (struct text){account_bytes, name.length < sizeof account_bytes ? name.length : 0};
    memcpy(account_bytes, name.bytes, account.length);
}

// The bar shows the account again, or for a while why none was entered, and the
// window that had the keyboard has it back.
static void entry_end(struct text why) {
    said_length = why.length < sizeof said ? why.length : sizeof said;
    memcpy(said, why.bytes, said_length);
    said_ticks = 0;
    entry = why.length > 0 ? told : no_entry;
    typed_length = 0;
    if (before != 0) {
        give_keys(before);
    }
    before = 0;
}

// Enter has been pressed in the bar's line: the account typed is asked for, or with
// its password, and the accounts module's answer acted on.
static void entry_send(void) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text first = {};
    if (entry == naming) {
        wanted_length = typed_length;
        memcpy(wanted, typed, typed_length);
    }
    if (wanted_length == 0) {
        entry_end((struct text){});
        return;
    }
    build_record(&ask, TEXT("ENTER"));
    build_field(&ask, (struct text){wanted, wanted_length});
    build_field(&ask, entry == passing ? (struct text){typed, typed_length} : (struct text){});
    struct text answer = module_call_own(TEXT("ACCOUNTS"), built(&ask));
    set_next(&answer, &first);
    typed_length = 0;
    if (text_same(record_part(first, 0, 0, 0), TEXT("ASK"))) {
        entry = passing;
    } else if (text_same(record_part(first, 0, 0, 0), TEXT("OK"))) {
        learn_account();
        entry_end((struct text){});
    } else {
        entry_end(record_part(first, 1, 0, 0));
    }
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
    build_number(&ask, field_mark, parameter_bar);
    build_number(&ask, field_mark, parameter_dock);
    build_field(&ask, TEXT("GROUND"));
    struct text answer = module_call_own(TEXT("DISPLAY"), built(&ask));
    if (reply_failed(&answer, &why)) {
        return; // the screen is the terminal's: there is no desktop to show
    }
    struct text made = set_find(answer, TEXT("WINDOW"));
    window = text_number(record_part(made, 1, 0, 0));
    wide = text_number(record_part(made, 2, 0, 0));
    high = text_number(record_part(made, 3, 0, 0));
    text_size = text_number(record_part(made, 6, 0, 0)) > 0
                    ? text_number(record_part(made, 6, 0, 0))
                    : text_size;
    ask.length = 0;
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("DOCK"));
    build_part(&ask, value_mark, TEXT("SYSTEM"));
    asked(TEXT("STORAGE"), &ask, dock_bytes, sizeof dock_bytes, &dock);
    learn_account();
    windows_read();
    draw();
    // Every so often, to see what windows have come and gone and what the time is.
    ask.length = 0;
    build_record(&ask, TEXT("TIMER"));
    build_number(&ask, field_mark, parameter_period);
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
    bool changed = windows_read() || seconds / 60 != minute_shown;
    // The line in the bar goes if another window has taken the keyboard, and what the
    // bar said of an account not entered goes after the time the parameter NOTICE says.
    bool keys = false;
    struct text record = {};
    for (struct text rest = windows; set_next(&rest, &record);) {
        keys = keys || (text_number(record_part(record, 0, 0, 0)) == window &&
                        text_same(record_part(record, 9, 0, 0), TEXT("YES")));
    }
    if (((entry == naming || entry == passing) && !keys) ||
        (entry == told && ++said_ticks > 100 * parameter_notice / parameter_period)) {
        entry = no_entry;
        before = 0;
        changed = true;
    }
    if (changed) {
        draw();
    }
}

// POINTER: from the display, when the pointer is pressed or let go on the ground: the
// window's number, DOWN or UP, and where. A press on the bar's corner shows the
// overview, or ends it; a press on the account at the bar's end is to enter another,
// and a press there again lets it be; a press on a mark of the dock acts on the mark.
void do_pointer(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    uint64_t x = text_number(record_part(request->record, 3, 0, 0));
    uint64_t y = text_number(record_part(request->record, 4, 0, 0));
    (void)reply;
    if (window == 0 || !text_same(record_part(request->record, 2, 0, 0), TEXT("DOWN"))) {
        return;
    }
    if (y < parameter_bar && x < corner_wide()) {
        build_record(&ask, TEXT("OVERVIEW"));
        module_call_own(TEXT("DISPLAY"), built(&ask));
    }
    if (y < parameter_bar && x + entry_wide() + 6 >= wide) {
        if (entry != no_entry) {
            entry_end((struct text){});
        } else {
            // The window that has the keyboard is to have it back afterwards.
            struct text has = {};
            windows_read();
            for (struct text rest = windows; set_next(&rest, &has);) {
                if (text_same(record_part(has, 9, 0, 0), TEXT("YES"))) {
                    before = text_number(record_part(has, 0, 0, 0));
                }
            }
            before = before == window ? 0 : before;
            give_keys(window);
            entry = naming;
            typed_length = 0;
        }
        windows_read();
        draw();
        return;
    }
    if (x >= parameter_dock || y < parameter_bar + parameter_gap / 2) {
        return;
    }
    struct text record =
        mark_at((y - parameter_bar - parameter_gap / 2) / (parameter_mark + parameter_gap) + 1);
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

// SETTINGS: one of this module's settings has changed: the ground is drawn with it.
void do_settings(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    if (window != 0) {
        draw();
    }
}

// RESIZED: the display's word that the sizes things are drawn at have changed: the
// window's number, its width and height, a character's width and height, and the size
// of the interface's words.
void do_resized(const struct request *request, struct builder *reply) {
    uint64_t size = text_number(record_part(request->record, 6, 0, 0));
    (void)reply;
    text_size = size > 0 ? size : text_size;
    if (window != 0) {
        draw();
    }
}

// KEY: from the display, while the ground has the keyboard: DOWN or UP, the key's
// name and the character it makes. The keys are for the bar's line, while it is
// there: Enter sends what is typed, Escape lets it be.
void do_key(const struct request *request, struct builder *reply) {
    struct text name = record_part(request->record, 2, 0, 0);
    struct text character = record_part(request->record, 3, 0, 0);
    (void)reply;
    if ((entry != naming && entry != passing) ||
        !text_same(record_part(request->record, 1, 0, 0), TEXT("DOWN"))) {
        return;
    }
    if (text_same(name, TEXT("ESCAPE"))) {
        entry_end((struct text){});
    } else if (text_same(name, TEXT("ENTER"))) {
        entry_send();
    } else if (text_same(name, TEXT("BACKSPACE"))) {
        // The last character, which may be several bytes.
        while (typed_length > 0 && (typed[--typed_length] & 0xc0) == 0x80) {
        }
    } else if (character.length > 0 && typed_length + character.length <= sizeof typed) {
        memcpy(typed + typed_length, character.bytes, character.length);
        typed_length += character.length;
    }
    windows_read();
    draw();
}
