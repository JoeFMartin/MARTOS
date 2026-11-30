// The editor (spec section 10, "The editor"): shows one record of a file in a window,
// a field to a line, and changes it as the user types. EDIT SOURCE CLOCK/CLOCK.C opens
// that record; a record the file does not have yet starts empty. F2 writes the record,
// and so does closing the window: UNDO at the terminal takes a write back.
#include "declared.h"

// The record's fields as they are kept: a field mark between one line and the next.
constexpr uint64_t room = 1 << 20;
static uint8_t text[room];
static uint64_t length;
static uint64_t cursor; // where in text the next character typed goes
static uint64_t top;    // the first line shown, counting from 0
static uint64_t left;   // the first column shown
static bool changed;

// The file as the request named it (its name and the account that owns it) and the
// record's identifier.
static uint8_t file_bytes[128];
static uint8_t name_bytes[128];
static struct text file, name;

// What the last line of the window says if the record could not be written.
static uint8_t said_bytes[128];
static struct text said;

static uint64_t window, wide, high, cell_wide, cell_high;
constexpr uint64_t margin = 8;
constexpr uint64_t tab = 4;

static uint8_t request_bytes[room + 4096];

static bool continues(uint64_t at) { return at < length && (text[at] & 0xc0) == 0x80; }

// Where the line holding a place starts and ends.
static uint64_t line_start(uint64_t at) {
    while (at > 0 && text[at - 1] != field_mark) {
        at--;
    }
    return at;
}

static uint64_t line_end(uint64_t at) {
    while (at < length && text[at] != field_mark) {
        at++;
    }
    return at;
}

// How many characters lie between two places on a line, and the place a number of
// characters along a line, or its end if it is shorter.
static uint64_t characters(uint64_t from, uint64_t to) {
    uint64_t count = 0;
    for (uint64_t at = from; at < to; at++) {
        count += continues(at) ? 0 : 1;
    }
    return count;
}

static uint64_t along(uint64_t start, uint64_t column) {
    uint64_t at = start;
    while (at < length && text[at] != field_mark && (column > 0 || continues(at))) {
        column -= continues(at) ? 0 : 1;
        at++;
    }
    return at;
}

// Where a line starts, by its number; past the last line, the last line's start.
static uint64_t line_at(uint64_t number) {
    uint64_t at = 0;
    while (number > 0 && line_end(at) < length) {
        at = line_end(at) + 1;
        number--;
    }
    return at;
}

static uint64_t lines_before(uint64_t place) {
    uint64_t count = 0;
    for (uint64_t at = 0; at < place; at++) {
        count += text[at] == field_mark ? 1 : 0;
    }
    return count;
}

// Moves the cursor a number of lines up or down, keeping its column where it can.
static void move_lines(uint64_t count, bool down) {
    uint64_t column = characters(line_start(cursor), cursor);
    uint64_t line = lines_before(cursor);
    line = down ? line + count : line > count ? line - count : 0;
    cursor = along(line_at(line), column);
}

static void put(struct text bytes) {
    if (length + bytes.length > room) {
        return;
    }
    for (uint64_t at = length; at > cursor; at--) {
        text[at - 1 + bytes.length] = text[at - 1];
    }
    memcpy(text + cursor, bytes.bytes, bytes.length);
    length += bytes.length;
    cursor += bytes.length;
    changed = true;
}

// Takes out what lies between the cursor and a place after it.
static void take(uint64_t end) {
    for (uint64_t at = end; at < length; at++) {
        text[cursor + at - end] = text[at];
    }
    length -= end - cursor;
    changed = changed || end > cursor;
}

static void say(struct text what) {
    said.length = what.length < sizeof said_bytes ? what.length : sizeof said_bytes;
    memcpy(said_bytes, what.bytes, said.length);
    said.bytes = said_bytes;
}

// Starts a request to the storage engine about the file: READ or WRITE.
static struct builder about_file(struct text operation) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&ask, operation);
    build_field(&ask, file);
    return ask;
}

// Writes the record, if it has changed. The copy asks in its own name: it runs for
// the account that started it, whoever's key or closing brought it here.
static void save(void) {
    struct text why = {};
    if (!changed) {
        return;
    }
    struct builder ask = about_file(TEXT("WRITE"));
    build_record(&ask, name);
    build_field(&ask, (struct text){text, length});
    struct text answer = module_call_own(TEXT("STORAGE"), built(&ask));
    changed = reply_failed(&answer, &why);
    say(why);
}

static void build_number_at(struct builder *frame, uint64_t column, uint64_t row) {
    build_number(frame, field_mark, margin + column * cell_wide);
    build_number(frame, field_mark, margin + row * cell_high);
}

// Sends the display module everything the window shows: the lines around the cursor,
// the cursor, and a last line saying which record this is and where the cursor stands.
static void draw(void) {
    struct builder frame = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    uint64_t rows = cell_high == 0 ? 0 : (high - 2 * margin) / cell_high;
    uint64_t columns = cell_wide == 0 ? 0 : (wide - 2 * margin) / cell_wide;
    if (rows < 2 || columns < 2) {
        return;
    }
    rows--;
    uint64_t line = lines_before(cursor);
    uint64_t column = characters(line_start(cursor), cursor);
    top = line < top ? line : line >= top + rows ? line - rows + 1 : top;
    left = column < left ? column : column >= left + columns ? column - columns + 1 : left;
    build_record(&frame, TEXT("FRAME"));
    build_number(&frame, field_mark, window);
    build_record(&frame, TEXT("RECT"));
    build_number_at(&frame, column - left, line - top);
    build_number(&frame, field_mark, cell_wide);
    build_number(&frame, field_mark, cell_high);
    build_field(&frame, TEXT("HIGHLIGHT"));
    uint64_t at = line_at(top);
    for (uint64_t row = 0; row < rows && (row == 0 || at <= length); row++) {
        uint64_t from = along(at, left);
        build_record(&frame, TEXT("TEXT"));
        build_number_at(&frame, 0, row);
        build_field(&frame, TEXT("TEXT"));
        build_field(&frame, (struct text){text + from, along(from, columns) - from});
        at = line_end(at) + 1;
    }
    build_record(&frame, TEXT("TEXT"));
    build_number_at(&frame, 0, rows);
    build_field(&frame, said.length > 0 ? TEXT("ALERT") : TEXT("DIM"));
    build_field(&frame, said.length > 0 ? said : name);
    if (said.length == 0) {
        build_text(&frame, TEXT("  line "));
        build_number(&frame, 0, line + 1);
        build_text(&frame, TEXT(" of "));
        build_number(&frame, 0, lines_before(length) + 1);
        build_text(&frame, changed ? TEXT("  changed: F2 writes it") : TEXT(""));
    }
    module_call(TEXT("DISPLAY"), built(&frame));
}

// Keys can come faster than the window can be drawn, and a key that waits behind too
// many others is lost. So a key only changes the text, and the window is drawn a
// moment later, once for all the keys that came in the meantime.
static bool draw_due;

static void draw_soon(void) {
    uint8_t bytes[32];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    if (draw_due) {
        return;
    }
    build_record(&ask, TEXT("TIMER"));
    build_number(&ask, field_mark, 2);
    module_call(TEXT("CORE"), built(&ask));
    draw_due = true;
}

// TIMER: the moment is up.
void do_timer(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    draw_due = false;
    draw();
}

// OPEN: what the verb EDIT runs, in a copy of this module made for the call. Reads the
// record and opens the window.
void do_open(const struct request *request, struct builder *reply) {
    struct text from = record_part(request->record, clause_file, 0, 0);
    struct text wanted = record_part(request->record, clause_records, 1, 0);
    struct text why = {};
    struct text record = {};
    if (record_part(from, 0, 3, 0).length > 0 || from.length > sizeof file_bytes ||
        wanted.length > sizeof name_bytes) {
        reply_error(reply, TEXT("The editor changes records of files the storage engine keeps."));
        module_end();
        return;
    }
    memcpy(file_bytes, from.bytes, from.length);
    memcpy(name_bytes, wanted.bytes, wanted.length);
    file = (struct text){file_bytes, from.length};
    name = (struct text){name_bytes, wanted.length};
    struct builder ask = about_file(TEXT("READ"));
    build_field(&ask, name);
    struct text answer = module_call_own(TEXT("STORAGE"), built(&ask));
    bool failed = reply_failed(&answer, &why);
    if (!failed && set_next(&answer, &record)) {
        struct text fields = record_raw(record);
        failed = fields.length > room;
        why = TEXT("The record is too long for the editor.");
        length = failed ? 0 : fields.length;
        memcpy(text, fields.bytes, length);
    }
    if (!failed) {
        ask = (struct builder){.bytes = request_bytes, .capacity = sizeof request_bytes};
        build_record(&ask, TEXT("OPEN"));
        build_field(&ask, record_part(file, 0, 1, 0));
        build_text(&ask, TEXT(" "));
        build_text(&ask, name);
        build_number(&ask, field_mark, 900);
        build_number(&ask, field_mark, 600);
        answer = module_call(TEXT("DISPLAY"), built(&ask));
        failed = reply_failed(&answer, &why);
    }
    if (failed) {
        reply_error(reply, why);
        module_end();
        return;
    }
    do_resized(&(struct request){.record = set_find(answer, TEXT("WINDOW"))}, reply);
}

// RESIZED: the display module's word that the window, or the size of a character, has
// changed: the window's number, its width and height, a character's width and height.
void do_resized(const struct request *request, struct builder *reply) {
    uint64_t *const sizes[] = {&window, &wide, &high, &cell_wide, &cell_high};
    (void)reply;
    for (uint64_t index = 0; index < sizeof sizes / sizeof *sizes; index++) {
        *sizes[index] = text_number(record_part(request->record, index + 1, 0, 0));
    }
    draw();
}

// KEY: from the display module, while the window has the keyboard.
void do_key(const struct request *request, struct builder *reply) {
    struct text key = record_part(request->record, 2, 0, 0);
    struct text character = record_part(request->record, 3, 0, 0);
    uint64_t rows = cell_high == 0 ? 1 : (high - 2 * margin) / cell_high;
    (void)reply;
    if (!text_same(record_part(request->record, 1, 0, 0), TEXT("DOWN"))) {
        return;
    }
    said.length = 0;
    if (text_same(key, TEXT("LEFT")) || text_same(key, TEXT("BACKSPACE"))) {
        uint64_t end = cursor;
        while (cursor > 0 && continues(--cursor)) {
        }
        if (text_same(key, TEXT("BACKSPACE"))) {
            take(end);
        }
    } else if (text_same(key, TEXT("RIGHT")) || text_same(key, TEXT("DELETE"))) {
        uint64_t end = cursor < length ? cursor + 1 : cursor;
        while (continues(end)) {
            end++;
        }
        if (text_same(key, TEXT("DELETE"))) {
            take(end);
        } else {
            cursor = end;
        }
    } else if (text_same(key, TEXT("UP")) || text_same(key, TEXT("DOWN"))) {
        move_lines(1, text_same(key, TEXT("DOWN")));
    } else if (text_same(key, TEXT("PAGEUP")) || text_same(key, TEXT("PAGEDOWN"))) {
        move_lines(rows > 2 ? rows - 2 : 1, text_same(key, TEXT("PAGEDOWN")));
    } else if (text_same(key, TEXT("HOME"))) {
        cursor = line_start(cursor);
    } else if (text_same(key, TEXT("END"))) {
        cursor = line_end(cursor);
    } else if (text_same(key, TEXT("ENTER"))) {
        put((struct text){&field_mark, 1});
    } else if (text_same(key, TEXT("TAB"))) {
        put((struct text){(const uint8_t *)"    ",
                          tab - characters(line_start(cursor), cursor) % tab});
    } else if (text_same(key, TEXT("F2"))) {
        save();
    } else {
        put(character);
    }
    draw_soon();
}

// POINTER: from the display module, when the pointer does something over the window:
// the window's number, DOWN, UP or MOVE, and where. Pressing puts the cursor there.
void do_pointer(const struct request *request, struct builder *reply) {
    (void)reply;
    if (text_same(record_part(request->record, 2, 0, 0), TEXT("DOWN")) && cell_wide > 0) {
        uint64_t x = text_number(record_part(request->record, 3, 0, 0));
        uint64_t y = text_number(record_part(request->record, 4, 0, 0));
        cursor = along(line_at(top + (y > margin ? y - margin : 0) / cell_high),
                       left + (x > margin ? x - margin : 0) / cell_wide);
        draw();
    }
}

// CLOSED: the user has closed the window. CLOSING: the system is shutting down. Either
// way what was changed is written, and this copy's work is done.
void do_closed(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    save();
    module_end();
}

void do_closing(const struct request *request, struct builder *reply) { do_closed(request, reply); }
