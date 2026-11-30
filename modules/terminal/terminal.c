// The terminal (spec section 7, "The terminal"): one input line, with the replies
// above it. It draws through the display module like any program, and gives each
// sentence typed to the shared reader.
#include "declared.h"

// The lines shown above the input line, oldest first, in a ring.
constexpr uint64_t most_lines = 512;
constexpr uint64_t line_room = 256;
enum tone { plain, typed, wrong };
static struct {
    uint8_t bytes[line_room];
    uint64_t length;
    enum tone tone;
} lines[most_lines];
static uint64_t line_count; // how many lines have ever been added

static uint8_t input[1024];
static uint64_t input_length;

// A question the reader asked. The next line typed answers it: it is put into what is
// held here, at the place marked, and the whole read again; or, if the question was
// whether to go ahead, a yes sends what is held here again as confirmed. A line with
// nothing typed leaves the question, and what it was about, undone.
static uint8_t held[2048];
static uint64_t held_length;
static uint64_t held_at; // where in it the answer goes
static bool asked;
static bool confirming;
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

// The window, as the display module made it.
static uint64_t window, wide, high, cell_wide, cell_high;
constexpr uint64_t margin = 8;
constexpr uint64_t kept_lines = 2; // the input line and the line above it, for alerts

static uint8_t request_bytes[1 << 18];

// Adds a line above the input line, wrapped to the window's width.
static void say(struct text text, enum tone tone) {
    uint64_t columns = cell_wide == 0 ? 80 : (wide - 2 * margin) / cell_wide;
    columns = columns < line_room ? columns : line_room;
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

static void build_text_at(struct builder *frame, uint64_t column, uint64_t row, struct text colour,
                          struct text text) {
    build_record(frame, TEXT("TEXT"));
    build_number(frame, field_mark, margin + column * cell_wide);
    build_number(frame, field_mark, margin + row * cell_high);
    build_field(frame, colour);
    build_field(frame, text);
}

// Sends the display module everything the terminal shows.
static void draw(void) {
    static const struct text colours[] = {
        [plain] = {(const uint8_t *)"TEXT", 4},
        [typed] = {(const uint8_t *)"HIGHLIGHT", 9},
        [wrong] = {(const uint8_t *)"ALERT", 5},
    };
    struct builder frame = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    uint64_t rows = cell_high == 0 ? 0 : (high - 2 * margin) / cell_high;
    if (rows <= kept_lines) {
        return;
    }
    uint64_t shown = rows - kept_lines;
    shown = shown < line_count ? shown : line_count;
    shown = shown < most_lines ? shown : most_lines;
    build_record(&frame, TEXT("FRAME"));
    build_number(&frame, field_mark, window);
    for (uint64_t row = 0; row < shown; row++) {
        uint64_t place = (line_count - shown + row) % most_lines;
        // Lines sit just above the kept lines, so a short history starts low on the screen.
        build_text_at(&frame, 0, rows - kept_lines - shown + row, colours[lines[place].tone],
                      (struct text){lines[place].bytes, lines[place].length});
    }
    // The input line: the account, a mark, and what has been typed. A password is
    // shown only as stars.
    static uint8_t stars[sizeof input];
    memset(stars, '*', sizeof stars);
    uint64_t before = account_length + 2;
    build_text_at(&frame, 0, rows - 1, colours[typed], (struct text){account, account_length});
    build_text_at(&frame, account_length, rows - 1, colours[typed], asked ? TEXT("?") : TEXT(">"));
    build_text_at(&frame, before, rows - 1, colours[plain],
                  (struct text){for_password ? stars : input, input_length});
    build_record(&frame, TEXT("RECT"));
    build_number(&frame, field_mark, margin + (before + input_length) * cell_wide);
    build_number(&frame, field_mark, margin + (rows - 1) * cell_high);
    build_number(&frame, field_mark, cell_wide);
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
    }
    if (message.length > 0) {
        say(message, text_same(kind, TEXT("ERROR")) ? wrong : plain);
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
    while (set_next(&reply, &record)) {
        say(record, plain);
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
        if (confirming ? !yes : input_length == 0) {
            say(TEXT("Nothing was done."), plain);
        } else if (confirming) {
            read((struct text){held, held_length}, true, (struct text){});
        } else {
            line.length = 0;
            build_record(&line, (struct text){held, held_at});
            build_text(&line, typed_line);
            build_text(&line, (struct text){held + held_at, held_length - held_at});
            read((struct text){line.bytes + 4, line.length - 4}, false, typed_line);
        }
    } else if (input_length > 0) {
        memcpy(earlier[earlier_count % most_earlier], input, input_length);
        earlier_lengths[earlier_count++ % most_earlier] = input_length;
        read(typed_line, false, (struct text){});
    }
    input_length = 0;
    recalled = 0;
}

// BEGIN: the manager's request once the terminal is running. Opens its window, which
// the display module makes the whole screen.
void do_begin(const struct request *request, struct builder *reply) {
    struct builder open = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text why = {};
    (void)request;
    build_record(&open, TEXT("OPEN"));
    build_field(&open, TEXT("Terminal"));
    build_field(&open, (struct text){});
    build_field(&open, (struct text){});
    build_number(&open, field_mark, kept_lines);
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

// KEY: a key, passed on by the display module. Field 1 is DOWN or UP, field 2 the
// key's name and field 3 the character it makes, if any.
void do_key(const struct request *request, struct builder *reply) {
    struct text key = record_part(request->record, 2, 0, 0);
    struct text character = record_part(request->record, 3, 0, 0);
    (void)reply;
    if (!text_same(record_part(request->record, 1, 0, 0), TEXT("DOWN"))) {
        return;
    }
    if (text_same(key, TEXT("ENTER"))) {
        enter();
    } else if (text_same(key, TEXT("BACKSPACE"))) {
        // Take off one whole character: its last byte and any that continue it.
        while (input_length > 0 && (input[--input_length] & 0xc0) == 0x80) {
        }
    } else if (text_same(key, TEXT("UP")) || text_same(key, TEXT("DOWN"))) {
        bool up = text_same(key, TEXT("UP"));
        uint64_t most = earlier_count < most_earlier ? earlier_count : most_earlier;
        recalled =
            up ? (recalled < most ? recalled + 1 : recalled) : (recalled > 0 ? recalled - 1 : 0);
        input_length =
            recalled == 0 ? 0 : earlier_lengths[(earlier_count - recalled) % most_earlier];
        memcpy(input, earlier[(earlier_count - recalled) % most_earlier], input_length);
    } else if (character.length > 0 && input_length + character.length <= sizeof input) {
        memcpy(input + input_length, character.bytes, character.length);
        input_length += character.length;
    }
    draw();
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
            lines[place].tone = tone == typed ? typed : tone == wrong ? wrong : plain;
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
