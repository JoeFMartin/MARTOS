// The terminal (spec section 7, "The terminal", and section 12, "Terminal formatting"):
// one input line, with the replies above it. It draws through the display module like
// any program, and gives each sentence typed to the shared reader. How a line looks
// is decided here, from what kind of line it is: no module sends colours.
#include "declared.h"

// The lines shown above the input line, oldest first, in a ring.
constexpr uint64_t most_lines = 512;
constexpr uint64_t line_room = 256;
enum tone { plain, typed, wrong, heading, question };
static struct {
    uint8_t bytes[line_room];
    uint64_t length;
    enum tone tone;
} lines[most_lines];
static uint64_t line_count; // how many lines have ever been added
static uint64_t back;       // how many lines back from the newest the view has been moved

static uint8_t input[1024];
static uint64_t input_length;
static uint64_t cursor; // where in it the next character typed goes

// A question the reader asked. The next line typed answers it: it is put into what is
// held here, at the place marked, and the whole read again; or, if the question was
// whether to go ahead, a yes sends what is held here again as confirmed. A line with
// nothing typed leaves the question, and what it was about, undone.
static uint8_t held[2048];
static uint64_t held_length;
static uint64_t held_at; // where in it the answer goes
static bool asked;
static bool confirming;
static bool as_text;      // the answer is a piece of text: never a sentence, and it may be empty
static bool for_password; // the question is an account's password; held is the account

// The account the terminal is working in, shown before the input line.
static uint8_t account[32];
static uint64_t account_length;

// Earlier sentences, to bring back with the up and down keys.
constexpr uint64_t most_earlier = 64;
static uint8_t earlier[most_earlier][sizeof input];
static uint64_t earlier_lengths[most_earlier];
static uint64_t earlier_count;
static uint64_t recalled; // how far back the line now shown is; 0 is the line being typed
// What had been typed when earlier sentences began to be looked through: only those
// that begin so are brought back.
static uint8_t sought[sizeof input];
static uint64_t sought_length;

// The window, as the display module made it.
static uint64_t window, wide, high, cell_wide, cell_high;
constexpr uint64_t kept_lines = 2; // the input line and the line above it, for alerts

static uint8_t request_bytes[1 << 18];

// How many characters across the window has room for.
static uint64_t across(void) {
    uint64_t columns = cell_wide == 0 ? 80 : (wide - 2 * parameter_margin) / cell_wide;
    return columns < line_room ? columns : line_room;
}

// Adds a line above the input line, wrapped to the window's width.
static void say(struct text text, enum tone tone) {
    uint64_t columns = across();
    back = 0; // something new is to be seen
    do {
        uint64_t part = text.length < columns ? text.length : columns;
        uint64_t place = line_count++ % most_lines;
        memcpy(lines[place].bytes, text.bytes, part);
        lines[place].length = part;
        lines[place].tone = tone;
        text.bytes += part;
        text.length -= part;
    } while (text.length > 0);
}

// How many characters wide some text is: every byte but those that carry a character on.
static uint64_t columns_of(struct text text) {
    uint64_t count = 0;
    for (uint64_t at = 0; at < text.length; at++) {
        count += (text.bytes[at] & 0xc0) != 0x80 ? 1 : 0;
    }
    return count;
}

// The rows of text the window holds, counted from the top. The last is the input line,
// which stands a margin above the window's bottom edge whatever the window's height.
static uint64_t rows;

static void build_place(struct builder *frame, uint64_t column, uint64_t row) {
    build_number(frame, field_mark, parameter_margin + column * cell_wide);
    build_number(frame, field_mark, high - parameter_margin - (rows - row) * cell_high);
}

static void build_text_at(struct builder *frame, uint64_t column, uint64_t row, struct text colour,
                          struct text text) {
    build_record(frame, TEXT("TEXT"));
    build_place(frame, column, row);
    build_field(frame, colour);
    build_field(frame, text);
}

static void build_block(struct builder *frame, uint64_t column, uint64_t row, uint64_t columns,
                        struct text colour) {
    build_record(frame, TEXT("RECT"));
    build_place(frame, column, row);
    build_number(frame, field_mark, columns * cell_wide);
    build_number(frame, field_mark, cell_high);
    build_field(frame, colour);
}

// What kind of word each word of the line being typed is, as the shared reader said
// when it was last asked: values, a kind each. It is asked when the line has changed.
static uint8_t kinds_bytes[1024];
static struct text kinds;
static uint8_t kinds_line[sizeof input];
static uint64_t kinds_length = UINT64_MAX;

static void learn_kinds(void) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text why = {};
    if (kinds_length == input_length &&
        text_same((struct text){kinds_line, kinds_length}, (struct text){input, input_length})) {
        return;
    }
    kinds_length = input_length;
    memcpy(kinds_line, input, input_length);
    build_record(&ask, TEXT("WORDS"));
    build_field(&ask, (struct text){input, input_length});
    struct text answer = module_call(TEXT("READER"), built(&ask));
    struct text found = reply_failed(&answer, &why)
                            ? (struct text){}
                            : record_part(set_find(answer, TEXT("WORDS")), 1, 0, 0);
    kinds = (struct text){kinds_bytes, found.length <= sizeof kinds_bytes ? found.length : 0};
    memcpy(kinds_bytes, found.bytes, kinds.length);
}

// Sends the display module everything the terminal shows. The colours are the
// display's, by name, so that a change of its parameters changes the terminal's look.
static void draw(void) {
    static const struct text colours[] = {
        [plain] = {(const uint8_t *)"TEXT", 4},    [typed] = {(const uint8_t *)"HIGHLIGHT", 9},
        [wrong] = {(const uint8_t *)"ALERT", 5},   [heading] = {(const uint8_t *)"QUIET", 5},
        [question] = {(const uint8_t *)"NOTE", 4},
    };
    struct builder frame = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    rows = cell_high == 0 || high < 2 * parameter_margin
               ? 0
               : (high - 2 * parameter_margin) / cell_high;
    if (rows <= kept_lines) {
        return;
    }
    bool plainly = asked || for_password; // an answer is not a sentence: it is not read as one
    if (!plainly) {
        learn_kinds(); // before the frame is begun: the request is written in the same place
    }
    uint64_t held_lines = line_count < most_lines ? line_count : most_lines;
    uint64_t shown = rows - kept_lines;
    shown = shown < held_lines ? shown : held_lines;
    back = back < held_lines - shown ? back : held_lines - shown;
    build_record(&frame, TEXT("FRAME"));
    build_number(&frame, field_mark, window);
    for (uint64_t row = 0; row < shown; row++) {
        uint64_t place = (line_count - back - shown + row) % most_lines;
        struct text line = {lines[place].bytes, lines[place].length};
        // Lines sit just above the kept lines, so a short history starts low on the screen.
        uint64_t at = rows - kept_lines - shown + row;
        uint64_t mark = 0;
        while (lines[place].tone == typed && mark < line.length && line.bytes[mark] != ' ') {
            mark++;
        }
        if (lines[place].tone == typed && mark < line.length) {
            // A sentence that was typed: the account it was typed in is shown quietly.
            build_text_at(&frame, 0, at, colours[heading], (struct text){line.bytes, mark});
            build_text_at(&frame, mark + 1, at, colours[typed],
                          (struct text){line.bytes + mark + 1, line.length - mark - 1});
        } else {
            build_text_at(&frame, 0, at, colours[lines[place].tone], line);
        }
    }
    if (back > 0) {
        // The view has been moved back: say so, where the alert line is.
        uint8_t bytes[64];
        struct builder told = {.bytes = bytes, .capacity = sizeof bytes};
        build_record(&told, (struct text){});
        build_number(&told, 0, back);
        build_text(&told, back == 1 ? TEXT(" line further down") : TEXT(" lines further down"));
        build_text_at(&frame, 0, rows - 2, colours[heading],
                      (struct text){bytes + 4, told.length - 4});
    }
    // The input line: the account on a block of colour, and what has been typed, each
    // word in the colour of its kind. A password is shown only as stars.
    static uint8_t stars[sizeof input];
    memset(stars, '*', sizeof stars);
    uint64_t before = account_length + 3;
    build_block(&frame, 0, rows - 1, account_length + 2, colours[asked ? question : typed]);
    build_text_at(&frame, 1, rows - 1, TEXT("BACKGROUND"), (struct text){account, account_length});
    struct text text = {for_password ? stars : input, input_length};
    uint64_t column = before;
    for (uint64_t at = 0, word = 0; at < text.length;) {
        // A word as the reader takes one: up to a space, or text in quotes.
        uint64_t start = at;
        bool quoted = text.bytes[at] == '"';
        for (at += quoted ? 1 : 0; at < text.length && text.bytes[at] != (quoted ? '"' : ' ');
             at++) {
        }
        at += quoted && at < text.length ? 1 : 0;
        struct text part = {text.bytes + start, at - start};
        if (part.length > 0) {
            struct text kind = plainly ? (struct text){} : record_part(kinds, 0, ++word, 0);
            bool runs = text_same(kind, TEXT("VERB")) || text_same(kind, TEXT("SENTENCE")) ||
                        text_same(kind, TEXT("SYNONYM"));
            struct text colour = plainly     ? colours[plain]
                                 : word == 1 ? runs ? TEXT("GOOD") : colours[wrong]
                                 : text_same(kind, TEXT("FILE"))   ? colours[typed]
                                 : text_same(kind, TEXT("QUOTED")) ? colours[question]
                                 : kind.length > 0                 ? colours[heading]
                                                                   : colours[plain];
            build_text_at(&frame, column, rows - 1, colour, part);
            column += columns_of(part);
        }
        for (; at < text.length && text.bytes[at] == ' '; at++) {
            column++;
        }
    }
    // Where the next character goes: a thin bar, which hides nothing under it.
    build_record(&frame, TEXT("RECT"));
    build_place(&frame, before + columns_of((struct text){text.bytes, cursor}), rows - 1);
    build_number(&frame, field_mark, 2);
    build_number(&frame, field_mark, cell_high);
    build_field(&frame, colours[plain]);
    module_call(TEXT("DISPLAY"), built(&frame));
}

// Asks the accounts module which account the terminal is working in.
static void learn_account(void) {
    struct builder who = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text status = {};
    build_record(&who, TEXT("WHO"));
    struct text reply = module_call(TEXT("ACCOUNTS"), built(&who));
    set_next(&reply, &status);
    struct text name = record_part(status, 1, 0, 0);
    if (!text_same(record_part(status, 0, 0, 0), TEXT("OK"))) {
        say(name, wrong); // why the account could not be learnt
        return;
    }
    account_length = name.length < sizeof account ? name.length : 0;
    memcpy(account, name.bytes, account_length);
}

// ENTER (spec section 2, "Entering an account"): asks the accounts module to move the
// terminal to an account. If it asks for the password, the next line typed is taken
// as the password: shown as stars, and not kept among the earlier sentences.
static void enter_account(struct text name, struct text password) {
    static uint8_t bytes[sizeof held + sizeof input + 64];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text status = {};
    build_record(&ask, TEXT("ENTER"));
    build_field(&ask, name);
    build_field(&ask, password);
    struct text reply = module_call(TEXT("ACCOUNTS"), built(&ask));
    set_next(&reply, &status);
    struct text kind = record_part(status, 0, 0, 0);
    if (text_same(kind, TEXT("ASK"))) {
        asked = for_password = true;
        held_length = name.length < sizeof held ? name.length : 0;
        memcpy(held, name.bytes, held_length);
        say(record_part(status, 1, 0, 0), plain);
    } else if (text_same(kind, TEXT("OK"))) {
        learn_account();
    } else {
        say(record_part(status, 1, 0, 0), wrong);
    }
}

// Gives a line to the shared reader and shows what comes back. A line made by putting
// an answer into a sentence comes with the answer alone, in case it is a new sentence.
static void read(struct text line, bool confirmed, struct text alone) {
    static uint8_t bytes[sizeof held + 2 * sizeof input + 64];
    struct builder sentence = {.bytes = bytes, .capacity = sizeof bytes};
    struct text status = {};
    struct text record = {};
    build_record(&sentence, TEXT("SENTENCE"));
    build_field(&sentence, line);
    build_field(&sentence, confirmed ? TEXT("CONFIRMED") : (struct text){});
    build_field(&sentence, alone);
    build_number(&sentence, field_mark, across());
    struct text reply = module_call(TEXT("READER"), built(&sentence));
    set_next(&reply, &status);
    struct text kind = record_part(status, 0, 0, 0);
    struct text message = record_part(status, 1, 0, 0);
    asked = text_same(kind, TEXT("ASK"));
    if (asked) {
        struct text before = record_part(status, 2, 0, 0);
        struct text after = record_part(status, 4, 0, 0);
        bool fits = before.length + after.length < sizeof held;
        held_at = fits ? before.length : 0;
        held_length = fits ? before.length + after.length : 0;
        memcpy(held, before.bytes, held_at);
        memcpy(held + held_at, after.bytes, held_length - held_at);
        confirming = text_same(record_part(status, 3, 0, 0), TEXT("CONFIRM"));
        as_text = text_same(record_part(status, 3, 0, 0), TEXT("TEXT"));
    }
    if (message.length > 0) {
        say(message, text_same(kind, TEXT("ERROR")) ? wrong : asked ? question : plain);
    }
    if (text_same(kind, TEXT("DO"))) {
        // A verb of the terminal's own, handed back by the reader: the request follows.
        set_next(&reply, &record);
        if (text_same(record_part(record, 0, 0, 0), TEXT("ENTER"))) {
            static uint8_t name[32];
            struct text wanted = record_part(record, clause_records, 1, 0);
            wanted.length = wanted.length < sizeof name ? wanted.length : sizeof name;
            memcpy(name, wanted.bytes, wanted.length);
            enter_account((struct text){name, wanted.length}, (struct text){});
        }
        return;
    }
    // The lines to show. A line may say in its field 1 what kind of line it is.
    while (set_next(&reply, &record)) {
        say(record_part(record, 0, 0, 0),
            text_same(record_part(record, 1, 0, 0), TEXT("HEADING")) ? heading : plain);
    }
}

// The line typed is complete: show it, and act on it.
static void enter(void) {
    static uint8_t bytes[sizeof held + sizeof input];
    struct builder line = {.bytes = bytes, .capacity = sizeof bytes};
    struct text typed_line = {input, input_length};
    bool was_asked = asked;
    bool was_password = for_password;
    build_record(&line, (struct text){account, account_length});
    build_text(&line, asked ? TEXT("? ") : TEXT("> "));
    build_text(&line, was_password ? TEXT("********") : typed_line);
    say((struct text){line.bytes + 4, line.length - 4}, typed);
    asked = for_password = false;
    if (was_password) {
        static uint8_t name[32];
        memcpy(name, held, held_length < sizeof name ? held_length : 0);
        enter_account((struct text){name, held_length < sizeof name ? held_length : 0}, typed_line);
    } else if (was_asked) {
        bool yes = input_length > 0 && (input[0] == 'y' || input[0] == 'Y');
        if (confirming ? !yes : input_length == 0 && !as_text) {
            say(TEXT("Nothing was done."), plain);
        } else if (confirming) {
            read((struct text){held, held_length}, true, (struct text){});
        } else {
            // A piece of text goes between quotes, so has none of its own; and an empty
            // one goes as a space, to be told from none at all.
            for (uint64_t at = 0; as_text && at < input_length; at++) {
                input[at] = input[at] == '"' ? '\'' : input[at];
            }
            line.length = 0;
            build_record(&line, (struct text){held, held_at});
            build_text(&line, as_text && input_length == 0 ? TEXT(" ") : typed_line);
            build_text(&line, (struct text){held + held_at, held_length - held_at});
            read((struct text){line.bytes + 4, line.length - 4}, false,
                 as_text ? (struct text){} : typed_line);
        }
    } else if (input_length > 0) {
        memcpy(earlier[earlier_count % most_earlier], input, input_length);
        earlier_lengths[earlier_count++ % most_earlier] = input_length;
        read(typed_line, false, (struct text){});
    }
    input_length = 0;
    cursor = 0;
    recalled = 0;
}

// BEGIN: the manager's request once the terminal is running. Opens its window, which
// the display module makes the whole screen.
void do_begin(const struct request *request, struct builder *reply) {
    struct builder open = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text why = {};
    (void)request;
    // The whole screen, where the terminal is the ground (the display's parameter
    // GROUND); under a desktop, a window of this size.
    build_record(&open, TEXT("OPEN"));
    build_field(&open, TEXT("Terminal"));
    build_number(&open, field_mark, 920);
    build_number(&open, field_mark, 560);
    build_number(&open, field_mark, kept_lines);
    build_number(&open, field_mark, parameter_margin);
    struct text answer = module_call(TEXT("DISPLAY"), built(&open));
    if (reply_failed(&answer, &why)) {
        reply_error(reply, why);
        return;
    }
    struct text made = set_find(answer, TEXT("WINDOW"));
    window = text_number(record_part(made, 1, 0, 0));
    wide = text_number(record_part(made, 2, 0, 0));
    high = text_number(record_part(made, 3, 0, 0));
    cell_wide = text_number(record_part(made, 4, 0, 0));
    cell_high = text_number(record_part(made, 5, 0, 0));
    learn_account();
    draw();
}

// Puts text into the line where the cursor is, and takes a stretch of the line out.
static void put_in(struct text text) {
    if (input_length + text.length > sizeof input) {
        return;
    }
    for (uint64_t at = input_length; at > cursor; at--) {
        input[at - 1 + text.length] = input[at - 1];
    }
    memcpy(input + cursor, text.bytes, text.length);
    input_length += text.length;
    cursor += text.length;
}

static void take_out(uint64_t from, uint64_t to) {
    for (uint64_t at = to; at < input_length; at++) {
        input[from + at - to] = input[at];
    }
    input_length -= to - from;
    cursor = from;
}

// Where the character before a place in the line begins, and the one after it ends: a
// character may be several bytes, all but the first of which carry it on.
static uint64_t before_place(uint64_t at) {
    while (at > 0 && (input[--at] & 0xc0) == 0x80) {
    }
    return at;
}

static uint64_t after_place(uint64_t at) {
    at += at < input_length ? 1 : 0;
    while (at < input_length && (input[at] & 0xc0) == 0x80) {
        at++;
    }
    return at;
}

// Finishes the word that ends at the cursor, from the words the shared reader knows
// that begin so. If there is one, it is put in whole; if there are several, as much as
// they all share is put in and they are shown, for more of the word to be typed.
static void complete(void) {
    static uint8_t list[2048];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder shown = {.bytes = list, .capacity = sizeof list};
    struct text why = {};
    uint64_t start = cursor;
    while (start > 0 && input[start - 1] != ' ') {
        start--;
    }
    if (start == cursor) {
        return;
    }
    build_record(&ask, TEXT("COMPLETE"));
    build_field(&ask, (struct text){input + start, cursor - start});
    struct text answer = module_call(TEXT("READER"), built(&ask));
    struct text words = reply_failed(&answer, &why)
                            ? (struct text){}
                            : record_part(set_find(answer, TEXT("WORDS")), 1, 0, 0);
    struct text first = record_part(words, 0, 1, 0);
    uint64_t shared = first.length;
    uint64_t count = 0;
    build_record(&shown, (struct text){});
    for (struct text word = first; word.length > 0; word = record_part(words, 0, count + 1, 0)) {
        uint64_t same = 0;
        while (same < shared && same < word.length && word.bytes[same] == first.bytes[same]) {
            same++;
        }
        shared = same;
        build_text(&shown, count > 0 ? TEXT("  ") : (struct text){});
        build_text(&shown, word);
        count++;
    }
    if (count == 0 || shared < cursor - start) {
        return;
    }
    // The word is finished in small letters if it was being typed in them.
    bool small = input[cursor - 1] >= 'a' && input[cursor - 1] <= 'z';
    uint8_t rest[64];
    uint64_t length = shared - (cursor - start) < sizeof rest ? shared - (cursor - start) : 0;
    for (uint64_t at = 0; at < length; at++) {
        uint8_t byte = first.bytes[cursor - start + at];
        rest[at] = small && byte >= 'A' && byte <= 'Z' ? byte + 32 : byte;
    }
    put_in((struct text){rest, length});
    if (count == 1) {
        put_in(TEXT(" "));
    } else {
        say((struct text){list + 4, shown.length - 4}, heading);
    }
}

// Brings back an earlier sentence: the next one back, or forward, that begins as the
// line did when the looking began.
static void recall(bool older) {
    uint64_t most = earlier_count < most_earlier ? earlier_count : most_earlier;
    if (recalled == 0) {
        memcpy(sought, input, input_length);
        sought_length = input_length;
    }
    if (!older && recalled == 0) {
        return;
    }
    for (uint64_t next = older ? recalled + 1 : recalled - 1; next <= most;
         next = older ? next + 1 : next - 1) {
        uint64_t place = (earlier_count - next) % most_earlier;
        struct text began = {sought, sought_length};
        // Back at the line being typed, it is as it was when the looking began.
        if (next == 0 || (earlier_lengths[place] >= sought_length &&
                          text_same((struct text){earlier[place], sought_length}, began))) {
            recalled = next;
            input_length = next == 0 ? sought_length : earlier_lengths[place];
            memcpy(input, next == 0 ? sought : earlier[place], input_length);
            cursor = input_length;
            return;
        }
    }
}

// Copies to the display module what the user most likely wants: the line being typed,
// if anything is typed; else what the last sentence said, a line to a line.
static void copy(void) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    uint64_t held_lines = line_count < most_lines ? line_count : most_lines;
    uint64_t said_lines = 0;
    while (said_lines < held_lines &&
           lines[(line_count - said_lines - 1) % most_lines].tone != typed) {
        said_lines++;
    }
    build_record(&ask, TEXT("COPY"));
    build_record(&ask, TEXT("TEXT"));
    build_field(&ask, (struct text){input, input_length});
    for (uint64_t index = 0; input_length == 0 && index < said_lines; index++) {
        uint64_t place = (line_count - said_lines + index) % most_lines;
        build_part(&ask, index > 0 ? field_mark : 0,
                   (struct text){lines[place].bytes, lines[place].length});
    }
    module_call(TEXT("DISPLAY"), built(&ask));
}

// Puts what was last copied into the line: its lines one after another, a space between.
static void paste(void) {
    static uint8_t bytes[sizeof input];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text why = {};
    build_record(&ask, TEXT("PASTE"));
    struct text answer = module_call(TEXT("DISPLAY"), built(&ask));
    struct text text =
        reply_failed(&answer, &why) ? (struct text){} : record_raw(set_find(answer, TEXT("TEXT")));
    text.length = text.length < sizeof bytes ? text.length : sizeof bytes;
    for (uint64_t at = 0; at < text.length; at++) {
        bytes[at] = text.bytes[at] == field_mark ? ' ' : text.bytes[at];
    }
    put_in((struct text){bytes, text.length});
}

// Says whether a key came with one of CONTROL, SHIFT and ALT held: field 5 of KEY.
static bool held_with(const struct request *request, struct text which) {
    return field_has(record_part(request->record, 5, 0, 0), which);
}

// KEY: a key, passed on by the display module. Field 1 is DOWN or UP, field 2 the
// key's name, field 3 the character it makes, if any, and field 5 which of CONTROL,
// SHIFT and ALT are held. The arrow keys, Home and End move within the line, and up
// and down through earlier sentences; Tab finishes a word; Page Up and Page Down move
// through earlier lines; Control with C copies and with V pastes.
void do_key(const struct request *request, struct builder *reply) {
    struct text key = record_part(request->record, 2, 0, 0);
    struct text character = record_part(request->record, 3, 0, 0);
    (void)reply;
    if (!text_same(record_part(request->record, 1, 0, 0), TEXT("DOWN"))) {
        return;
    }
    if (held_with(request, TEXT("CONTROL"))) {
        if (text_same(key, TEXT("C")) && asked && !for_password) {
            // A question is given up.
            asked = false;
            input_length = 0;
            cursor = 0;
            say(TEXT("Nothing was done."), plain);
        } else if (text_same(key, TEXT("C"))) {
            copy();
        } else if (text_same(key, TEXT("V")) && !for_password) {
            recalled = 0;
            paste();
        } else if (text_same(key, TEXT("LEFT")) || text_same(key, TEXT("RIGHT"))) {
            // A word at a time.
            cursor = text_word((struct text){input, input_length}, cursor,
                               text_same(key, TEXT("RIGHT")));
        } else if (text_same(key, TEXT("BACKSPACE"))) {
            recalled = 0;
            take_out(text_word((struct text){input, input_length}, cursor, false), cursor);
        } else if (text_same(key, TEXT("HOME")) || text_same(key, TEXT("END"))) {
            // To the oldest line kept, and back to the newest; draw keeps the view
            // within the lines there are.
            back = text_same(key, TEXT("HOME")) ? most_lines : 0;
        }
        draw();
        return;
    }
    if (text_same(key, TEXT("UP")) || text_same(key, TEXT("DOWN"))) {
        recall(text_same(key, TEXT("UP")));
        draw();
        return;
    }
    if (text_same(key, TEXT("PAGEUP")) || text_same(key, TEXT("PAGEDOWN"))) {
        // Earlier lines are looked back through, most of a screen at a time; draw keeps
        // the view within the lines there are.
        uint64_t step = rows > kept_lines + 2 ? rows - kept_lines - 2 : 1;
        back = text_same(key, TEXT("PAGEUP")) ? back + step : back > step ? back - step : 0;
        draw();
        return;
    }
    if (text_same(key, TEXT("LEFT"))) {
        cursor = before_place(cursor);
    } else if (text_same(key, TEXT("RIGHT"))) {
        cursor = after_place(cursor);
    } else if (text_same(key, TEXT("HOME"))) {
        cursor = 0;
    } else if (text_same(key, TEXT("END"))) {
        cursor = input_length;
    } else {
        recalled = 0; // the line is being changed: it is the line being typed now
        if (text_same(key, TEXT("ENTER"))) {
            enter();
        } else if (text_same(key, TEXT("BACKSPACE"))) {
            take_out(before_place(cursor), cursor);
        } else if (text_same(key, TEXT("DELETE"))) {
            take_out(cursor, after_place(cursor));
        } else if (text_same(key, TEXT("TAB"))) {
            if (!asked && !for_password) {
                complete();
            }
        } else if (character.length > 0) {
            put_in(character);
        }
    }
    draw();
}

// POINTER: from the display module, when the pointer does something over the terminal.
// Only the wheel means anything here: it moves the view three lines a notch, back
// through earlier lines when turned away from the user.
void do_pointer(const struct request *request, struct builder *reply) {
    struct text turned = record_part(request->record, 5, 0, 0);
    bool towards = turned.length > 0 && turned.bytes[0] == '-';
    uint64_t lines_moved = text_number(
        (struct text){turned.bytes + (towards ? 1 : 0), turned.length - (towards ? 1 : 0)});
    (void)reply;
    if (text_same(request->module, TEXT("DISPLAY")) &&
        text_same(record_part(request->record, 2, 0, 0), TEXT("WHEEL"))) {
        back = towards ? (back > lines_moved ? back - lines_moved : 0) : back + lines_moved;
        draw();
    }
}

// ENTER: declared so that the shared reader knows the verb and what it takes. The
// reader hands the request back in its reply (see read above); nothing calls this.
void do_enter(const struct request *request, struct builder *reply) {
    (void)request;
    reply_error(reply, TEXT("An account is entered only by a sentence typed at the terminal."));
}

// GIVE and TAKE: the terminal's state, handed from one version of the module to the
// next when it is replaced (spec section 4, "Replacing a module while running"): its
// window, its account, the lines it shows and the earlier sentences, each a record.
void do_give(const struct request *request, struct builder *reply) {
    const uint64_t sizes[] = {window, wide, high, cell_wide, cell_high};
    uint64_t shown = line_count < most_lines ? line_count : most_lines;
    uint64_t kept = earlier_count < most_earlier ? earlier_count : most_earlier;
    (void)request;
    *reply = (struct builder){.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("WINDOW"));
    for (uint64_t index = 0; index < sizeof sizes / sizeof *sizes; index++) {
        build_number(reply, field_mark, sizes[index]);
    }
    build_record(reply, TEXT("ACCOUNT"));
    build_field(reply, (struct text){account, account_length});
    for (uint64_t index = line_count - shown; index < line_count; index++) {
        build_record(reply, TEXT("LINE"));
        build_number(reply, field_mark, lines[index % most_lines].tone);
        build_field(reply, (struct text){lines[index % most_lines].bytes,
                                         lines[index % most_lines].length});
    }
    for (uint64_t index = earlier_count - kept; index < earlier_count; index++) {
        build_record(reply, TEXT("EARLIER"));
        build_field(reply, (struct text){earlier[index % most_earlier],
                                         earlier_lengths[index % most_earlier]});
    }
}

void do_take(const struct request *request, struct builder *reply) {
    uint64_t *const sizes[] = {&window, &wide, &high, &cell_wide, &cell_high};
    struct text record = {};
    (void)reply;
    for (struct text rest = request->records; set_next(&rest, &record);) {
        struct text kind = record_part(record, 0, 0, 0);
        struct text text = record_part(record, text_same(kind, TEXT("LINE")) ? 2 : 1, 0, 0);
        if (text_same(kind, TEXT("WINDOW"))) {
            for (uint64_t index = 0; index < sizeof sizes / sizeof *sizes; index++) {
                *sizes[index] = text_number(record_part(record, index + 1, 0, 0));
            }
        } else if (text_same(kind, TEXT("ACCOUNT")) && text.length <= sizeof account) {
            memcpy(account, text.bytes, text.length);
            account_length = text.length;
        } else if (text_same(kind, TEXT("LINE")) && text.length <= line_room) {
            uint64_t place = line_count++ % most_lines;
            memcpy(lines[place].bytes, text.bytes, text.length);
            lines[place].length = text.length;
            uint64_t tone = text_number(record_part(record, 1, 0, 0));
            lines[place].tone = tone <= question ? (enum tone)tone : plain;
        } else if (text_same(kind, TEXT("EARLIER")) && text.length <= sizeof input) {
            memcpy(earlier[earlier_count % most_earlier], text.bytes, text.length);
            earlier_lengths[earlier_count++ % most_earlier] = text.length;
        }
    }
}

// RESIZED: the display module's word that the window, or the size of a character, has
// changed: the window's number, its width and height, a character's width and height.
void do_resized(const struct request *request, struct builder *reply) {
    (void)reply;
    if (text_same(request->module, TEXT("DISPLAY"))) {
        wide = text_number(record_part(request->record, 2, 0, 0));
        high = text_number(record_part(request->record, 3, 0, 0));
        cell_wide = text_number(record_part(request->record, 4, 0, 0));
        cell_high = text_number(record_part(request->record, 5, 0, 0));
        draw();
    }
}
