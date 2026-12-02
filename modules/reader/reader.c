// The shared reader (spec section 3). It is the one place that reads sentences: it
// looks each word up, turns the sentence into a standard request, sends that to the
// module the verb names, and passes records from one sentence to the next over THEN.
#include "declared.h"

static const struct text storage = {(const uint8_t *)"STORAGE", 7};
static const struct text system_account = {(const uint8_t *)"SYSTEM", 6};

// A word of the line: as typed, in capitals for looking up, and what the vocabulary
// says it is (its record there), which is nothing for a word it does not have.
constexpr uint64_t most_words = 128;
struct word {
    struct text typed;
    struct text capitals;
    struct text meaning;
    bool quoted;
};
static struct word words[most_words];
static uint64_t word_count;

constexpr uint64_t line_room = 4096;
static uint8_t line_bytes[2][line_room]; // the line, and the line with words replaced
static uint8_t capitals_bytes[line_room];
static uint8_t found_bytes[2][1 << 16]; // vocabulary records: the account's, the system's
static uint8_t ask_bytes[8 << 20];      // a request being written
static uint8_t passed_bytes[8 << 20];   // records one sentence passes to the next
static uint8_t reply_bytes[8 << 20];
static uint8_t shown_bytes[8 << 20]; // the lines the last sentence of a line has to show
static struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};

static struct text kind_of(const struct word *word) { return record_part(word->meaning, 1, 0, 0); }

static bool is_kind(const struct word *word, struct text kind) {
    return !word->quoted && text_same(kind_of(word), kind);
}

// A connective's role, or nothing for any other word.
static struct text role_of(const struct word *word) {
    return is_kind(word, TEXT("CONNECTIVE")) ? record_part(word->meaning, 2, 0, 0)
                                             : (struct text){};
}

// Splits the line into words at spaces. Text in quotes is one word, kept as typed.
static void split(struct text line) {
    uint64_t capitals = 0;
    word_count = 0;
    for (uint64_t at = 0; at < line.length && word_count < most_words;) {
        bool quoted = line.bytes[at] == '"';
        uint8_t end = quoted ? '"' : ' ';
        uint64_t start = quoted ? at + 1 : at;
        for (at = start; at < line.length && line.bytes[at] != end; at++) {
        }
        if (at > start || quoted) {
            struct word *word = &words[word_count++];
            *word = (struct word){.typed = {line.bytes + start, at - start}, .quoted = quoted};
            word->capitals = (struct text){capitals_bytes + capitals, at - start};
            for (uint64_t from = start; from < at; from++) {
                uint8_t byte = line.bytes[from];
                capitals_bytes[capitals++] = byte >= 'a' && byte <= 'z' ? byte - 32 : byte;
            }
        }
        at++;
    }
}

// Reads records of a file by identifier. Returns the reply's records, or nothing.
static struct text read(struct text file, struct text owner, const struct builder *identifiers) {
    struct text why = {};
    ask.length = 0;
    build_record(&ask, TEXT("READ"));
    build_field(&ask, file);
    build_part(&ask, value_mark, owner);
    build_field(&ask, (struct text){identifiers->bytes + 4, identifiers->length - 4});
    struct text answer = module_call(storage, built(&ask));
    return reply_failed(&answer, &why) ? (struct text){} : answer;
}

// Adds a value to a list being gathered in a builder that holds one record.
static void add_value(struct builder *list, struct text value) {
    if (list->length == 0) {
        build_record(list, value);
    } else {
        build_part(list, value_mark, value);
    }
}

static struct text gathered(const struct builder *list) {
    return list->length == 0 ? (struct text){} : (struct text){list->bytes + 4, list->length - 4};
}

// Finds what each word means: in the account's own vocabulary, then the system's.
static void look_up(void) {
    static uint8_t list_bytes[line_room + 4];
    struct builder list = {.bytes = list_bytes, .capacity = sizeof list_bytes};
    struct text found[2] = {};
    for (uint64_t index = 0; index < word_count; index++) {
        if (!words[index].quoted) {
            add_value(&list, words[index].capitals);
        }
    }
    for (int layer = 0; layer < 2 && list.length > 0; layer++) {
        struct text answer =
            read(TEXT("VOCABULARY"), layer == 0 ? (struct text){} : system_account, &list);
        answer.length = answer.length < sizeof found_bytes[0] ? answer.length : 0;
        memcpy(found_bytes[layer], answer.bytes, answer.length);
        found[layer] = (struct text){found_bytes[layer], answer.length};
    }
    for (uint64_t index = 0; index < word_count; index++) {
        struct word *word = &words[index];
        word->meaning = word->quoted ? (struct text){} : set_find(found[0], word->capitals);
        if (word->meaning.length == 0 && !word->quoted) {
            word->meaning = set_find(found[1], word->capitals);
        }
    }
}

// What a verb's operation accepts, from its module's declaration in the module
// index: the words after the operation's name there. Needed ones end in "!".
static struct text accepted;

static bool accepts(struct text what, bool needed) {
    for (uint64_t index = 2; record_part(accepted, 0, 0, index).length > 0; index++) {
        struct text word = record_part(accepted, 0, 0, index);
        bool marked = word.bytes[word.length - 1] == '!';
        word.length -= marked ? 1 : 0;
        if (text_same(word, what) && (marked || !needed)) {
            return true;
        }
    }
    return false;
}

static bool load_accepted(struct text module, struct text operation) {
    static uint8_t kept[4096];
    static uint8_t name_bytes[80];
    struct builder name = {.bytes = name_bytes, .capacity = sizeof name_bytes};
    struct text record = {};
    add_value(&name, module);
    // The module index has two layers: the account's own, then the system's (spec
    // section 6, "Modules owned by an account").
    for (int layer = 0; layer < 2 && record.length == 0; layer++) {
        struct text answer =
            read(TEXT("MODULES"), layer == 0 ? (struct text){} : system_account, &name);
        set_next(&answer, &record);
    }
    struct text operations = record_part(record, 2, 0, 0);
    accepted = (struct text){};
    for (uint64_t index = 1; record_part(operations, 0, index, 0).length > 0; index++) {
        struct text entry = record_part(operations, 0, index, 0);
        if (text_same(record_part(entry, 0, 0, 1), operation) && entry.length <= sizeof kept) {
            memcpy(kept, entry.bytes, entry.length);
            accepted = (struct text){kept, entry.length};
        }
    }
    return accepted.length > 0;
}

// Writes words to be read again: each as given, a space between them, quotes around
// one that was quoted.
static void build_word(struct builder *builder, const struct word *word, struct text as,
                       bool first) {
    build_text(builder, first ? (struct text){} : TEXT(" "));
    build_text(builder, word->quoted ? TEXT("\"") : (struct text){});
    build_text(builder, as);
    build_text(builder, word->quoted ? TEXT("\"") : (struct text){});
}

static void build_words(struct builder *builder, uint64_t from, uint64_t end) {
    for (uint64_t index = from; index < end; index++) {
        build_word(builder, &words[index], words[index].typed, index == from);
    }
}

// Splits the line and looks its words up, again and again while a word stands for
// other words: a synonym anywhere, or a stored sentence as the first word. Returns
// false if that never ends. A verb whose declaration says TYPED gets its words as
// they were typed: nothing is replaced and nothing left out.
static bool understand(struct text line) {
    for (int round = 0; round < 8; round++) {
        struct builder next = {.bytes = line_bytes[round % 2], .capacity = line_room};
        bool replaced = false;
        split(line);
        look_up();
        if (word_count > 0 && is_kind(&words[0], TEXT("VERB")) &&
            load_accepted(record_part(words[0].meaning, 2, 0, 0),
                          record_part(words[0].meaning, 3, 0, 0)) &&
            accepts(TEXT("TYPED"), false)) {
            return true;
        }
        build_record(&next, (struct text){});
        for (uint64_t index = 0; index < word_count; index++) {
            const struct word *word = &words[index];
            bool stands_for = (is_kind(word, TEXT("SYNONYM")) ||
                               (index == 0 && is_kind(word, TEXT("SENTENCE")))) &&
                              record_part(word->meaning, 2, 0, 0).length > 0;
            replaced = replaced || stands_for;
            build_word(&next, word, stands_for ? record_part(word->meaning, 2, 0, 0) : word->typed,
                       index == 0);
        }
        if (!replaced) {
            // Filler words have done their part: leave them out from here on.
            uint64_t kept = 0;
            for (uint64_t index = 0; index < word_count; index++) {
                if (!is_kind(&words[index], TEXT("FILLER"))) {
                    words[kept++] = words[index];
                }
            }
            word_count = kept;
            return true;
        }
        line = (struct text){next.bytes + 4, next.length - 4};
    }
    return false;
}

// Returns a file word as a request names a file: its name, the account that owns it
// and the module that serves it. The dictionary of file X is the file DICT.X.
static struct text file_reference(const struct word *word) {
    static uint8_t bytes[4][256];
    static uint64_t next;
    static uint8_t base_bytes[80];
    struct builder reference = {.bytes = bytes[next++ % 4], .capacity = sizeof bytes[0]};
    struct builder base = {.bytes = base_bytes, .capacity = sizeof base_bytes};
    struct text meaning = word->meaning;
    struct text record = {};
    bool dictionary = !word->quoted && word->capitals.length > 5 &&
                      text_same((struct text){word->capitals.bytes, 5}, TEXT("DICT."));
    if (dictionary) {
        add_value(&base, (struct text){word->capitals.bytes + 5, word->capitals.length - 5});
        for (int layer = 0; layer < 2 && record.length == 0; layer++) {
            struct text answer =
                read(TEXT("VOCABULARY"), layer == 0 ? (struct text){} : system_account, &base);
            set_next(&answer, &record);
        }
        meaning = record;
    }
    if (word->quoted || !text_same(record_part(meaning, 1, 0, 0), TEXT("FILE"))) {
        return (struct text){};
    }
    build_record(&reference, dictionary ? TEXT("DICT.") : (struct text){});
    build_text(&reference, record_part(meaning, 3, 0, 0));
    build_part(&reference, value_mark, record_part(meaning, 2, 0, 0));
    build_part(&reference, value_mark, record_part(meaning, 4, 0, 0));
    return gathered(&reference);
}

// Writes a word with a capital first letter and the rest small, to begin a question.
static void build_name(struct builder *builder, struct text word) {
    for (uint64_t at = 0; at < word.length; at++) {
        uint8_t byte = word.bytes[at];
        byte = at > 0 && byte >= 'A' && byte <= 'Z' ? byte + 32 : byte;
        build_text(builder, (struct text){&byte, 1});
    }
}

// The clauses of a request being gathered, by their field numbers (module.h).
constexpr uint64_t clause_room = 16384;
static uint8_t clause_bytes[clause_check + 1][clause_room];
static struct builder clauses[clause_check + 1];
static const struct {
    struct text flag;
    struct text called;
    struct text question;
} clause_words[] = {
    [clause_file] = {{(const uint8_t *)"FILE", 4},
                     {(const uint8_t *)"a file", 6},
                     {(const uint8_t *)" which file?", 12}},
    [clause_records] = {{(const uint8_t *)"RECORDS", 7},
                        {(const uint8_t *)"records", 7},
                        {(const uint8_t *)" which records?", 15}},
    [clause_selection] = {{(const uint8_t *)"SELECTION", 9},
                          {(const uint8_t *)"a selection", 11},
                          {}},
    [clause_order] = {{(const uint8_t *)"ORDER", 5}, {(const uint8_t *)"an order", 8}, {}},
    [clause_names] = {{(const uint8_t *)"NAMES", 5},
                      {(const uint8_t *)"names", 5},
                      {(const uint8_t *)" which names?", 13}},
    [clause_target] = {{(const uint8_t *)"TARGET", 6},
                       {(const uint8_t *)"a target", 8},
                       {(const uint8_t *)" to what?", 9}},
    [clause_settings] = {{(const uint8_t *)"SETTINGS", 8}, {(const uint8_t *)"settings", 8}, {}},
    [clause_text] = {{(const uint8_t *)"TEXT", 4}, {(const uint8_t *)"quoted text", 11}, {}},
};

// Asks the query module which of a sentence's words are names in the file's
// dictionary, and whether the file's identifiers are words, to be kept in capitals.
static bool of_words;

static struct text names_among(struct text file, uint64_t first, uint64_t end) {
    static uint8_t kept[1 << 16];
    static uint8_t list_bytes[line_room + 4];
    struct builder list = {.bytes = list_bytes, .capacity = sizeof list_bytes};
    struct text why = {};
    for (uint64_t index = first; index < end; index++) {
        if (!words[index].quoted && words[index].meaning.length == 0) {
            add_value(&list, words[index].capitals);
        }
    }
    of_words = false;
    if (file.length == 0) {
        return (struct text){};
    }
    ask.length = 0;
    build_record(&ask, TEXT("NAMES"));
    build_field(&ask, file);
    build_field(&ask, gathered(&list));
    struct text answer = module_call(TEXT("QUERY"), built(&ask));
    struct text all = answer;
    struct text status = {};
    set_next(&all, &status);
    if (reply_failed(&answer, &why) || answer.length > sizeof kept) {
        return (struct text){};
    }
    of_words = text_same(record_part(status, 1, 0, 0), TEXT("WORDS"));
    memcpy(kept, answer.bytes, answer.length);
    return (struct text){kept, answer.length};
}

static struct text sender; // the module that sent the sentence being read
static struct text acting; // and the account it was sent for
static uint64_t across;    // and how many characters across the sender has room for, or 0

// Carries out a verb of the reader's own, such as EXPLAIN. A module cannot call itself
// and wait for its own reply, so the operation is run here: on a copy of the request,
// because it writes requests of its own where this one was written.
static struct text own_verb(struct text operation) {
    static uint8_t request_bytes[1 << 16];
    static uint8_t reply_room[1 << 12];
    struct builder own_reply = {.bytes = reply_room, .capacity = sizeof reply_room};
    struct text whole = built(&ask);
    struct text first = {};
    if (whole.length > sizeof request_bytes) {
        reply_error(&own_reply, TEXT("That is more than one request can hold."));
        return built(&own_reply);
    }
    memcpy(request_bytes, whole.bytes, whole.length);
    struct text rest = {request_bytes, whole.length};
    set_next(&rest, &first);
    const struct request own = {
        .account = acting, .module = sender, .record = first, .records = rest};
    for (uint64_t index = 0; index < module_operation_count; index++) {
        if (text_same(module_operations[index].name, operation)) {
            module_operations[index].run(&own, &own_reply);
        }
    }
    if (own_reply.length == 0) {
        build_record(&own_reply, TEXT("OK"));
    }
    return built(&own_reply);
}

// Reads one sentence, words first to end, into a request and sends it. incoming is
// the records the sentence before passed on, and file the file it named. Returns
// true if the sentence was carried out, with the reply's records in answer. Otherwise
// the reply has been written: an error or a question.
static bool carry_out(uint64_t first, uint64_t end, struct text line, struct text *file,
                      struct text incoming, bool confirmed, bool last, struct builder *reply,
                      struct text *status, struct text *answer, struct text stream) {
    const struct word *verb = &words[first];
    if (!is_kind(verb, TEXT("VERB"))) {
        reply_error(reply, TEXT("I do not know how to "));
        build_text(reply, verb->typed);
        build_text(reply, TEXT(". HELP says what I can do."));
        return false;
    }
    if (!load_accepted(record_part(verb->meaning, 2, 0, 0), record_part(verb->meaning, 3, 0, 0))) {
        reply_error(reply, TEXT("No module carries out "));
        build_text(reply, verb->capitals);
        build_text(reply, TEXT("."));
        return false;
    }
    for (uint64_t clause = 0; clause <= clause_check; clause++) {
        clauses[clause] = (struct builder){.bytes = clause_bytes[clause], .capacity = clause_room};
    }
    // The file is the first file word; a sentence after THEN keeps the file before it.
    uint64_t at = first + 1;
    struct text named = at < end ? file_reference(&words[at]) : (struct text){};
    bool grave = false;
    if (named.length > 0 && accepts(TEXT("FILE"), false)) {
        // A file whose word says CONFIRM affects everyone (spec section 8, "Shutting
        // down"): a sentence that gives it a new value needs the user's agreement,
        // whatever CONFIRMOVER is.
        grave = text_same(record_part(words[at].meaning, 5, 0, 0), TEXT("CONFIRM"));
        *file = named;
        at++;
    }
    if (accepts(TEXT("FILE"), false) && file->length > 0) {
        build_record(&clauses[clause_file], *file);
    }
    struct text names = names_among(*file, at, end);
    for (; at < end; at++) {
        const struct word *word = &words[at];
        struct text role = role_of(word);
        struct text following = at + 1 < end ? words[at + 1].typed : (struct text){};
        if (accepts(TEXT("TYPED"), false)) {
            add_value(&clauses[clause_records], word->capitals);
            continue;
        }
        if (text_same(role, TEXT("SELECTION")) || text_same(role, TEXT("AND")) ||
            text_same(role, TEXT("OR"))) {
            // A condition: a name, a comparison (taken as "equals" if left out), a value.
            struct text test = at + 2 < end ? role_of(&words[at + 2]) : (struct text){};
            bool compares = test.length == 2 && !text_same(test, TEXT("OR"));
            uint64_t value_at = at + (compares ? 3 : 2);
            if (value_at >= end) {
                reply_error(reply,
                            TEXT("A condition needs a name and something to compare it with."));
                return false;
            }
            add_value(&clauses[clause_selection],
                      text_same(role, TEXT("SELECTION")) ? (struct text){} : role);
            build_part(&clauses[clause_selection], subvalue_mark, words[at + 1].capitals);
            build_part(&clauses[clause_selection], subvalue_mark, compares ? test : TEXT("EQ"));
            build_part(&clauses[clause_selection], subvalue_mark, words[value_at].typed);
            at = value_at;
        } else if (text_same(role, TEXT("ORDER")) && at + 1 < end) {
            add_value(&clauses[clause_order], words[++at].capitals);
            // DOWN after the name puts the greatest first.
            if (at + 1 < end && text_same(role_of(&words[at + 1]), TEXT("DOWN"))) {
                build_part(&clauses[clause_order], subvalue_mark, TEXT("DOWN"));
                at++;
            }
        } else if (text_same(role, TEXT("TARGET")) && at + 1 < end) {
            struct text to_file = file_reference(&words[at + 1]);
            // A plain word that is no file yet is taken as the name of a file to be.
            build_record(&clauses[clause_target], to_file.length > 0 ? to_file : following);
            at++;
        } else if (text_same(role, TEXT("SETTINGS"))) {
            while (at + 2 < end && role_of(&words[at + 1]).length == 0) {
                add_value(&clauses[clause_settings], words[at + 1].capitals);
                build_part(&clauses[clause_settings], subvalue_mark, words[at + 2].typed);
                at += 2;
            }
        } else if (role.length > 0) {
            reply_error(reply, TEXT("Something is missing after "));
            build_text(reply, word->capitals);
            build_text(reply, TEXT("."));
            return false;
        } else if (word->quoted && accepts(TEXT("TEXT"), false)) {
            add_value(&clauses[clause_text], word->typed);
        } else if (!word->quoted && set_find(names, word->capitals).length > 0) {
            // A word in quotes is never a name: so a record may be called what a name is.
            add_value(&clauses[clause_names], word->capitals);
        } else {
            add_value(&clauses[clause_records], of_words ? word->capitals : word->typed);
        }
    }
    // Every clause given must be one the verb takes, and every one it needs must be given.
    for (uint64_t clause = clause_file; clause <= clause_text; clause++) {
        bool given = clauses[clause].length > 0 || (clause == clause_file && incoming.length > 0);
        if (given && !accepts(clause_words[clause].flag, false)) {
            reply_error(reply, verb->capitals);
            build_text(reply, TEXT(" does not take "));
            build_text(reply, clause_words[clause].called);
            build_text(reply, TEXT("."));
            return false;
        }
        if (!given && accepts(clause_words[clause].flag, true)) {
            // Ask for it (spec section 3, "Questions and confirmations"). The answer
            // will be put after what field 2 holds and before what field 4 holds, and
            // the whole read again. A file belongs straight after the verb: the answer
            // goes there, in place of a word there that nothing knows, which is named.
            bool for_file = clause == clause_file;
            uint64_t after = first + 1;
            reply->length = 0;
            build_record(reply, last ? TEXT("ASK") : TEXT("ERROR"));
            build_field(reply, (struct text){});
            if (for_file && after < end && !words[after].quoted &&
                words[after].meaning.length == 0) {
                build_text(reply, TEXT("I do not know the file "));
                build_text(reply, words[after++].capitals);
                build_text(reply, TEXT(". "));
            }
            build_name(reply, verb->capitals);
            build_text(reply, clause_words[clause].question);
            build_field(reply, (struct text){});
            if (for_file) {
                build_words(reply, 0, first + 1);
            } else {
                build_text(reply, line);
            }
            build_text(reply, clause == clause_target ? TEXT(" TO ") : TEXT(" "));
            if (for_file && after < word_count) {
                build_field(reply, (struct text){});
                build_field(reply, TEXT(" "));
                build_words(reply, after, word_count);
            }
            return false;
        }
    }
    if (incoming.length > 0 && !accepts(TEXT("TAKES"), false)) {
        reply_error(reply, verb->capitals);
        build_text(reply, TEXT(" cannot follow THEN."));
        return false;
    }
    if (!last && !accepts(TEXT("GIVES"), false)) {
        reply_error(reply, verb->capitals);
        build_text(reply, TEXT(" produces nothing for THEN to pass on."));
        return false;
    }
    if (text_same(record_part(verb->meaning, 2, 0, 0), sender)) {
        // The verb is the sender's own, such as the terminal's ENTER. It cannot be
        // called while it waits for this reply, so the request goes back in the reply.
        reply->length = 0;
        build_record(reply, TEXT("DO"));
        build_record(reply, record_part(verb->meaning, 3, 0, 0));
        for (uint64_t clause = clause_file; clause <= clause_text; clause++) {
            build_field(reply, gathered(&clauses[clause]));
        }
        return false;
    }
    if (grave && !confirmed && clauses[clause_target].length > 0) {
        reply->length = 0;
        build_record(reply, TEXT("ASK"));
        build_field(reply, TEXT("That affects everyone using the system. Go ahead?"));
        build_field(reply, line);
        build_field(reply, TEXT("CONFIRM"));
        return false;
    }
    // A verb that destroys is first asked what it would do. More records than the
    // parameter CONFIRMOVER says, or a whole file, needs the user's agreement.
    bool checking = accepts(TEXT("DESTROYS"), false) && !confirmed;
    for (int pass = checking ? 0 : 1; pass < 2; pass++) {
        struct text why = {};
        ask.length = 0;
        build_record(&ask, record_part(verb->meaning, 3, 0, 0));
        for (uint64_t clause = clause_file; clause <= clause_check; clause++) {
            build_field(&ask, clause == clause_check && pass == 0 ? TEXT("CHECK")
                                                                  : gathered(&clauses[clause]));
        }
        build_field(&ask, stream);
        build_number(&ask, field_mark, across);
        for (struct text rest = incoming; set_next(&rest, status);) {
            build_record(&ask, *status);
        }
        *answer = text_same(record_part(verb->meaning, 2, 0, 0), module_name)
                      ? own_verb(record_part(verb->meaning, 3, 0, 0))
                      : module_call(record_part(verb->meaning, 2, 0, 0), built(&ask));
        struct text all = *answer;
        set_next(&all, status);
        if (!ask.full && text_same(record_part(*status, 0, 0, 0), TEXT("ASK"))) {
            // The verb itself asks for something more (see SENTENCE): the answer is
            // to be put on the end of the sentence, as text in quotes, after whatever
            // the verb wants put there first, and the sentence sent again.
            struct text before = record_part(*status, 3, 0, 0);
            reply->length = 0;
            build_record(reply, TEXT("ASK"));
            build_field(reply, record_part(*status, 1, 0, 0));
            build_field(reply, line);
            build_text(reply, before.length > 0 ? TEXT(" ") : (struct text){});
            build_text(reply, before);
            build_text(reply, TEXT(" \""));
            build_field(reply, TEXT("TEXT"));
            build_field(reply, TEXT("\""));
            return false;
        }
        if (ask.full || reply_failed(answer, &why)) {
            reply_error(reply, ask.full ? TEXT("That is more than one request can hold.") : why);
            return false;
        }
        if (pass == 0 && text_number(record_part(*status, 2, 0, 0)) > parameter_confirmover) {
            reply->length = 0;
            build_record(reply, TEXT("ASK"));
            build_field(reply, record_part(*status, 1, 0, 0));
            build_field(reply, line);
            build_field(reply, TEXT("CONFIRM"));
            return false;
        }
    }
    return true;
}

// Reads and carries out one line, for SENTENCE: the line, or the answer alone if that
// is a new sentence.
static void carry_line(struct text line, struct text alone, bool confirmed, struct builder *reply) {
    struct text file = {};
    struct text incoming = {};
    struct text status = {};
    struct text answer = {};
    if (alone.length > 0 && understand(alone) && word_count > 0 &&
        is_kind(&words[0], TEXT("VERB"))) {
        line = alone;
    } else if (!understand(line)) {
        reply_error(reply, TEXT("Some of those words stand for each other without end."));
        return;
    }
    if (word_count == 0) {
        return;
    }
    // The sentences the line holds, joined by THEN: where each begins and ends, and
    // what its last reply asked to have carried to the next portion.
    constexpr uint64_t most_stages = 8;
    static uint8_t carries[most_stages][256];
    static uint8_t where[32];
    static uint8_t last_status[4096];
    struct {
        uint64_t first, end, carry_length;
    } stages[most_stages];
    uint64_t stage_count = 0;
    bool ordered = false; // a later sentence puts its records in order, so needs them all at once
    for (uint64_t first = 0; first < word_count && stage_count < most_stages; stage_count++) {
        uint64_t end = first;
        while (end < word_count && !text_same(role_of(&words[end]), TEXT("THEN"))) {
            ordered =
                ordered || (stage_count > 0 && text_same(role_of(&words[end]), TEXT("ORDER")));
            end++;
        }
        if (end == first) {
            reply_error(reply, TEXT("A sentence begins with a verb."));
            return;
        }
        stages[stage_count] = (typeof(stages[0])){first, end, 0};
        first = end + 1;
    }
    // The records pass along a portion at a time (spec section 6, "Passing records
    // between modules"): the first sentence gives a portion, each later one is given
    // it in turn, and so on until the first has no more. Only the last one's replies
    // are shown: its message as it stood at the end, and all its lines.
    struct builder shown = {.bytes = shown_bytes, .capacity = sizeof shown_bytes};
    uint64_t where_length = 0;
    uint64_t status_length = 0;
    for (bool begun = false, more = true; more; begun = true) {
        more = false;
        for (uint64_t stage = 0; stage < stage_count; stage++) {
            uint8_t stream_bytes[400];
            struct builder stream = {.bytes = stream_bytes, .capacity = sizeof stream_bytes};
            build_record(&stream, (struct text){});
            if (stage_count > 1) {
                build_text(&stream, stage == 0 ? (begun ? TEXT("MORE") : TEXT("FIRST"))
                                    : !begun   ? (more ? TEXT("FIRST") : TEXT("ONLY"))
                                    : more     ? TEXT("MORE")
                                               : TEXT("LAST"));
                build_part(&stream, value_mark,
                           (struct text){carries[stage], stages[stage].carry_length});
                build_part(&stream, value_mark,
                           stage == 0 ? (struct text){where, where_length} : (struct text){});
                build_text(&stream, (struct text){&value_mark, 1});
                if (stage == 0 && !ordered) {
                    build_number(&stream, 0, parameter_portion);
                }
                // A later sentence works on the records it is given, even if a
                // portion holds none.
                build_part(&stream, value_mark, stage == 0 ? (struct text){} : TEXT("GIVEN"));
            }
            if (!carry_out(stages[stage].first, stages[stage].end, line, &file,
                           stage == 0 ? (struct text){} : incoming, confirmed || begun,
                           stage == stage_count - 1, reply, &status, &answer,
                           (struct text){stream_bytes + 4, stream.length - 4})) {
                return;
            }
            struct text carry = record_part(status, 3, 0, 0);
            stages[stage].carry_length = carry.length <= sizeof carries[0] ? carry.length : 0;
            memcpy(carries[stage], carry.bytes, stages[stage].carry_length);
            if (stage == 0) {
                struct text next = record_part(status, 4, 0, 0);
                where_length = next.length <= sizeof where ? next.length : 0;
                memcpy(where, next.bytes, where_length);
                more = stage_count > 1 && where_length > 0;
            }
            if (stage < stage_count - 1) {
                answer.length = answer.length < sizeof passed_bytes ? answer.length : 0;
                memcpy(passed_bytes, answer.bytes, answer.length);
                incoming = (struct text){passed_bytes, answer.length};
            } else {
                // Only the message is kept of the reply's first record.
                struct text message = record_part(status, 1, 0, 0);
                status_length = message.length <= sizeof last_status ? message.length : 0;
                memcpy(last_status, message.bytes, status_length);
                while (set_next(&answer, &status)) {
                    build_record(&shown, status);
                }
            }
        }
    }
    build_record(reply, TEXT("OK"));
    build_field(reply, (struct text){last_status, status_length});
    for (struct text rest = built(&shown); set_next(&rest, &status);) {
        build_record(reply, status);
    }
    if (shown.full) {
        reply_error(reply, TEXT("That is more than one reply can hold."));
    }
}

// SENTENCE: reads and carries out the line in field 1. Field 2 is CONFIRMED once the
// user has agreed to what the line destroys. Field 4 is how many characters across the
// sender has room to show the reply in, if it says. The reply is the last verb's: a line of
// message in field 1 and then lines to show. Or its first record is DO, when the verb
// is the sending module's own: the record after it is the request for the sender to
// carry out itself. Or its first record is ASK: field 1 is a
// question; the answer is to be put after field 2 and before field 4 and sent again, or
// if field 3 is CONFIRM, a yes means field 2 is to be sent again as CONFIRMED; if it is
// TEXT, the answer is a piece of text and never a sentence, and may be empty: a verb
// asked for it, by a reply whose first record is ASK, with the question in field 1 and
// in field 3 what to put on the sentence before the first answer. A line
// made of an answer comes with the answer alone in field 3: if that begins with a verb
// it is a new sentence, and is read instead, the one asked about being left.
void do_sentence(const struct request *request, struct builder *reply) {
    static uint8_t typed[2][line_room];
    struct text lines[2];
    bool confirmed = text_same(record_part(request->record, 2, 0, 0), TEXT("CONFIRMED"));
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    sender = request->module;
    acting = request->account;
    across = text_number(record_part(request->record, 4, 0, 0));
    // Each is copied first: the words found in it must outlast the requests sent below.
    for (uint64_t which = 0; which < 2; which++) {
        struct text given = record_part(request->record, which == 0 ? 1 : 3, 0, 0);
        given.length = given.length < line_room ? given.length : line_room;
        memcpy(typed[which], given.bytes, given.length);
        lines[which] = (struct text){typed[which], given.length};
    }
    // A stored sentence may hold several sentences, as values. Typed alone, each is
    // carried out in turn until one fails or asks, and the reply is the last one's.
    static uint8_t several_bytes[line_room];
    split(lines[0]);
    look_up();
    struct text several = word_count == 1 && is_kind(&words[0], TEXT("SENTENCE"))
                              ? record_part(words[0].meaning, 2, 0, 0)
                              : (struct text){};
    if (record_part(several, 0, 2, 0).length == 0 || several.length > sizeof several_bytes) {
        carry_line(lines[0], lines[1], confirmed, reply);
        return;
    }
    memcpy(several_bytes, several.bytes, several.length);
    several.bytes = several_bytes;
    for (uint64_t value = 1; record_part(several, 0, value, 0).length > 0; value++) {
        struct text status = {};
        *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
        carry_line(record_part(several, 0, value, 0), (struct text){}, confirmed, reply);
        struct text all = built(reply);
        if (set_next(&all, &status) && !text_same(record_part(status, 0, 0, 0), TEXT("OK"))) {
            return;
        }
    }
}

// WORDS: says what kind of word each word of the line in field 1 is, for the terminal
// to show the line by as it is typed. The reply's record WORDS holds a value for each
// word: its kind in the vocabulary (VERB, FILE, CONNECTIVE and so on), QUOTED for text
// in quotes, or nothing for a word the vocabulary does not have.
void do_words(const struct request *request, struct builder *reply) {
    struct text line = record_part(request->record, 1, 0, 0);
    line.length = line.length < line_room ? line.length : line_room;
    split(line);
    look_up();
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("WORDS"));
    for (uint64_t index = 0; index < word_count; index++) {
        build_part(reply, index == 0 ? field_mark : value_mark,
                   words[index].quoted ? TEXT("QUOTED") : kind_of(&words[index]));
    }
}

// Gathers, as values, the identifiers of a file's records that begin as given, and
// whose field 1 is the kind given: all of them, where nothing is given. The account's
// own file is read first, then the system's; none is gathered twice, nor more than most.
static void gather(struct text file, struct text begins, struct text kind, uint64_t most,
                   struct builder *found) {
    uint64_t count = 0;
    for (int layer = 0; layer < 2; layer++) {
        uint8_t from[64];
        uint64_t from_length = 0;
        do {
            struct text why = {};
            struct text status = {};
            struct text record = {};
            ask.length = 0;
            build_record(&ask, TEXT("SCAN"));
            build_field(&ask, file);
            build_part(&ask, value_mark, layer == 0 ? (struct text){} : system_account);
            build_field(&ask, (struct text){from, from_length});
            struct text answer = module_call(storage, built(&ask));
            struct text all = answer;
            set_next(&all, &status);
            if (reply_failed(&answer, &why)) {
                break;
            }
            struct text next = record_part(status, 2, 0, 0);
            from_length = next.length <= sizeof from ? next.length : 0;
            memcpy(from, next.bytes, from_length);
            while (set_next(&answer, &record)) {
                struct text word = record_part(record, 0, 0, 0);
                if (count < most && !field_has(gathered(found), word) &&
                    word.length >= begins.length &&
                    text_same((struct text){word.bytes, begins.length}, begins) &&
                    (kind.length == 0 || text_same(record_part(record, 1, 0, 0), kind))) {
                    add_value(found, word);
                    count++;
                }
            }
        } while (from_length > 0);
    }
}

// COMPLETE: the words that begin as field 1 does, for the terminal to finish a word
// being typed. The reply's record WORDS holds them as values, 32 at most: the words of
// the account's own vocabulary, then the system's.
void do_complete(const struct request *request, struct builder *reply) {
    static uint8_t found_room[4096];
    struct builder found = {.bytes = found_room, .capacity = sizeof found_room};
    uint8_t bytes[64];
    struct text begins = text_capitals(record_part(request->record, 1, 0, 0), bytes, sizeof bytes);
    if (begins.length > 0) {
        gather(TEXT("VOCABULARY"), begins, (struct text){}, 32, &found);
    }
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("WORDS"));
    build_field(reply, gathered(&found));
}

void do_explain(const struct request *request, struct builder *reply);

// HELP: shows a topic of the file GUIDE, the account's own or else the system's; each
// field of the topic's record is a line. With no topic it shows START, and then what
// there is to type: the verbs, the stored sentences and the topics, each in the order
// of the alphabet. A word that is no topic is explained instead (see EXPLAIN).
void do_help(const struct request *request, struct builder *reply) {
    static const struct {
        struct text file, kind, called;
    } lists[] = {
        {{(const uint8_t *)"VOCABULARY", 10},
         {(const uint8_t *)"VERB", 4},
         {(const uint8_t *)"Verbs:  ", 8}},
        {{(const uint8_t *)"VOCABULARY", 10},
         {(const uint8_t *)"SENTENCE", 8},
         {(const uint8_t *)"Stored sentences:  ", 19}},
        {{(const uint8_t *)"GUIDE", 5}, {}, {(const uint8_t *)"Topics:  ", 9}},
    };
    static uint8_t found_room[4096];
    static uint8_t name_bytes[80];
    uint8_t bytes[64];
    struct builder name = {.bytes = name_bytes, .capacity = sizeof name_bytes};
    struct text asked = record_part(request->record, clause_records, 1, 0);
    struct text topic =
        asked.length > 0 ? text_capitals(asked, bytes, sizeof bytes) : TEXT("START");
    struct text record = {};
    add_value(&name, topic);
    for (int layer = 0; layer < 2 && record.length == 0; layer++) {
        struct text answer =
            read(TEXT("GUIDE"), layer == 0 ? (struct text){} : system_account, &name);
        set_next(&answer, &record);
    }
    if (record.length == 0 && asked.length > 0) {
        do_explain(request, reply);
        return;
    }
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    struct text lines = record_raw(record);
    for (uint64_t start = 0, at = 0; at <= lines.length && lines.length > 0; at++) {
        if (at == lines.length || lines.bytes[at] == field_mark) {
            build_record(reply, (struct text){lines.bytes + start, at - start});
            start = at + 1;
        }
    }
    for (uint64_t list = 0; asked.length == 0 && list < sizeof lists / sizeof *lists; list++) {
        struct builder found = {.bytes = found_room, .capacity = sizeof found_room};
        gather(lists[list].file, (struct text){}, lists[list].kind, 200, &found);
        build_record(reply, lists[list].called);
        // The least not yet shown is shown next, until none is left.
        for (struct text last = {}, least = {};; last = least, least = (struct text){}) {
            struct text all = gathered(&found);
            for (uint64_t start = 0, at = 0; at <= all.length && all.length > 0; at++) {
                if (at < all.length && all.bytes[at] != value_mark) {
                    continue;
                }
                struct text one = {all.bytes + start, at - start};
                start = at + 1;
                if ((last.length == 0 || text_order(last, one) < 0) &&
                    (least.length == 0 || text_order(one, least) < 0)) {
                    least = one;
                }
            }
            if (least.length == 0) {
                break;
            }
            build_text(reply, last.length > 0 ? TEXT("  ") : (struct text){});
            build_text(reply, least);
        }
    }
}

// EXPLAIN: says what each word of the records clause means, and for a verb what it
// does and takes. Its words reach it as typed, so that a synonym can be explained.
void do_explain(const struct request *request, struct builder *reply) {
    struct text wanted = record_part(request->record, clause_records, 0, 0);
    static uint8_t line[line_room];
    uint64_t length = 0;
    for (uint64_t at = 0; at < wanted.length && at < line_room; at++) {
        line[length++] = wanted.bytes[at] == value_mark ? ' ' : wanted.bytes[at];
    }
    split((struct text){line, length});
    look_up();
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    for (uint64_t index = 0; index < word_count; index++) {
        const struct word *word = &words[index];
        struct text means = record_part(word->meaning, 2, 0, 0);
        build_record(reply, word->capitals);
        if (is_kind(word, TEXT("VERB"))) {
            static uint8_t name_bytes[80];
            struct builder name = {.bytes = name_bytes, .capacity = sizeof name_bytes};
            struct text record = {};
            add_value(&name, means);
            struct text module = read(TEXT("MODULES"), system_account, &name);
            set_next(&module, &record);
            build_text(reply, TEXT(" is a verb of the module "));
            build_text(reply, means);
            build_text(reply, TEXT(": "));
            build_text(reply, record_part(record, 1, 0, 0));
            if (load_accepted(means, record_part(word->meaning, 3, 0, 0))) {
                build_text(reply, TEXT(" It takes:"));
                for (uint64_t clause = clause_file; clause <= clause_text; clause++) {
                    if (accepts(clause_words[clause].flag, false)) {
                        build_text(reply, TEXT(" "));
                        build_text(reply, clause_words[clause].called);
                        build_text(reply, accepts(clause_words[clause].flag, true)
                                              ? TEXT(" (needed);")
                                              : TEXT(";"));
                    }
                }
            }
        } else if (is_kind(word, TEXT("SYNONYM")) || is_kind(word, TEXT("SENTENCE"))) {
            build_text(reply, TEXT(" stands for: "));
            build_text(reply, means);
        } else if (is_kind(word, TEXT("FILE"))) {
            build_text(reply, TEXT(" is a file"));
            build_text(reply, means.length > 0 ? TEXT(" of the account ") : (struct text){});
            build_text(reply, means);
            build_text(reply, TEXT("."));
        } else if (is_kind(word, TEXT("FILLER"))) {
            build_text(reply, TEXT(" is ignored."));
        } else if (is_kind(word, TEXT("CONNECTIVE"))) {
            build_text(reply, TEXT(" is a connective: "));
            build_text(reply, means);
        } else {
            build_text(reply, TEXT(" is not a word I know."));
        }
    }
}
