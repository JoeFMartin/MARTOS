// The editor (spec section 10, "The editor"): shows one record of a file in a window,
// a field to a line, and changes it as the user types. EDIT SOURCE CLOCK/CLOCK.C opens
// that record; a record the file does not have yet starts empty. EDIT NOTES 3 TEXT
// opens one field of a record, a value to a line, and leaves the record's other fields
// as they are. F2 writes the record, and so does closing the window: UNDO at the
// terminal takes a write back.
//
// Holding Shift while the cursor moves selects; Control with C copies what is
// selected, with X takes it out as well, with V puts in what was copied, with A
// selects everything, with Z takes back the last change, with S writes, with F asks
// what to find (F3 finds it again), and with G asks which line to go to. Control with
// the left and right keys moves a word at a time, with Home and End to the start and
// the end of it all, and with Backspace takes out the word before the cursor. The
// pointer's wheel moves three lines a notch. A new line begins as far in as the one
// before it.
//
// A record whose name ends .C or .H is shown as C: its comments, its text in quotes,
// its numbers and the words C keeps for itself each in a colour of their own.
#include "declared.h"

// The record's fields as they are kept: a field mark between one line and the next.
constexpr uint64_t room = 1 << 20;
static uint8_t text[room];
static uint64_t length;
static uint64_t cursor; // where in text the next character typed goes
static uint64_t top;    // the first line shown, counting from 0
static uint64_t left;   // the first column shown
static bool changed;
static bool coloured; // the record is C source, shown in colours

// The field that is being edited, a value to a line, if it is one field and not the
// whole record: its number, or 0.
static uint64_t one_field;
static uint8_t field_name_bytes[64];
static struct text field_name;

// What is selected lies between the cursor and the place the selecting began.
static bool selecting;
static uint64_t anchor;

// A question being asked on the window's last line, and what has been typed in answer;
// and what was last looked for, to find it again.
enum asking { nothing, finding, going };
static enum asking asking;
static uint8_t answer_bytes[64];
static uint64_t answer_length;
static uint8_t sought_bytes[64];
static uint64_t sought_length;

// The changes made, newest last, so that each can be taken back: for one that took
// text out, the text, and after it for every change where it was, how long, and
// whether it put text in. When there is no more room the oldest are all forgotten.
struct change {
    uint64_t at;
    uint64_t length;
    bool put;
};
static uint8_t history[1 << 18];
static uint64_t history_used;
static bool undoing;
static bool typing; // what is being put in was typed: it joins the typing before it

// The file as the request named it (its name and the account that owns it) and the
// record's identifier.
static uint8_t file_bytes[128];
static uint8_t name_bytes[128];
static struct text file, name;

// What the last line of the window says if the record could not be written.
static uint8_t said_bytes[128];
static struct text said;

static uint64_t window, wide, high, cell_wide, cell_high;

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

// Remembers a change. Typing is one change for as long as it goes on in one place
// within one word.
static void remember(bool put, uint64_t at, struct text bytes) {
    struct change last = {};
    struct change this = {.at = at, .length = bytes.length, .put = put};
    uint64_t kept = put ? 0 : bytes.length;
    if (undoing || kept + sizeof this > sizeof history) {
        return;
    }
    if (history_used >= sizeof last) {
        memcpy(&last, history + history_used - sizeof last, sizeof last);
    }
    if (typing && put && last.put && history_used > 0 && last.at + last.length == at &&
        bytes.bytes[0] != ' ' && bytes.bytes[0] != field_mark) {
        last.length += bytes.length;
        memcpy(history + history_used - sizeof last, &last, sizeof last);
        return;
    }
    history_used = history_used + kept + sizeof this > sizeof history ? 0 : history_used;
    memcpy(history + history_used, bytes.bytes, kept);
    memcpy(history + history_used + kept, &this, sizeof this);
    history_used += kept + sizeof this;
}

static void put(struct text bytes) {
    if (length + bytes.length > room || bytes.length == 0) {
        return;
    }
    remember(true, cursor, bytes);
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
    if (end <= cursor) {
        return;
    }
    remember(false, cursor, (struct text){text + cursor, end - cursor});
    for (uint64_t at = end; at < length; at++) {
        text[cursor + at - end] = text[at];
    }
    length -= end - cursor;
    changed = true;
}

// Takes back the last change.
static void undo(void) {
    struct change last = {};
    if (history_used < sizeof last) {
        return;
    }
    memcpy(&last, history + history_used - sizeof last, sizeof last);
    history_used -= sizeof last + (last.put ? 0 : last.length);
    undoing = true;
    cursor = last.at;
    if (last.put) {
        take(last.at + last.length);
    } else {
        put((struct text){history + history_used, last.length});
    }
    undoing = false;
}

static uint64_t selection_start(void) { return selecting && anchor < cursor ? anchor : cursor; }

static uint64_t selection_end(void) { return selecting && anchor > cursor ? anchor : cursor; }

// Takes out what is selected, if anything is.
static void selection_take(void) {
    uint64_t end = selection_end();
    cursor = selection_start();
    selecting = false;
    take(end);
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

// Reads the record as the file has it now. Returns false, with why, if it cannot be
// read; a record the file does not have is its identifier and nothing more.
static bool load(struct text *record, struct text *why) {
    struct builder ask = about_file(TEXT("READ"));
    build_field(&ask, name);
    struct text answer = module_call_own(TEXT("STORAGE"), built(&ask));
    if (reply_failed(&answer, why)) {
        return false;
    }
    if (!set_next(&answer, record)) {
        *record = name;
    }
    return true;
}

// Writes the record, if it has changed. The copy asks in its own name: it runs for
// the account that started it, whoever's key or closing brought it here. If one field
// is being edited, the record is read again first, and written with that field alone
// changed: its lines are its values.
static void save(void) {
    struct text why = {};
    struct text record = {};
    if (!changed) {
        return;
    }
    if (one_field != 0 && !load(&record, &why)) {
        say(why);
        return;
    }
    struct builder ask = about_file(TEXT("WRITE"));
    if (one_field != 0) {
        for (uint64_t at = 0; at < length; at++) {
            text[at] = text[at] == field_mark ? value_mark : text[at];
        }
        build_record(&ask, (struct text){});
        build_changed(&ask, record, one_field, 0, 0, (struct text){text, length});
        for (uint64_t at = 0; at < length; at++) {
            text[at] = text[at] == value_mark ? field_mark : text[at];
        }
    } else {
        build_record(&ask, name);
        build_field(&ask, (struct text){text, length});
    }
    struct text answer = module_call_own(TEXT("STORAGE"), built(&ask));
    changed = reply_failed(&answer, &why);
    say(why);
}

// Copies what is selected to the display module, for pasting here or elsewhere; and
// puts in, in place of what is selected, what was last copied.
static void copy(void) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    if (selection_end() == selection_start()) {
        return;
    }
    build_record(&ask, TEXT("COPY"));
    build_record(&ask, TEXT("TEXT"));
    build_field(&ask, (struct text){text + selection_start(), selection_end() - selection_start()});
    module_call(TEXT("DISPLAY"), built(&ask));
}

static void paste(void) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text why = {};
    build_record(&ask, TEXT("PASTE"));
    struct text answer = module_call(TEXT("DISPLAY"), built(&ask));
    if (!reply_failed(&answer, &why)) {
        selection_take();
        put(record_raw(set_find(answer, TEXT("TEXT"))));
    }
}

// Finds what was last looked for, from after the cursor on and then from the start,
// and selects it.
static void find(void) {
    for (uint64_t tried = 0; sought_length > 0 && tried < length; tried++) {
        uint64_t at = (cursor + 1 + tried) % length;
        if (at + sought_length <= length && text_same((struct text){text + at, sought_length},
                                                      (struct text){sought_bytes, sought_length})) {
            anchor = at;
            cursor = at + sought_length;
            selecting = true;
            return;
        }
    }
    say(TEXT("That is not in the text."));
}

// The question on the last line has been answered.
static void answered(void) {
    struct text answer = {answer_bytes, answer_length};
    if (asking == finding && answer_length > 0) {
        memcpy(sought_bytes, answer_bytes, answer_length);
        sought_length = answer_length;
        find();
    } else if (asking == going && answer_length > 0) {
        uint64_t line = text_number(answer);
        cursor = line_at(line > 0 ? line - 1 : 0);
        selecting = false;
    }
    asking = nothing;
}

static void build_number_at(struct builder *frame, uint64_t column, uint64_t row) {
    build_number(frame, field_mark, parameter_margin + column * cell_wide);
    build_number(frame, field_mark, parameter_margin + row * cell_high);
}

// The kinds of thing a line of C is made of, and the display's colour for each.
enum kind { plain, comment, quoted, numeral, keyword, kinds };
static const char *const colours[] = {"TEXT", "QUIET", "GOOD", "NOTE", "HIGHLIGHT"};

static bool letter(uint8_t byte) {
    return (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || byte == '_';
}

static bool digit(uint8_t byte) { return byte >= '0' && byte <= '9'; }

// Says whether a word is one C keeps for itself, or the name of a type that ends _t.
static bool kept_word(struct text word) {
    static const char *const words[] = {
        "auto",    "bool",   "break",    "case",   "char",     "const",  "constexpr", "continue",
        "default", "do",     "double",   "else",   "enum",     "extern", "false",     "float",
        "for",     "goto",   "if",       "inline", "int",      "long",   "nullptr",   "return",
        "short",   "signed", "sizeof",   "static", "struct",   "switch", "true",      "typedef",
        "typeof",  "union",  "unsigned", "void",   "volatile", "while"};
    for (uint64_t index = 0; index < sizeof words / sizeof *words; index++) {
        uint64_t named = 0;
        while (words[index][named] != 0) {
            named++;
        }
        if (text_same(word, (struct text){(const uint8_t *)words[index], named})) {
            return true;
        }
    }
    return word.length > 2 && word.bytes[word.length - 2] == '_' &&
           word.bytes[word.length - 1] == 't';
}

// Says where the stretch of one kind that begins at a place ends, and what kind it is,
// in a line that begins at line and ends at end. inside says whether a comment begun
// earlier is still open, and is kept up to date.
static uint64_t stretch(uint64_t at, uint64_t line, uint64_t end, bool *inside, enum kind *kind) {
    uint8_t byte = text[at];
    uint8_t next = at + 1 < end ? text[at + 1] : 0;
    uint64_t to = at + 1;
    *kind = plain;
    if (*inside || (byte == '/' && next == '*')) {
        *kind = comment;
        for (to = *inside ? at : at + 2; to + 1 < end && !(text[to] == '*' && text[to + 1] == '/');
             to++) {
        }
        *inside = to + 1 >= end;
        return *inside ? end : to + 2;
    }
    if (byte == '/' && next == '/') {
        *kind = comment;
        return end;
    }
    if (byte == '"' || byte == '\'') {
        *kind = quoted;
        for (; to < end && text[to] != byte; to++) {
            to += text[to] == '\\' ? 1 : 0;
        }
        return to < end ? to + 1 : end;
    }
    if (byte == '#') {
        // A line's first word, after a #, tells the compiler what to do with the line.
        bool first = true;
        for (uint64_t before = line; before < at; before++) {
            first = first && text[before] == ' ';
        }
        if (first) {
            *kind = keyword;
            while (to < end && (letter(text[to]) || text[to] == ' ') &&
                   !(text[to] == ' ' && letter(text[to - 1]))) {
                to++;
            }
            return to;
        }
    }
    if (digit(byte)) {
        *kind = numeral;
        while (to < end && (letter(text[to]) || digit(text[to]) || text[to] == '.')) {
            to++;
        }
        return to;
    }
    if (letter(byte)) {
        while (to < end && (letter(text[to]) || digit(text[to]))) {
            to++;
        }
        *kind = kept_word((struct text){text + at, to - at}) ? keyword : plain;
        return to;
    }
    while (to < end && continues(to)) {
        to++;
    }
    return to;
}

// Adds to a frame one line of the window as text: all in one colour; or, for C, each
// stretch in the colour of its kind, a run of stretches of one kind together. The line
// begins at line, and what the window shows of it lies between from and to.
static void build_line(struct builder *frame, uint64_t row, uint64_t line, uint64_t from,
                       uint64_t to, bool *inside) {
    uint64_t end = line_end(line);
    enum kind run_kind = plain;
    enum kind kind = plain;
    uint64_t run = line;
    for (uint64_t at = line, next = line; at <= end; at = next) {
        // Past the line's end there is no stretch: the last run is shown, and that is all.
        next = at == end ? end + 1 : coloured ? stretch(at, line, end, inside, &kind) : end;
        if (at < end && kind == run_kind) {
            continue;
        }
        // The run so far is shown, as much of it as the window has room for.
        uint64_t first = run > from ? run : from;
        uint64_t last = at < to ? at : to;
        uint64_t named = 0;
        while (colours[run_kind][named] != 0) {
            named++;
        }
        if (first < last) {
            build_record(frame, TEXT("TEXT"));
            build_number_at(frame, characters(from, first), row);
            build_field(frame, (struct text){(const uint8_t *)colours[run_kind], named});
            build_field(frame, (struct text){text + first, last - first});
        }
        run = at;
        run_kind = kind;
    }
}

// Sends the display module everything the window shows: the lines around the cursor,
// the cursor, and a last line saying which record this is and where the cursor stands.
static void draw(void) {
    struct builder frame = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    uint64_t rows = cell_high == 0 ? 0 : (high - 2 * parameter_margin) / cell_high;
    uint64_t columns = cell_wide == 0 ? 0 : (wide - 2 * parameter_margin) / cell_wide;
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
    // What is selected stands on a ground of its own, line by line; where a selection
    // runs on past a line's end, the place after the line shows it.
    uint64_t at = line_at(top);
    for (uint64_t row = 0; selecting && row < rows && (row == 0 || at <= length); row++) {
        uint64_t from = along(at, left);
        uint64_t to = along(from, columns);
        uint64_t first = selection_start() > from ? selection_start() : from;
        uint64_t last = selection_end() < to ? selection_end() : to;
        bool runs_on =
            selection_start() <= to && selection_end() > line_end(at) && to == line_end(at);
        if (first < last || (runs_on && first <= last)) {
            build_record(&frame, TEXT("RECT"));
            build_number_at(&frame, characters(from, first), row);
            build_number(&frame, field_mark,
                         (characters(first, last) + (runs_on ? 1 : 0)) * cell_wide);
            build_number(&frame, field_mark, cell_high);
            build_field(&frame, TEXT("DIM"));
        }
        at = line_end(at) + 1;
    }
    build_record(&frame, TEXT("RECT"));
    build_number_at(&frame, column - left, line - top);
    build_number(&frame, field_mark, cell_wide);
    build_number(&frame, field_mark, cell_high);
    build_field(&frame, TEXT("HIGHLIGHT"));
    // A comment may have been begun above the first line shown, and not ended.
    bool inside = false;
    enum kind kind = plain;
    uint64_t first_shown = line_at(top);
    for (uint64_t line_start_at = 0; coloured && line_start_at < first_shown;
         line_start_at = line_end(line_start_at) + 1) {
        uint64_t end = line_end(line_start_at);
        for (uint64_t place = line_start_at; place < end;) {
            place = stretch(place, line_start_at, end, &inside, &kind);
        }
    }
    at = first_shown;
    for (uint64_t row = 0; row < rows && (row == 0 || at <= length); row++) {
        uint64_t from = along(at, left);
        build_line(&frame, row, at, from, along(from, columns), &inside);
        at = line_end(at) + 1;
    }
    build_record(&frame, TEXT("TEXT"));
    build_number_at(&frame, 0, rows);
    if (asking != nothing) {
        build_field(&frame, TEXT("NOTE"));
        build_field(&frame, asking == finding ? TEXT("Find what? ") : TEXT("Go to which line? "));
        build_text(&frame, (struct text){answer_bytes, answer_length});
        module_call(TEXT("DISPLAY"), built(&frame));
        return;
    }
    build_field(&frame, said.length > 0 ? TEXT("ALERT") : TEXT("QUIET"));
    build_field(&frame, said.length > 0 ? said : name);
    if (said.length == 0) {
        build_text(&frame, field_name.length > 0 ? TEXT(" ") : (struct text){});
        build_text(&frame, field_name);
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
    struct text field = record_part(request->record, clause_names, 1, 0);
    struct text why = {};
    struct text record = {};
    if (record_part(from, 0, 3, 0).length > 0 || from.length > sizeof file_bytes ||
        wanted.length > sizeof name_bytes || field.length > sizeof field_name_bytes) {
        reply_error(reply, TEXT("The editor changes records of files the storage engine keeps."));
        module_end();
        return;
    }
    if (record_part(request->record, clause_records, 2, 0).length > 0) {
        // A word after the record that the file's dictionary does not name is taken
        // for a second record.
        reply_error(reply, TEXT("The editor opens one record, or one field of it that the file's "
                                "dictionary names."));
        module_end();
        return;
    }
    memcpy(file_bytes, from.bytes, from.length);
    memcpy(name_bytes, wanted.bytes, wanted.length);
    memcpy(field_name_bytes, field.bytes, field.length);
    file = (struct text){file_bytes, from.length};
    name = (struct text){name_bytes, wanted.length};
    field_name = (struct text){field_name_bytes, field.length};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    bool failed = false;
    if (field_name.length > 0) {
        // Which field the name is, the file's dictionary says: its record of that name.
        // The dictionary is looked for in the file's own account, then the system's.
        failed = true;
        for (int layer = 0; layer < 2 && failed; layer++) {
            struct text owner = layer == 0 ? record_part(file, 0, 2, 0) : TEXT("SYSTEM");
            ask.length = 0;
            build_record(&ask, TEXT("READ"));
            build_field(&ask, TEXT("DICT."));
            build_text(&ask, record_part(file, 0, 1, 0));
            build_part(&ask, owner.length > 0 ? value_mark : 0, owner);
            build_field(&ask, field_name);
            answer = module_call_own(TEXT("STORAGE"), built(&ask));
            failed = reply_failed(&answer, &why) || !set_next(&answer, &record);
        }
        one_field = failed ? 0 : text_number(record_part(record, 1, 0, 0));
        failed = failed || one_field == 0;
        why = failed ? TEXT("The file's dictionary has no such name for a field.") : why;
    }
    coloured = field_name.length == 0 && name.length > 2 && name.bytes[name.length - 2] == '.' &&
               ((name.bytes[name.length - 1] | 0x20) == 'c' ||
                (name.bytes[name.length - 1] | 0x20) == 'h');
    if (!failed && load(&record, &why)) {
        struct text fields =
            one_field != 0 ? record_part(record, one_field, 0, 0) : record_raw(record);
        failed = fields.length > room;
        why = TEXT("The record is too long for the editor.");
        length = failed ? 0 : fields.length;
        for (uint64_t at = 0; at < length; at++) {
            text[at] =
                one_field != 0 && fields.bytes[at] == value_mark ? field_mark : fields.bytes[at];
        }
    } else {
        failed = true;
    }
    if (!failed) {
        ask = (struct builder){.bytes = request_bytes, .capacity = sizeof request_bytes};
        build_record(&ask, TEXT("OPEN"));
        build_field(&ask, record_part(file, 0, 1, 0));
        build_text(&ask, TEXT(" "));
        build_text(&ask, name);
        build_text(&ask, field_name.length > 0 ? TEXT(" ") : (struct text){});
        build_text(&ask, field_name);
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

// Says whether a key came with one of CONTROL, SHIFT and ALT held: field 5 of KEY.
static bool held_with(const struct request *request, struct text which) {
    return field_has(record_part(request->record, 5, 0, 0), which);
}

// KEY: from the display module, while the window has the keyboard: DOWN or UP, the
// key's name, the character it makes, and in field 5 which of CONTROL, SHIFT and ALT
// are held.
void do_key(const struct request *request, struct builder *reply) {
    static const char *const moving[] = {"LEFT",   "RIGHT",    "UP",   "DOWN",
                                         "PAGEUP", "PAGEDOWN", "HOME", "END"};
    struct text key = record_part(request->record, 2, 0, 0);
    struct text character = record_part(request->record, 3, 0, 0);
    uint64_t rows = cell_high == 0 ? 1 : (high - 2 * parameter_margin) / cell_high;
    bool moves = false;
    (void)reply;
    if (!text_same(record_part(request->record, 1, 0, 0), TEXT("DOWN"))) {
        return;
    }
    said.length = 0;
    if (asking != nothing) {
        // A question is being answered on the last line.
        if (text_same(key, TEXT("ENTER"))) {
            answered();
        } else if (text_same(key, TEXT("BACKSPACE"))) {
            answer_length -= answer_length > 0 ? 1 : 0;
        } else if (character.length == 1 && answer_length < sizeof answer_bytes) {
            answer_bytes[answer_length++] = character.bytes[0];
        }
        draw_soon();
        return;
    }
    bool control = held_with(request, TEXT("CONTROL"));
    if (control && key.length == 1) {
        if (text_same(key, TEXT("C")) || text_same(key, TEXT("X"))) {
            copy();
            if (text_same(key, TEXT("X"))) {
                selection_take();
            }
        } else if (text_same(key, TEXT("V"))) {
            paste();
        } else if (text_same(key, TEXT("A"))) {
            anchor = 0;
            cursor = length;
            selecting = true;
        } else if (text_same(key, TEXT("Z"))) {
            selecting = false;
            undo();
        } else if (text_same(key, TEXT("S"))) {
            save();
        } else if (text_same(key, TEXT("F")) || text_same(key, TEXT("G"))) {
            asking = text_same(key, TEXT("F")) ? finding : going;
            answer_length = 0;
        }
        draw_soon();
        return;
    }
    for (uint64_t index = 0; index < sizeof moving / sizeof *moving; index++) {
        uint64_t named = 0;
        while (moving[index][named] != 0) {
            named++;
        }
        moves = moves || text_same(key, (struct text){(const uint8_t *)moving[index], named});
    }
    if (moves) {
        // With Shift the cursor's moving selects, from where it was when that began.
        bool shift = held_with(request, TEXT("SHIFT"));
        anchor = shift && !selecting ? cursor : anchor;
        selecting = shift;
    }
    if (control && (text_same(key, TEXT("LEFT")) || text_same(key, TEXT("RIGHT")))) {
        cursor = text_word((struct text){text, length}, cursor, text_same(key, TEXT("RIGHT")));
    } else if (text_same(key, TEXT("LEFT"))) {
        while (cursor > 0 && continues(--cursor)) {
        }
    } else if (text_same(key, TEXT("RIGHT"))) {
        cursor += cursor < length ? 1 : 0;
        while (continues(cursor)) {
            cursor++;
        }
    } else if (text_same(key, TEXT("BACKSPACE")) || text_same(key, TEXT("DELETE"))) {
        if (selecting && selection_end() > selection_start()) {
            selection_take();
        } else if (text_same(key, TEXT("BACKSPACE"))) {
            uint64_t end = cursor;
            while (cursor > 0 && continues(--cursor)) {
            }
            cursor = control ? text_word((struct text){text, length}, end, false) : cursor;
            take(end);
        } else {
            uint64_t end = cursor < length ? cursor + 1 : cursor;
            while (continues(end)) {
                end++;
            }
            take(end);
        }
        selecting = false;
    } else if (text_same(key, TEXT("UP")) || text_same(key, TEXT("DOWN"))) {
        move_lines(1, text_same(key, TEXT("DOWN")));
    } else if (text_same(key, TEXT("PAGEUP")) || text_same(key, TEXT("PAGEDOWN"))) {
        move_lines(rows > 2 ? rows - 2 : 1, text_same(key, TEXT("PAGEDOWN")));
    } else if (text_same(key, TEXT("HOME"))) {
        cursor = control ? 0 : line_start(cursor);
    } else if (text_same(key, TEXT("END"))) {
        cursor = control ? length : line_end(cursor);
    } else if (text_same(key, TEXT("F2"))) {
        save();
    } else if (text_same(key, TEXT("F3"))) {
        find();
    } else if (text_same(key, TEXT("ENTER")) || text_same(key, TEXT("TAB")) ||
               character.length > 0) {
        // What is typed takes the place of what is selected.
        if (selecting) {
            selection_take();
        }
        if (text_same(key, TEXT("ENTER"))) {
            // The new line begins as far in as this one does.
            uint8_t begun[65];
            uint64_t spaces = 0;
            begun[0] = field_mark;
            for (uint64_t at = line_start(cursor); at < cursor && text[at] == ' ' && spaces < 64;
                 at++) {
                begun[1 + spaces++] = ' ';
            }
            put((struct text){begun, 1 + spaces});
        } else if (text_same(key, TEXT("TAB"))) {
            put((struct text){(const uint8_t *)"    ",
                              parameter_tab -
                                  characters(line_start(cursor), cursor) % parameter_tab});
        } else {
            typing = true;
            put(character);
            typing = false;
        }
    }
    draw_soon();
}

// POINTER: from the display module, when the pointer does something over the window:
// the window's number, DOWN, UP, MOVE or WHEEL, and where. Pressing puts the cursor
// there. The wheel, whose turn is field 5 in lines (below 0 towards the user), moves
// the cursor that far, and the lines shown with it.
void do_pointer(const struct request *request, struct builder *reply) {
    struct text turned = record_part(request->record, 5, 0, 0);
    bool towards = turned.length > 0 && turned.bytes[0] == '-';
    (void)reply;
    if (text_same(record_part(request->record, 2, 0, 0), TEXT("WHEEL"))) {
        move_lines(text_number((struct text){turned.bytes + (towards ? 1 : 0),
                                             turned.length - (towards ? 1 : 0)}),
                   towards);
        selecting = false;
        draw_soon();
    }
    if (text_same(record_part(request->record, 2, 0, 0), TEXT("DOWN")) && cell_wide > 0) {
        uint64_t x = text_number(record_part(request->record, 3, 0, 0));
        uint64_t y = text_number(record_part(request->record, 4, 0, 0));
        cursor = along(line_at(top + (y > parameter_margin ? y - parameter_margin : 0) / cell_high),
                       left + (x > parameter_margin ? x - parameter_margin : 0) / cell_wide);
        selecting = false;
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
