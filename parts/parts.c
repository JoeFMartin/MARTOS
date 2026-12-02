// The parts programs are made of: see parts.h. Everything here is drawn with the
// display module's drawing instructions: the display knows nothing of buttons.
#include "parts.h"

struct panel panel;

// The module's operations that this library has: its declaration lists them.
operation do_pointer;
operation do_key;
operation do_resized;
operation do_closed;
operation do_closing;
operation do_shown;

// How big the parts are is the display module's to say, by two of its settings: the
// size of the interface's words (its parameter INTERFACESIZE) and the height of a line
// of the screen's plain text (its FONT, SIZE and SCALE). It gives both when it opens
// the window, and again whenever either changes; the rest follows from them.
static int64_t text_size;   // the size of the interface's words
static int64_t line_high;   // the height of a line of plain text
static int64_t row_tall;    // the height of a row of a list or a menu
static int64_t foot;        // the height of the window's foot
static int64_t answer_wide; // how wide the foot's Yes and No are

// Takes the sizes from what the display says of a window: its reply to OPEN, or its
// word that the window is RESIZED. Until it has said, the sizes are its usual ones.
static void sized(struct text said) {
    text_size = (int64_t)text_number(record_part(said, 6, 0, 0));
    line_high = (int64_t)text_number(record_part(said, 5, 0, 0));
    text_size = text_size > 0 ? text_size : 15;
    line_high = line_high > 0 ? line_high : 18;
    row_tall = text_size + 11;
    foot = text_size + 19;
    answer_wide = 4 * text_size + 10;
}

static uint8_t frame_bytes[1 << 16];
static struct builder frame;
static uint8_t told_bytes[200]; // what the foot says,
static uint64_t told_length;
static uint8_t asked_bytes[200]; // and the sentence it asks about
static uint64_t asked_length;

// Drawing instructions, added to the frame being made.

static void add(int64_t number) {
    build_field(&frame, number < 0 ? TEXT("-") : (struct text){});
    build_number(&frame, 0, (uint64_t)(number < 0 ? -number : number));
}

static void begin(struct text kind, int64_t x, int64_t y) {
    build_record(&frame, kind);
    add(x);
    add(y);
}

static void box(int64_t x, int64_t y, int64_t wide, int64_t high, int64_t radius,
                struct text colour) {
    begin(radius > 0 ? TEXT("ROUND") : TEXT("RECT"), x, y);
    add(wide);
    add(high);
    if (radius > 0) {
        add(radius);
    }
    build_field(&frame, colour);
}

static void stroke(int64_t x, int64_t y, int64_t to_x, int64_t to_y) {
    begin(TEXT("LINE"), x, y);
    add(to_x);
    add(to_y);
    build_field(&frame, TEXT("TEXT"));
}

// What follows is drawn only within a box; or, again, anywhere in the window.
static void within(int64_t x, int64_t y, int64_t wide, int64_t high) {
    begin(TEXT("CLIP"), x, y);
    add(wide);
    add(high);
}

static void anywhere(void) { build_record(&frame, TEXT("CLIP")); }

static void write(int64_t x, int64_t y, struct text colour, struct text words, bool mono,
                  struct text where) {
    begin(TEXT("TEXT"), x, y);
    build_field(&frame, colour);
    build_field(&frame, words);
    // The interface's font at its size; or, with nothing said, the screen's plain text.
    build_field(&frame, mono ? (struct text){} : TEXT("INTERFACE"));
    build_field(&frame, (struct text){});
    if (!mono) {
        build_number(&frame, 0, (uint64_t)text_size);
    }
    build_field(&frame, where);
}

// Rows.

void rows_add(struct builder *rows, struct text column) {
    if (rows->length == 0) {
        build_record(rows, column);
    } else {
        build_field(rows, column);
    }
}

struct text rows_of(const struct builder *rows) {
    return rows->length > 4 ? (struct text){rows->bytes + 4, rows->length - 4} : (struct text){};
}

uint64_t part_rows(const struct part *part) {
    uint64_t count = part->words.length > 0 ? 1 : 0;
    for (uint64_t at = 0; at < part->words.length; at++) {
        count += part->words.bytes[at] == field_mark ? 1 : 0;
    }
    return count;
}

struct text part_row(const struct part *part, uint64_t row) {
    return row == 0 ? (struct text){} : record_part(part->words, row - 1, 0, 0);
}

// A list: how high a row is, where its rows begin, and how many it has room to show.
static int64_t row_high(const struct part *part) { return part->mono ? line_high + 2 : row_tall; }

static int64_t rows_top(const struct part *part) {
    return part->y + 1 + (part->heads.length > 0 ? row_high(part) : 0);
}

static uint64_t rows_shown(const struct part *part) {
    int64_t room = part->y + part->high - 1 - rows_top(part);
    return room > 0 ? (uint64_t)(room / row_high(part)) : 0;
}

// Keeps a list's first row shown where its rows allow, and its chosen row in sight.
static void bring(struct part *part, bool chosen) {
    uint64_t shown = rows_shown(part);
    uint64_t count = part_rows(part);
    if (chosen && part->chosen > 0 && part->chosen <= part->first) {
        part->first = part->chosen - 1;
    }
    if (chosen && part->chosen > part->first + shown) {
        part->first = part->chosen - shown;
    }
    uint64_t most = count > shown ? count - shown : 0;
    part->first = part->first > most ? most : part->first;
}

// One row of a list, or its headings: each column within its own room.
static void cells(const struct part *part, struct text row, int64_t y, struct text colour) {
    for (uint64_t column = 0; column <= part_tabs; column++) {
        int64_t from = column == 0 ? 0 : part->tabs[column - 1];
        int64_t to =
            column < part_tabs && part->tabs[column] > 0 ? part->tabs[column] : part->wide - 8;
        if (column > 0 && from == 0) {
            break;
        }
        within(part->x + from + 1, y, to - from - 2, row_high(part));
        write(part->x + from + 8,
              y + (row_high(part) - (part->mono ? line_high : text_size)) / 2 -
                  (part->mono ? 0 : 1),
              colour, record_part(row, 0, column + 1, 0), part->mono, (struct text){});
    }
}

static void draw_list(const struct part *part, bool keys) {
    int64_t high = row_high(part);
    int64_t top = rows_top(part);
    uint64_t shown = rows_shown(part);
    uint64_t count = part_rows(part);
    box(part->x, part->y, part->wide, part->high, 0, keys ? TEXT("HIGHLIGHT") : TEXT("DIM"));
    box(part->x + 1, part->y + 1, part->wide - 2, part->high - 2, 0, TEXT("BACKGROUND"));
    if (part->heads.length > 0) {
        cells(part, part->heads, part->y + 1, TEXT("QUIET"));
    }
    for (uint64_t at = 0; at < shown && part->first + at < count; at++) {
        int64_t y = top + (int64_t)at * high;
        if (part->first + at + 1 == part->chosen) {
            anywhere();
            box(part->x + 1, y, part->wide - 2, high, 0, TEXT("HIGHLIGHT"));
        }
        cells(part, part_row(part, part->first + at + 1), y, TEXT("TEXT"));
    }
    anywhere();
    if (count > shown && shown > 0) {
        // How far down the rows shown are, as a bar down the list's right edge.
        int64_t room = (int64_t)shown * high;
        int64_t bar = room * (int64_t)shown / (int64_t)count;
        bar = bar < 12 ? 12 : bar;
        box(part->x + part->wide - 5,
            top + (room - bar) * (int64_t)part->first / (int64_t)(count - shown), 3, bar, 0,
            TEXT("QUIET"));
    }
}

// A line to type in: what has been typed, with a bar where the next character goes
// while the keyboard is the line's. Typed past its end, it shows up to the bar.
static void draw_line(const struct part *part, bool keys, int64_t down) {
    bool far = keys && (int64_t)part->cursor * 8 > part->wide - 40;
    box(part->x, part->y, part->wide, part->high, 5, keys ? TEXT("HIGHLIGHT") : TEXT("DIM"));
    box(part->x + 1, part->y + 1, part->wide - 2, part->high - 2, 4, TEXT("BACKGROUND"));
    within(part->x + 6, part->y, part->wide - 12, part->high);
    if (part->typed_length == 0 && !keys) {
        write(part->x + 10, down, TEXT("QUIET"), part->words, false, (struct text){});
        return;
    }
    begin(TEXT("TEXT"), far ? part->x + part->wide - 10 : part->x + 10, down);
    build_field(&frame, TEXT("TEXT"));
    build_field(&frame, (struct text){});
    for (uint64_t at = 0; at <= part->typed_length; at++) {
        if (keys && at == part->cursor) {
            build_text(&frame, TEXT("|"));
        }
        if ((far && at == part->cursor) || at == part->typed_length) {
            break;
        }
        if (!part->secret) {
            build_text(&frame, (struct text){part->typed + at, 1});
        } else if ((part->typed[at] & 0xc0) != 0x80) {
            build_text(&frame, TEXT("*"));
        }
    }
    build_field(&frame, TEXT("INTERFACE"));
    add(text_size);
    build_field(&frame, far ? TEXT("RIGHT") : (struct text){});
}

// Where an open menu's rows begin: under it, or above it if there is no room under.
static int64_t menu_top(const struct part *part) {
    int64_t high = (int64_t)part_rows(part) * row_tall;
    return part->y + part->high + 2 + high <= panel.high + foot ? part->y + part->high + 2
                                                                : part->y - high - 2;
}

static void draw_open(const struct part *part) {
    int64_t top = menu_top(part);
    uint64_t count = part_rows(part);
    box(part->x - 1, top - 1, part->wide + 2, (int64_t)count * row_tall + 2, 6, TEXT("QUIET"));
    box(part->x, top, part->wide, (int64_t)count * row_tall, 5, TEXT("DIM"));
    for (uint64_t row = 1; row <= count; row++) {
        int64_t y = top + (int64_t)(row - 1) * row_tall;
        if (row == part->chosen) {
            box(part->x + 3, y + 2, part->wide - 6, row_tall - 4, 4, TEXT("HIGHLIGHT"));
        }
        write(part->x + 10, y + (row_tall - text_size) / 2 - 1, TEXT("TEXT"),
              record_part(part_row(part, row), 0, 1, 0), false, (struct text){});
    }
}

static void draw(const struct part *part) {
    bool keys = part == panel.keys;
    int64_t down = part->y + (part->high - text_size) / 2 - 1;
    int64_t middle = part->y + part->high / 2;
    if (part->kind == part_words) {
        within(part->x, part->y, part->wide, part->high);
        write(part->x, down, part->quiet ? TEXT("QUIET") : TEXT("TEXT"), part->words, false,
              (struct text){});
    } else if (part->kind == part_button) {
        box(part->x, part->y, part->wide, part->high, 6,
            part == panel.held ? TEXT("HIGHLIGHT") : TEXT("DIM"));
        within(part->x, part->y, part->wide, part->high);
        write(part->x + part->wide / 2, down, TEXT("TEXT"), part->words, false, TEXT("CENTRE"));
    } else if (part->kind == part_tick) {
        box(part->x, middle - 9, 18, 18, 4, TEXT("DIM"));
        if (part->ticked) {
            box(part->x + 4, middle - 5, 10, 10, 2, TEXT("HIGHLIGHT"));
        }
        within(part->x, part->y, part->wide, part->high);
        write(part->x + 26, down, TEXT("TEXT"), part->words, false, (struct text){});
    } else if (part->kind == part_line) {
        draw_line(part, keys, down);
    } else if (part->kind == part_list) {
        draw_list(part, keys);
    } else if (part->kind == part_menu) {
        box(part->x, part->y, part->wide, part->high, 5, TEXT("DIM"));
        within(part->x, part->y, part->wide - 24, part->high);
        write(part->x + 10, down, TEXT("TEXT"), record_part(part_row(part, part->chosen), 0, 1, 0),
              false, (struct text){});
        anywhere();
        stroke(part->x + part->wide - 20, middle - 2, part->x + part->wide - 15, middle + 3);
        stroke(part->x + part->wide - 15, middle + 3, part->x + part->wide - 10, middle - 2);
    }
    anywhere();
}

// The foot's Yes or No: where it begins.
static int64_t answer_x(bool yes) { return panel.wide - (yes ? 2 : 1) * (answer_wide + 8); }

static void draw_foot(void) {
    box(0, panel.high, panel.wide, 1, 0, TEXT("DIM"));
    within(12, panel.high, panel.wide - (panel.asking ? 2 * answer_wide + 40 : 24), foot);
    write(12, panel.high + (foot - text_size) / 2, panel.failed ? TEXT("ALERT") : TEXT("QUIET"),
          (struct text){told_bytes, told_length}, false, (struct text){});
    anywhere();
    for (int64_t yes = 0; yes < 2 && panel.asking; yes++) {
        box(answer_x(yes == 1), panel.high + 4, answer_wide, foot - 8, 6,
            yes == 1 ? TEXT("HIGHLIGHT") : TEXT("DIM"));
        write(answer_x(yes == 1) + answer_wide / 2, panel.high + (foot - text_size) / 2,
              TEXT("TEXT"), yes == 1 ? TEXT("Yes") : TEXT("No"), false, TEXT("CENTRE"));
    }
}

void panel_show(void) {
    frame = (struct builder){.bytes = frame_bytes, .capacity = sizeof frame_bytes};
    build_record(&frame, TEXT("FRAME"));
    build_number(&frame, field_mark, panel.window);
    for (uint64_t index = 0; index < panel.count; index++) {
        if (!panel.parts[index]->hidden) {
            draw(panel.parts[index]);
        }
    }
    draw_foot();
    if (panel.open != nullptr) {
        draw_open(panel.open);
    }
    module_call(TEXT("DISPLAY"), built(&frame));
}

void panel_add(struct part *part, enum part_kind kind, struct text words) {
    part->kind = kind;
    part->words = words;
    if (panel.count < panel_parts) {
        panel.parts[panel.count++] = part;
    }
    if (panel.keys == nullptr && (kind == part_line || kind == part_list)) {
        panel.keys = part;
    }
}

bool panel_open(struct text title, int64_t wide, int64_t high, struct builder *reply) {
    struct text why = {};
    frame = (struct builder){.bytes = frame_bytes, .capacity = sizeof frame_bytes};
    build_record(&frame, TEXT("OPEN"));
    build_field(&frame, title);
    sized((struct text){});
    add(wide);
    add(high + foot);
    struct text answer = module_call(TEXT("DISPLAY"), built(&frame));
    if (reply_failed(&answer, &why)) {
        reply_error(reply, why);
        module_end();
        return false;
    }
    struct text made = set_find(answer, TEXT("WINDOW"));
    panel.window = text_number(record_part(made, 1, 0, 0));
    panel.wide = (int64_t)text_number(record_part(made, 2, 0, 0));
    sized(made);
    panel.high = (int64_t)text_number(record_part(made, 3, 0, 0)) - foot;
    panel_lay();
    return true;
}

void panel_say(struct text words) {
    told_length = words.length < sizeof told_bytes ? words.length : sizeof told_bytes;
    memcpy(told_bytes, words.bytes, told_length);
    panel.failed = false;
}

// Sends the shared reader a sentence, agreed to or not, and takes what it says.
static bool carry(struct text sentence, struct text second, struct text third, bool agreed) {
    struct text first = {};
    frame = (struct builder){.bytes = frame_bytes, .capacity = sizeof frame_bytes};
    build_record(&frame, TEXT("SENTENCE"));
    build_field(&frame, sentence);
    build_text(&frame, second);
    build_text(&frame, third);
    build_field(&frame, agreed ? TEXT("CONFIRMED") : (struct text){});
    struct text answer = module_call(TEXT("READER"), built(&frame));
    set_next(&answer, &first);
    bool worked = text_same(record_part(first, 0, 0, 0), TEXT("OK"));
    panel.asking = text_same(record_part(first, 0, 0, 0), TEXT("ASK")) &&
                   text_same(record_part(first, 3, 0, 0), TEXT("CONFIRM"));
    if (panel.asking) {
        // Agreed to, it is the sentence the reader gives back that is sent again.
        struct text again = record_part(first, 2, 0, 0);
        asked_length = again.length < sizeof asked_bytes ? again.length : 0;
        memcpy(asked_bytes, again.bytes, asked_length);
    }
    panel_say(record_part(first, 1, 0, 0));
    panel.failed = !worked && !panel.asking;
    return worked;
}

bool panel_tell(struct text first, struct text second, struct text third) {
    return carry(first, second, third, false);
}

bool records_read(struct text file, struct text owner, struct builder *kept, uint64_t *place,
                  uint64_t portion) {
    uint8_t ask_bytes[128];
    uint64_t next = place != nullptr ? *place : 0;
    struct text status = {};
    struct text why = {};
    struct text record = {};
    do {
        struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
        build_record(&ask, TEXT("SCAN"));
        build_field(&ask, file);
        if (owner.length > 0) {
            build_part(&ask, value_mark, owner);
        }
        build_field(&ask, (struct text){});
        if (next != 0) {
            build_number(&ask, 0, next);
        }
        if (portion > 0) {
            build_number(&ask, field_mark, portion);
        }
        struct text answer = module_call(TEXT("STORAGE"), built(&ask));
        struct text all = answer;
        set_next(&all, &status);
        if (reply_failed(&answer, &why)) {
            return false;
        }
        next = text_number(record_part(status, 2, 0, 0));
        while (set_next(&answer, &record)) {
            if (set_find(built(kept), record_part(record, 0, 0, 0)).length == 0) {
                build_record(kept, record);
            }
        }
    } while (next != 0 && place == nullptr);
    if (place != nullptr) {
        *place = next;
    }
    return true;
}

// Says whether one identifier comes before another.
static bool before(struct text one, struct text other) {
    bool numbers = one.length > 0 && other.length > 0;
    for (uint64_t at = 0; at < one.length + other.length; at++) {
        uint8_t byte = at < one.length ? one.bytes[at] : other.bytes[at - one.length];
        numbers = numbers && byte >= '0' && byte <= '9';
    }
    if (numbers && text_number(one) != text_number(other)) {
        return text_number(one) < text_number(other);
    }
    return text_order(one, other) < 0;
}

bool records_next(struct text set, struct text *record) {
    struct text last = record_part(*record, 0, 0, 0);
    bool started = record->length > 0;
    struct text best = {};
    struct text one = {};
    for (struct text rest = set; set_next(&rest, &one);) {
        struct text name = record_part(one, 0, 0, 0);
        if ((!started || before(last, name)) &&
            (best.length == 0 || before(name, record_part(best, 0, 0, 0)))) {
            best = one;
        }
    }
    *record = best;
    return best.length > 0;
}

// Events.

static int64_t whole(struct text text) {
    bool minus = text.length > 0 && text.bytes[0] == '-';
    int64_t value =
        (int64_t)text_number(minus ? (struct text){text.bytes + 1, text.length - 1} : text);
    return minus ? -value : value;
}

static bool inside(const struct part *part, int64_t x, int64_t y) {
    return x >= part->x && x < part->x + part->wide && y >= part->y && y < part->y + part->high;
}

// Tells the program what was acted on, if anything was, and shows the window again.
static void done(struct part *acted, bool act) {
    if (act) {
        panel_act(acted);
    }
    panel_show();
}

// POINTER: from the display module, when the pointer does something over the window:
// the window's number, DOWN, UP, MOVE or WHEEL, where, and how far the wheel turned.
void do_pointer(const struct request *request, struct builder *reply) {
    struct text what = record_part(request->record, 2, 0, 0);
    int64_t x = whole(record_part(request->record, 3, 0, 0));
    int64_t y = whole(record_part(request->record, 4, 0, 0));
    struct part *over = nullptr;
    struct part *acted = nullptr;
    (void)reply;
    for (uint64_t index = 0; index < panel.count; index++) {
        if (!panel.parts[index]->hidden && inside(panel.parts[index], x, y)) {
            over = panel.parts[index];
        }
    }
    if (text_same(what, TEXT("WHEEL")) && over != nullptr && over->kind == part_list) {
        // The display says how many lines the wheel turned.
        int64_t first = (int64_t)over->first - whole(record_part(request->record, 5, 0, 0));
        over->first = first < 0 ? 0 : (uint64_t)first;
        bring(over, false);
        panel_show();
    } else if (text_same(what, TEXT("UP")) && panel.held != nullptr) {
        // A button acts when the pointer is let go on it.
        acted = over == panel.held ? over : nullptr;
        panel.held = nullptr;
        done(acted, acted != nullptr);
    }
    if (!text_same(what, TEXT("DOWN"))) {
        return;
    }
    panel.opened = false;
    if (panel.asking && y >= panel.high) {
        // The foot's Yes carries the sentence out, and the program is told so, to
        // show what there is now; its No lets it be.
        if (x >= answer_x(true) && x < answer_x(true) + answer_wide) {
            carry((struct text){asked_bytes, asked_length}, (struct text){}, (struct text){}, true);
            done(nullptr, true);
        } else if (x >= answer_x(false)) {
            panel.asking = false;
            panel_say(TEXT("Nothing was done."));
            panel_show();
        }
        return;
    }
    if (panel.open != nullptr) {
        // A press on one of an open menu's rows chooses it; any press shuts the menu.
        struct part *menu = panel.open;
        int64_t top = menu_top(menu);
        panel.open = nullptr;
        if (x >= menu->x && x < menu->x + menu->wide && y >= top &&
            y < top + (int64_t)part_rows(menu) * row_tall) {
            menu->chosen = (uint64_t)((y - top) / row_tall) + 1;
            acted = menu;
        }
        done(acted, acted != nullptr);
        return;
    }
    if (over == nullptr) {
        return;
    }
    if (over->kind == part_button) {
        panel.held = over;
    } else if (over->kind == part_tick) {
        over->ticked = !over->ticked;
        acted = over;
    } else if (over->kind == part_menu) {
        panel.open = over;
    } else if (over->kind == part_line) {
        panel.keys = over;
        over->cursor = over->typed_length;
    } else if (over->kind == part_list) {
        panel.keys = over;
        if (y >= rows_top(over)) {
            uint64_t row = over->first + (uint64_t)((y - rows_top(over)) / row_high(over)) + 1;
            if (row <= part_rows(over) && row <= over->first + rows_shown(over)) {
                panel.opened = row == over->chosen;
                over->chosen = row;
                acted = over;
            }
        }
    }
    done(acted, acted != nullptr);
}

// A key for a line to type in. Returns whether what is typed there has changed.
static bool line_key(struct part *line, struct text name, struct text typed) {
    uint64_t before = line->cursor;
    uint64_t after = line->cursor;
    // The characters each side of the cursor: one may be several bytes.
    for (bool first = true; before > 0 && (first || (line->typed[before] & 0xc0) == 0x80);) {
        before--;
        first = false;
    }
    for (bool first = true;
         after < line->typed_length && (first || (line->typed[after] & 0xc0) == 0x80);) {
        after++;
        first = false;
    }
    uint64_t from = text_same(name, TEXT("BACKSPACE")) ? before : line->cursor;
    uint64_t to = text_same(name, TEXT("DELETE")) ? after : line->cursor;
    if (text_same(name, TEXT("LEFT")) || text_same(name, TEXT("RIGHT"))) {
        line->cursor = text_same(name, TEXT("LEFT")) ? before : after;
    } else if (text_same(name, TEXT("HOME")) || text_same(name, TEXT("END"))) {
        line->cursor = text_same(name, TEXT("HOME")) ? 0 : line->typed_length;
    } else if (from < to) {
        for (uint64_t at = to; at < line->typed_length; at++) {
            line->typed[at - (to - from)] = line->typed[at];
        }
        line->typed_length -= to - from;
        line->cursor = from;
        return true;
    } else if (typed.length > 0 && line->typed_length + typed.length <= part_typed_room &&
               !text_same(name, TEXT("ENTER")) && !text_same(name, TEXT("TAB"))) {
        for (uint64_t at = line->typed_length; at > line->cursor; at--) {
            line->typed[at - 1 + typed.length] = line->typed[at - 1];
        }
        memcpy(line->typed + line->cursor, typed.bytes, typed.length);
        line->typed_length += typed.length;
        line->cursor += typed.length;
        return true;
    }
    return false;
}

// A key for a list. Returns whether another row is chosen now.
static bool list_key(struct part *list, struct text name) {
    uint64_t count = part_rows(list);
    uint64_t page = rows_shown(list) > 1 ? rows_shown(list) - 1 : 1;
    uint64_t was = list->chosen;
    if (text_same(name, TEXT("UP"))) {
        list->chosen = was > 1 ? was - 1 : 1;
    } else if (text_same(name, TEXT("DOWN"))) {
        list->chosen = was + 1;
    } else if (text_same(name, TEXT("PAGEUP"))) {
        list->chosen = was > page ? was - page : 1;
    } else if (text_same(name, TEXT("PAGEDOWN"))) {
        list->chosen = was + page;
    } else if (text_same(name, TEXT("HOME"))) {
        list->chosen = 1;
    } else if (text_same(name, TEXT("END"))) {
        list->chosen = count;
    }
    list->chosen = list->chosen > count ? count : list->chosen;
    bring(list, true);
    return list->chosen != was;
}

// KEY: from the display module, while the window has the keyboard: DOWN or UP, the
// key's name, and the character it makes. Tab goes from one part that takes keys to
// the next; Enter acts on the one that has them.
void do_key(const struct request *request, struct builder *reply) {
    struct text name = record_part(request->record, 2, 0, 0);
    struct part *keys = panel.keys;
    bool act = false;
    (void)reply;
    if (!text_same(record_part(request->record, 1, 0, 0), TEXT("DOWN"))) {
        return;
    }
    panel.opened = false;
    panel.open = nullptr;
    if (text_same(name, TEXT("TAB"))) {
        uint64_t at = 0;
        while (at < panel.count && panel.parts[at] != keys) {
            at++;
        }
        for (uint64_t step = 1; step <= panel.count; step++) {
            struct part *next = panel.parts[(at + step) % panel.count];
            if (!next->hidden && (next->kind == part_line || next->kind == part_list)) {
                panel.keys = next;
                break;
            }
        }
    } else if (keys != nullptr && !keys->hidden && text_same(name, TEXT("ENTER"))) {
        panel.opened = true;
        act = keys->kind == part_line || keys->chosen > 0;
    } else if (keys != nullptr && !keys->hidden && keys->kind == part_line) {
        act = line_key(keys, name, record_part(request->record, 3, 0, 0));
    } else if (keys != nullptr && !keys->hidden && keys->kind == part_list) {
        act = list_key(keys, name);
    }
    done(keys, act);
}

// RESIZED: the display module's word that the window is of another size, or that the
// sizes things are drawn at have changed: the window's number, its width and its
// height, a character's width and height, and the size of the interface's words.
void do_resized(const struct request *request, struct builder *reply) {
    (void)reply;
    panel.wide = whole(record_part(request->record, 2, 0, 0));
    sized(request->record);
    panel.high = whole(record_part(request->record, 3, 0, 0)) - foot;
    panel_lay();
    for (uint64_t index = 0; index < panel.count; index++) {
        if (panel.parts[index]->kind == part_list) {
            bring(panel.parts[index], false);
        }
    }
    panel_show();
}

// CLOSED: the user has closed the window, so this copy's work is done.
void do_closed(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    module_end();
}

// CLOSING: the system is shutting down, which ends this copy as closing its window does.
void do_closing(const struct request *request, struct builder *reply) { do_closed(request, reply); }

// SHOWN: says what the window shows, as records: one for each part in sight, which is
// its kind and what it says, and then for a tick box YES if it is ticked, for a line
// what is typed in it, for a menu the row chosen, and for a list the number of the
// row chosen, how many rows it has, and each row in sight as a field; and last FOOT,
// with what the foot says, and ASKING if it asks for a yes or FAILED if the last
// sentence did not work.
void do_shown(const struct request *request, struct builder *reply) {
    (void)request;
    build_record(reply, TEXT("OK"));
    for (uint64_t index = 0; index < panel.count; index++) {
        const struct part *part = panel.parts[index];
        if (part->hidden) {
            continue;
        }
        build_record(reply, part->kind == part_words    ? TEXT("WORDS")
                            : part->kind == part_button ? TEXT("BUTTON")
                            : part->kind == part_tick   ? TEXT("TICK")
                            : part->kind == part_line   ? TEXT("LINE")
                            : part->kind == part_list   ? TEXT("LIST")
                                                        : TEXT("MENU"));
        if (part->kind == part_list) {
            build_number(reply, field_mark, part->chosen);
            build_number(reply, field_mark, part_rows(part));
            for (uint64_t at = 0; at < rows_shown(part) && part->first + at < part_rows(part);
                 at++) {
                build_field(reply, part_row(part, part->first + at + 1));
            }
            continue;
        }
        build_field(reply, part->kind == part_menu ? part_row(part, part->chosen) : part->words);
        if (part->kind == part_tick) {
            build_field(reply, part->ticked ? TEXT("YES") : (struct text){});
        } else if (part->kind == part_line) {
            build_field(reply, (struct text){part->typed, part->typed_length});
        }
    }
    build_record(reply, TEXT("FOOT"));
    build_field(reply, (struct text){told_bytes, told_length});
    build_field(reply, panel.asking   ? TEXT("ASKING")
                       : panel.failed ? TEXT("FAILED")
                                      : (struct text){});
}
