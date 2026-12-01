// The query module: the standard verbs that work on files of records (spec section
// 3, "Standard verbs"). Each operation receives a standard request, whose fields
// module.h lists, and never the sentence itself.
#include "declared.h"

static const struct text storage = {(const uint8_t *)"STORAGE", 7};
static const struct text system_account = {(const uint8_t *)"SYSTEM", 6};

// A file as a request names it, and the dictionary that gives its fields names.
struct file {
    struct text name;
    struct text owner;  // empty for the caller's own account
    struct text server; // the module that reads and writes it
};

static uint8_t ask_bytes[8 << 20];   // requests to the modules that serve files
static uint8_t work_bytes[8 << 20];  // records read from a file, as a set
static uint8_t names_bytes[1 << 16]; // the file's dictionary, as a set
static uint8_t reply_bytes[8 << 20];
static uint8_t why_bytes[256]; // what went wrong, kept while other calls are made
static struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
static struct builder work = {.bytes = work_bytes, .capacity = sizeof work_bytes};
static struct text names;
static struct text why;

// The change (spec section 5, "Undo") that the verb being carried out has made so
// far: its number as the storage engine gave it, or NEW before the first.
static uint8_t change_bytes[24] = "NEW";
static struct text joined = {change_bytes, 3};

static void change_from(struct text status) {
    struct text number = record_part(status, 1, 0, 0);
    if (number.length > 0 && number.length <= sizeof change_bytes) {
        memcpy(change_bytes, number.bytes, number.length);
        joined.length = number.length;
    }
}

// A sentence joined to others by THEN gets and gives its records a portion at a time
// (spec section 6, "Passing records between modules"; the stream clause of
// module.h). What an operation here asks to have carried from one portion to the
// next is, as subvalues: how many records it has dealt with so far, the change its
// writes so far are part of, and whatever else it needs.
static struct text stream; // the stream clause of the request in hand, or nothing
static uint64_t carried;   // how many records were dealt with in the portions before
static uint8_t more_bytes[24];
static struct text more = {more_bytes, 0}; // where the file read is to be carried on from

// Ends the first record of a reply, after its message: what to carry to the next
// portion, with whatever else the operation adds as further subvalues, and where the
// file is to be carried on from.
static void reply_carry(struct builder *reply, uint64_t so_far, struct text also) {
    if (stream.length == 0) {
        return; // the request is no part of a stream
    }
    build_field(reply, (struct text){});
    build_number(reply, field_mark, so_far);
    build_part(reply, subvalue_mark, text_same(joined, TEXT("NEW")) ? (struct text){} : joined);
    build_text(reply, also);
    build_field(reply, more);
}

// The records an operation acts on, in order. They lie in work or in the request.
constexpr uint64_t most_chosen = 100000;
static struct text chosen[most_chosen];
static struct text spare[most_chosen];
static uint64_t chosen_count;

static bool fail(struct text reason) {
    why.bytes = why_bytes;
    why.length = reason.length < sizeof why_bytes ? reason.length : sizeof why_bytes;
    memcpy(why_bytes, reason.bytes, why.length);
    return false;
}

static struct file file_from(struct text clause) {
    struct text server = record_part(clause, 0, 3, 0);
    return (struct file){record_part(clause, 0, 1, 0), record_part(clause, 0, 2, 0),
                         server.length > 0 ? server : storage};
}

// Starts a request to the module that serves a file: the operation, then the file.
static void ask_begin(struct text operation, struct file file) {
    ask.length = 0;
    ask.full = false;
    build_record(&ask, operation);
    build_field(&ask, file.name);
    build_part(&ask, value_mark, file.owner);
}

// Sends the request. On success the reply's first record is in status and the rest
// in answer.
static bool ask_send(struct file file, struct text *status, struct text *answer) {
    *answer = module_call(file.server, built(&ask));
    struct text all = *answer;
    struct text reason = {};
    if (ask.full) {
        return fail(TEXT("That is more than one request can hold."));
    }
    if (reply_failed(answer, &reason)) {
        return fail(reason);
    }
    set_next(&all, status);
    return true;
}

// Returns the dictionary of a file, read into room the caller owns: its own account's
// if that has one, else the system's. Every dictionary shares one dictionary, the
// system's DICT.DICT.
static struct text dictionary_of(struct file file, uint8_t *bytes, uint64_t room) {
    static uint8_t name_bytes[80];
    struct builder name = {.bytes = name_bytes, .capacity = sizeof name_bytes};
    struct text record = {};
    struct text status = {};
    struct text answer = {};
    bool is_dictionary =
        file.name.length > 5 && text_same((struct text){file.name.bytes, 5}, TEXT("DICT."));
    build_record(&name, TEXT("DICT."));
    build_text(&name, is_dictionary ? TEXT("DICT") : file.name);
    struct text set = built(&name);
    set_next(&set, &record);
    struct file dictionary = {record, file.owner, storage};
    struct text found = {};
    for (int layer = is_dictionary ? 1 : 0; layer < 2 && found.length == 0; layer++) {
        dictionary.owner = layer == 0 ? file.owner : system_account;
        ask_begin(TEXT("SCAN"), dictionary);
        if (ask_send(dictionary, &status, &answer) && answer.length <= room) {
            memcpy(bytes, answer.bytes, answer.length);
            found = (struct text){bytes, answer.length};
        }
    }
    return found;
}

// What a name stands for: its field in a record, whether it is a number, and whether
// that number is a time. A derived name stands for no field: it is worked out from
// other data each time it is wanted, as its text in the dictionary says (see derive).
struct meaning {
    uint64_t field;
    struct text derived;
    bool number;
    bool time;
    bool indexed; // the storage engine keeps an index of the field
    struct text heading;
    uint64_t width;
};

// Says whether a derived name's text is a lookup, of the form "NAME IN FILE FOR NAME",
// and if so returns its three names.
static bool lookup_parts(struct text derived, struct text parts[3]) {
    struct text words[5];
    uint64_t count = 0;
    for (uint64_t start = 0, at = 0; at <= derived.length; at++) {
        if (at < derived.length && derived.bytes[at] != ' ') {
            continue;
        }
        if (at > start && count == 5) {
            return false;
        }
        if (at > start) {
            words[count++] = (struct text){derived.bytes + start, at - start};
        }
        start = at + 1;
    }
    uint8_t in[8];
    uint8_t for_[8];
    if (count != 5 || !text_same(text_capitals(words[1], in, sizeof in), TEXT("IN")) ||
        !text_same(text_capitals(words[3], for_, sizeof for_), TEXT("FOR"))) {
        return false;
    }
    parts[0] = words[0];
    parts[1] = words[2];
    parts[2] = words[4];
    return true;
}

static bool meaning_of(struct text name, struct meaning *meaning) {
    struct text record = set_find(names, name);
    if (record.length == 0) {
        return fail(TEXT("The file's dictionary has no such name."));
    }
    struct text heading = record_part(record, 3, 0, 0);
    *meaning = (struct meaning){
        .field = text_number(record_part(record, 1, 0, 0)),
        .time = text_same(record_part(record, 2, 0, 0), TEXT("TIME")),
        .indexed = text_same(record_part(record, 8, 0, 0), TEXT("YES")),
        .number = text_same(record_part(record, 2, 0, 0), TEXT("NUMBER")) ||
                  text_same(record_part(record, 2, 0, 0), TEXT("TIME")),
        .heading = heading.length > 0 ? heading : name,
        .width = text_number(record_part(record, 4, 0, 0)),
        .derived = record_part(record, 9, 0, 0),
    };
    // A calculation gives a number, unless the dictionary says how else to read it.
    struct text parts[3];
    meaning->number = meaning->number ||
                      (meaning->derived.length > 0 && record_part(record, 2, 0, 0).length == 0 &&
                       !lookup_parts(meaning->derived, parts));
    return true;
}

// The file a request is about, and the records it has to choose from: what a derived
// name is worked out for.
static struct file in_hand;
static struct text candidates;

// What a lookup has brought from another file, for one derived name of the file in
// hand: the records there that the records here point to, read in one request, and
// the field of them that is wanted.
static struct {
    const uint8_t *name; // the derived name's text in the dictionary, which is its own
    struct text records;
    uint64_t field;
} looked[8];
static uint64_t looked_count;
static uint8_t looked_bytes[4 << 20];
static struct builder looked_pool = {.bytes = looked_bytes, .capacity = sizeof looked_bytes};

static struct text value_of(struct text record, const struct meaning *meaning);

// Looks a record's value of a derived name up in another file: there, the record
// whose identifier is this record's value of the name parts[2], and of that record
// what the other file's dictionary calls parts[0]. The first time, every record the
// candidates point to is read at once (spec section 4: few messages, each doing much).
static struct text looked_up(struct text record, const struct meaning *meaning,
                             struct text parts[3]) {
    static uint8_t other_names[1 << 16];
    uint8_t bytes[3][64];
    struct meaning key;
    struct text status = {};
    struct text answer = {};
    uint64_t entry = 0;
    while (entry < looked_count && looked[entry].name != meaning->derived.bytes) {
        entry++;
    }
    if (!meaning_of(text_capitals(parts[2], bytes[2], sizeof bytes[2]), &key) || entry == 8) {
        return (struct text){};
    }
    if (entry == looked_count) {
        struct file other = {text_capitals(parts[1], bytes[1], sizeof bytes[1]), in_hand.owner,
                             storage};
        struct text wanted = set_find(dictionary_of(other, other_names, sizeof other_names),
                                      text_capitals(parts[0], bytes[0], sizeof bytes[0]));
        struct text last = {};
        struct text one = {};
        uint64_t start = looked_pool.length;
        looked[looked_count++] = (typeof(looked[0])){.name = meaning->derived.bytes};
        if (wanted.length == 0 || record_part(wanted, 9, 0, 0).length > 0) {
            return (struct text){}; // the other file has no such name, or works it out
        }
        ask_begin(TEXT("READ"), other);
        build_field(&ask, (struct text){});
        for (struct text rest = candidates; set_next(&rest, &one);) {
            struct text points_to = record_part(value_of(one, &key), 0, 1, 0);
            if (points_to.length > 0 && !text_same(points_to, last)) {
                build_part(&ask, last.length > 0 ? value_mark : 0, points_to);
                last = points_to;
            }
        }
        if (last.length > 0 && ask_send(other, &status, &answer)) {
            while (set_next(&answer, &one)) {
                build_record(&looked_pool, one);
            }
        }
        looked[entry].field = text_number(record_part(wanted, 1, 0, 0));
        looked[entry].records =
            (struct text){looked_pool.bytes + start, looked_pool.length - start};
    }
    struct text found =
        set_find(looked[entry].records, record_part(value_of(record, &key), 0, 1, 0));
    return found.length == 0 ? found : record_part(found, looked[entry].field, 0, 0);
}

// The record a calculation is being worked out for, and whether a name in it was not
// one the dictionary has.
static struct text deriving;
static bool deriving_bad;

// The amount a name stands for in that record: of several values, the first.
static int64_t amount_named(struct text name) {
    uint8_t bytes[64];
    struct meaning meaning;
    if (!meaning_of(text_capitals(name, bytes, sizeof bytes), &meaning)) {
        deriving_bad = true;
        return 0;
    }
    return text_amount(record_part(value_of(deriving, &meaning), 0, 1, 0));
}

// Works out a record's value of a derived name (spec section 2, "Dictionary"). The
// name's text in the dictionary is a lookup, "NAME IN CUSTOMERS FOR CUSTOMER": what
// the file CUSTOMERS calls NAME, of the record there that this record's CUSTOMER
// names. Or it is a calculation, "PRICE * QUANTITY": a sum over this record's values
// of other names, which may be derived themselves. Nothing of it is kept. A value that
// cannot be worked out is empty.
static struct text derive(struct text record, const struct meaning *meaning) {
    static uint8_t worked[8][40]; // the last few, for those who hold more than one at a time
    static uint64_t turn;
    static uint64_t depth;
    struct text parts[3];
    struct text result = {};
    if (depth >= 6) {
        return result; // names worked out from each other without end
    }
    depth++;
    if (lookup_parts(meaning->derived, parts)) {
        result = looked_up(record, meaning, parts);
    } else {
        struct text outer = deriving;
        bool outer_bad = deriving_bad;
        bool wrong = false;
        deriving = record;
        deriving_bad = false;
        int64_t amount = text_sum(meaning->derived, amount_named, &wrong);
        if (!wrong && !deriving_bad) {
            struct builder shown = {.bytes = worked[turn++ % 8], .capacity = sizeof worked[0]};
            build_record(&shown, (struct text){});
            build_amount(&shown, 0, amount);
            result = (struct text){shown.bytes + 4, shown.length - 4};
        }
        deriving = outer;
        deriving_bad = outer_bad;
    }
    depth--;
    return result;
}

// A record's value of a name: the field the name stands for, or what it is derived as.
static struct text value_of(struct text record, const struct meaning *meaning) {
    return meaning->derived.length > 0 ? derive(record, meaning)
                                       : record_part(record, meaning->field, 0, 0);
}

// A time is kept as the seconds since the start of 1970, and shown as a date and a
// time of day, like 2024-03-05 14:07:09.
static struct text time_shown(struct text kept) {
    static uint8_t bytes[32];
    struct builder shown = {.bytes = bytes, .capacity = sizeof bytes};
    uint64_t seconds = text_number(kept);
    // The date: days counted in the calendar's cycles of 400 years, and each year
    // from March, so that a leap day comes last.
    uint64_t days = seconds / 86400 + 719468;
    uint64_t in_cycle = days % 146097;
    uint64_t year = (in_cycle - in_cycle / 1460 + in_cycle / 36524 - in_cycle / 146096) / 365;
    uint64_t in_year = in_cycle - (365 * year + year / 4 - year / 100);
    uint64_t month = (5 * in_year + 2) / 153;
    const uint64_t parts[] = {
        days / 146097 * 400 + year + (month >= 10 ? 1 : 0),
        month < 10 ? month + 3 : month - 9,
        in_year - (153 * month + 2) / 5 + 1,
        seconds / 3600 % 24,
        seconds / 60 % 60,
        seconds % 60,
    };
    build_record(&shown, (struct text){});
    for (uint64_t part = 0; part < 6 && kept.length > 0; part++) {
        build_text(&shown, (struct text){(const uint8_t *)&" -- ::"[part], part > 0 ? 1 : 0});
        build_text(&shown, parts[part] < 10 ? TEXT("0") : (struct text){});
        build_number(&shown, 0, parts[part]);
    }
    return (struct text){bytes + 4, shown.length - 4};
}

// Compares two pieces of text as the name's type says: below 0, 0 or above 0.
static int64_t compare(struct text one, struct text other, bool number) {
    return number ? text_amount(one) - text_amount(other) : text_order(one, other);
}

// Says whether text has other text at its start (SW), at its end (EW) or anywhere in it
// (CO), small letters and capitals counting as the same.
static bool holds(struct text text, struct text wanted, struct text where) {
    if (wanted.length > text.length) {
        return false;
    }
    uint64_t last = text.length - wanted.length;
    for (uint64_t start = text_same(where, TEXT("EW")) ? last : 0;
         start <= (text_same(where, TEXT("SW")) ? 0 : last); start++) {
        uint64_t same = 0;
        for (; same < wanted.length; same++) {
            uint8_t one = text.bytes[start + same];
            uint8_t other = wanted.bytes[same];
            one = one >= 'A' && one <= 'Z' ? one + 32 : one;
            other = other >= 'A' && other <= 'Z' ? other + 32 : other;
            if (one != other) {
                break;
            }
        }
        if (same == wanted.length) {
            return true;
        }
    }
    return false;
}

// Says whether a record meets the selection clause. A field with several values
// meets a condition if any of its values does. A condition compares a value with what
// is wanted (EQ NE GT LT GE LE), or asks whether it holds it (CO SW EW).
static bool selected(struct text record, struct text selection, bool *bad) {
    bool result = true;
    for (uint64_t index = 1; record_part(selection, 0, index, 0).length > 0; index++) {
        struct text joiner = record_part(selection, 0, index, 1);
        struct text test = record_part(selection, 0, index, 3);
        struct text wanted = record_part(selection, 0, index, 4);
        struct meaning meaning;
        if (!meaning_of(record_part(selection, 0, index, 2), &meaning)) {
            *bad = true;
            return false;
        }
        struct text field = value_of(record, &meaning);
        bool met = false;
        for (uint64_t value = 1; !met; value++) {
            struct text part = record_part(field, 0, value, 0);
            if (part.length == 0 && value > 1) {
                break;
            }
            int64_t order = compare(part, wanted, meaning.number);
            bool part_of = text_same(test, TEXT("CO")) || text_same(test, TEXT("SW")) ||
                           text_same(test, TEXT("EW"));
            met = part_of                       ? holds(part, wanted, test)
                  : text_same(test, TEXT("EQ")) ? order == 0
                  : text_same(test, TEXT("NE")) ? order != 0
                  : text_same(test, TEXT("GT")) ? order > 0
                  : text_same(test, TEXT("LT")) ? order < 0
                  : text_same(test, TEXT("GE")) ? order >= 0
                                                : order <= 0;
        }
        result = text_same(joiner, TEXT("OR")) ? result || met : result && met;
    }
    return result;
}

// Sorts the chosen records by the names of the order clause, by merging: the least
// first, or for a name with DOWN the greatest.
static bool sort(struct text order) {
    struct meaning keys[8];
    bool down[8];
    uint64_t key_count = 0;
    for (; key_count < 8 && record_part(order, 0, key_count + 1, 0).length > 0; key_count++) {
        if (!meaning_of(record_part(order, 0, key_count + 1, 1), &keys[key_count])) {
            return false;
        }
        down[key_count] = text_same(record_part(order, 0, key_count + 1, 2), TEXT("DOWN"));
    }
    for (uint64_t width = 1; key_count > 0 && width < chosen_count; width *= 2) {
        for (uint64_t start = 0; start < chosen_count; start += 2 * width) {
            uint64_t left = start;
            uint64_t middle = start + width < chosen_count ? start + width : chosen_count;
            uint64_t right = middle;
            uint64_t end = start + 2 * width < chosen_count ? start + 2 * width : chosen_count;
            for (uint64_t to = start; to < end; to++) {
                int64_t difference = 0;
                for (uint64_t key = 0;
                     key < key_count && difference == 0 && left < middle && right < end; key++) {
                    difference = compare(value_of(chosen[left], &keys[key]),
                                         value_of(chosen[right], &keys[key]), keys[key].number);
                    difference = down[key] ? -difference : difference;
                }
                spare[to] = left < middle && (right >= end || difference <= 0) ? chosen[left++]
                                                                               : chosen[right++];
            }
        }
        memcpy(chosen, spare, chosen_count * sizeof *chosen);
    }
    return true;
}

// Asks an index which records a selection can admit (spec section 5, "Finding records
// by field"). An index helps when every condition must be met and one of them is that
// a name with an index equals some text: only the records the index holds for that
// text need reading. Returns false if no index helps; else the identifiers, as values.
static bool from_index(struct file file, struct text selection, struct text *identifiers) {
    static uint8_t name_bytes[100];
    struct text status = {};
    struct text answer = {};
    struct text entry = {};
    for (uint64_t index = 1; record_part(selection, 0, index, 0).length > 0; index++) {
        if (text_same(record_part(selection, 0, index, 1), TEXT("OR"))) {
            return false;
        }
    }
    for (uint64_t index = 1; record_part(selection, 0, index, 0).length > 0; index++) {
        struct builder name = {.bytes = name_bytes, .capacity = sizeof name_bytes};
        struct meaning meaning;
        if (!text_same(record_part(selection, 0, index, 3), TEXT("EQ")) ||
            !meaning_of(record_part(selection, 0, index, 2), &meaning) || !meaning.indexed ||
            meaning.number || meaning.derived.length > 0 || !text_same(file.server, storage)) {
            continue;
        }
        build_record(&name, TEXT("INDEX."));
        build_text(&name, file.name);
        build_number(&name, '.', meaning.field);
        struct file its_index = {{name_bytes + 4, name.length - 4}, file.owner, storage};
        ask_begin(TEXT("READ"), its_index);
        build_field(&ask, record_part(selection, 0, index, 4));
        if (!name.full && ask_send(its_index, &status, &answer)) {
            *identifiers =
                set_next(&answer, &entry) ? record_part(entry, 1, 0, 0) : (struct text){};
            return true;
        }
    }
    return false;
}

// Chooses the records a request acts on: those passed in by THEN if any, else those
// the records clause names, else those an index gives for the selection clause, else
// the whole file; then only those the selection clause admits, in the order the order
// clause gives.
static bool choose(const struct request *request, struct file file) {
    struct text records = request->records;
    struct text record = {};
    struct text status = {};
    struct text wanted = record_part(request->record, clause_records, 0, 0);
    struct text selection = record_part(request->record, clause_selection, 0, 0);
    bool bad = false;
    // The change to add to is the one the portions before were part of, if any.
    stream = record_part(request->record, clause_stream, 0, 0);
    carried = text_number(record_part(stream, 0, 2, 1));
    more.length = 0;
    struct text earlier = record_part(stream, 0, 2, 2);
    bool joining = earlier.length > 0 && earlier.length <= sizeof change_bytes;
    memcpy(change_bytes, joining ? earlier.bytes : (const uint8_t *)"NEW",
           joining ? earlier.length : 3);
    joined.length = joining ? earlier.length : 3;
    names = dictionary_of(file, names_bytes, sizeof names_bytes);
    in_hand = file;
    looked_count = 0;
    looked_pool.length = 0;
    work.length = 0;
    work.full = false;
    bool given = text_same(record_part(stream, 0, 5, 0), TEXT("GIVEN"));
    bool found =
        !given && records.length == 0 && wanted.length == 0 && from_index(file, selection, &wanted);
    if (given || (found && wanted.length == 0)) {
        // The records are those passed in, though this portion has none; or the index
        // holds no record for what the selection asks.
    } else if (records.length == 0 && wanted.length > 0) {
        ask_begin(TEXT("READ"), file);
        build_field(&ask, wanted);
        if (!ask_send(file, &status, &records)) {
            return false;
        }
        memcpy(work.bytes, records.bytes, records.length);
        records.bytes = work.bytes;
    } else if (records.length == 0) {
        // The file comes a part at a time; the reply says where to carry on from. For
        // a stream, one part is one portion, unless the records are to be put in
        // order, which takes them all.
        struct text size = record_part(request->record, clause_order, 0, 0).length == 0
                               ? record_part(stream, 0, 4, 0)
                               : (struct text){};
        for (struct text from = record_part(stream, 0, 3, 0), part = {};;) {
            ask_begin(TEXT("SCAN"), file);
            build_field(&ask, from);
            build_field(&ask, size);
            if (!ask_send(file, &status, &part)) {
                return false;
            }
            while (set_next(&part, &record)) {
                build_record(&work, record);
            }
            from = record_part(status, 2, 0, 0);
            if (from.length == 0 || from.length > sizeof more_bytes) {
                break;
            }
            memcpy(more_bytes, from.bytes, from.length);
            from.bytes = more_bytes;
            if (text_number(size) != 0) {
                more.length = from.length;
                break;
            }
        }
        records = built(&work);
    }
    chosen_count = 0;
    candidates = records;
    while (set_next(&records, &record)) {
        if (selected(record, selection, &bad) && chosen_count < most_chosen) {
            chosen[chosen_count++] = record;
        }
    }
    if (work.full || chosen_count == most_chosen) {
        return fail(TEXT("That is more records than can be worked on at once."));
    }
    return !bad && sort(record_part(request->record, clause_order, 0, 0));
}

// Begins a reply in this module's own memory: the first record, with a one-line message.
static void reply_begin(struct builder *reply) {
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    build_field(reply, (struct text){});
}

// Writes every chosen record to a file, each first changed by change if given.
static bool write_chosen(struct file to,
                         void (*change)(struct text record, const struct request *request),
                         const struct request *request) {
    struct text status = {};
    struct text answer = {};
    ask_begin(TEXT("WRITE"), to);
    build_field(&ask, (struct text){});
    build_field(&ask, joined);
    for (uint64_t index = 0; index < chosen_count; index++) {
        if (change != nullptr) {
            change(chosen[index], request);
        } else {
            build_record(&ask, chosen[index]);
        }
    }
    if (!ask_send(to, &status, &answer)) {
        return false;
    }
    change_from(status);
    return true;
}

// A file's name is a word, and words are in capitals.
static struct text capitals(struct text name) {
    static uint8_t bytes[64];
    name.length = name.length < sizeof bytes ? name.length : sizeof bytes;
    for (uint64_t at = 0; at < name.length; at++) {
        bytes[at] =
            name.bytes[at] >= 'a' && name.bytes[at] <= 'z' ? name.bytes[at] - 32 : name.bytes[at];
    }
    return (struct text){bytes, name.length};
}

// Makes a file, and for a structured one its dictionary, and the word that names it
// in the account's vocabulary (spec section 2, "File").
static bool create(struct text name, struct text kind) {
    static uint8_t dictionary_bytes[80];
    struct builder dictionary = {.bytes = dictionary_bytes, .capacity = sizeof dictionary_bytes};
    struct text status = {};
    struct text answer = {};
    struct text record = {};
    struct file file = {name, {}, storage};
    struct file vocabulary = {TEXT("VOCABULARY"), {}, storage};
    bool raw = text_same(kind, TEXT("RAW"));
    ask_begin(TEXT("CREATE"), file);
    build_field(&ask, raw ? kind : TEXT("STRUCTURED"));
    if (!ask_send(file, &status, &answer)) {
        return false;
    }
    if (!raw) {
        build_record(&dictionary, TEXT("DICT."));
        build_text(&dictionary, name);
        struct text set = built(&dictionary);
        set_next(&set, &record);
        file.name = record;
        ask_begin(TEXT("CREATE"), file);
        build_field(&ask, TEXT("STRUCTURED"));
        if (!ask_send(file, &status, &answer)) {
            return false;
        }
    }
    ask_begin(TEXT("WRITE"), vocabulary);
    build_field(&ask, (struct text){});
    build_field(&ask, joined);
    build_record(&ask, name);
    build_field(&ask, TEXT("FILE"));
    build_field(&ask, (struct text){});
    build_field(&ask, name);
    if (!ask_send(vocabulary, &status, &answer)) {
        return false;
    }
    change_from(status);
    return true;
}

// NAMES: for the shared reader. Replies with the dictionary's record for each value
// of field 2 that is a name in the dictionary of the file in field 1. If the
// dictionary says the file's identifiers are words (the name of field 0 has the type
// WORD), field 1 of the reply's first record says WORDS: such identifiers are kept in
// capitals, so that they match however they are typed.
void do_names(const struct request *request, struct builder *reply) {
    struct text wanted = record_part(request->record, 2, 0, 0);
    struct text entry = {};
    names = dictionary_of(file_from(record_part(request->record, 1, 0, 0)), names_bytes,
                          sizeof names_bytes);
    reply_begin(reply);
    for (struct text rest = names; set_next(&rest, &entry);) {
        if (text_number(record_part(entry, 1, 0, 0)) == 0 &&
            text_same(record_part(entry, 2, 0, 0), TEXT("WORD"))) {
            build_text(reply, TEXT("WORDS"));
            break;
        }
    }
    for (uint64_t index = 1; record_part(wanted, 0, index, 0).length > 0; index++) {
        struct text record = set_find(names, record_part(wanted, 0, index, 0));
        if (record.length > 0) {
            build_record(reply, record);
        }
    }
}

// How many values a field holds: one at least.
static uint64_t values_in(struct text field) {
    uint64_t count = 1;
    for (uint64_t at = 0; at < field.length; at++) {
        count += field.bytes[at] == value_mark ? 1 : 0;
    }
    return count;
}

// What a column of a table shows of a row: one value of the field its name stands
// for, as it is shown.
static struct text cell_of(struct text row, const struct meaning *column, uint64_t value) {
    struct text cell = record_part(value_of(row, column), 0, value, 0);
    return column->time && cell.length > 0 ? time_shown(cell) : cell;
}

// Makes each column of a table as wide as its dictionary says, or else as its widest
// value or its heading; in a later portion of a stream, as wide as the first portion
// made it, if that is wider. A table wider than whoever shows it has room for is then
// narrowed, its widest column giving way first, down to a few characters each.
static void fit(struct meaning *columns, uint64_t column_count, const struct text *rows,
                uint64_t row_count, uint64_t across, bool later) {
    uint64_t total = 2 * (column_count - 1);
    for (uint64_t column = 0; column < column_count; column++) {
        struct meaning *meaning = &columns[column];
        bool given = meaning->width != 0;
        for (uint64_t row = 0; !given && row < row_count; row++) {
            uint64_t values = values_in(value_of(rows[row], meaning));
            for (uint64_t value = 1; value <= values; value++) {
                uint64_t length = cell_of(rows[row], meaning, value).length;
                meaning->width = length > meaning->width ? length : meaning->width;
            }
        }
        uint64_t before = later ? text_number(record_part(stream, 0, 2, 3 + column)) : 0;
        meaning->width =
            meaning->heading.length > meaning->width ? meaning->heading.length : meaning->width;
        meaning->width = before > meaning->width ? before : meaning->width;
        total += meaning->width;
    }
    while (across > 0 && total > across) {
        struct meaning *widest = &columns[0];
        for (uint64_t column = 1; column < column_count; column++) {
            widest = columns[column].width > widest->width ? &columns[column] : widest;
        }
        if (widest->width <= 4) {
            break;
        }
        widest->width--;
        total--;
    }
}

// Adds a table's lines to a reply: the headings, unless they went with an earlier
// portion, and then each row. A row whose fields hold several values takes a line for
// each, the values one under another; numbers stand to the right of their column; an
// entry too long for its column is cut, and ends in a mark that says so.
static void lines(struct builder *reply, const struct meaning *columns, uint64_t column_count,
                  const struct text *rows, uint64_t row_count, bool headings) {
    for (uint64_t row = headings ? 0 : 1; row <= row_count; row++) {
        uint64_t deep = 1;
        for (uint64_t column = 0; row > 0 && column < column_count; column++) {
            uint64_t values = values_in(value_of(rows[row - 1], &columns[column]));
            deep = values > deep ? values : deep;
        }
        for (uint64_t value = 1; value <= deep; value++) {
            build_record(reply, (struct text){});
            for (uint64_t column = 0; column < column_count; column++) {
                const struct meaning *meaning = &columns[column];
                struct text cell =
                    row == 0 ? meaning->heading : cell_of(rows[row - 1], meaning, value);
                bool cut = cell.length > meaning->width && meaning->width > 0;
                uint64_t length = cut ? meaning->width - 1 : cell.length;
                bool right = meaning->number && row > 0;
                build_text(reply, column > 0 ? TEXT("  ") : (struct text){});
                for (uint64_t pad = length; right && pad < meaning->width; pad++) {
                    build_text(reply, TEXT(" "));
                }
                for (uint64_t at = 0; at < length; at++) {
                    // The parts of one value are shown with commas between them.
                    uint8_t byte = cell.bytes[at] == subvalue_mark ? ',' : cell.bytes[at];
                    build_text(reply, (struct text){&byte, 1});
                }
                build_text(reply, cut ? TEXT("~") : (struct text){});
                for (uint64_t pad = length + (cut ? 1 : 0); !right && pad < meaning->width; pad++) {
                    build_text(reply, TEXT(" "));
                }
            }
            // No spaces at the end of a line. Adding nothing brings the record's length
            // up to date.
            while (reply->length > 0 && reply->bytes[reply->length - 1] == ' ') {
                reply->length--;
            }
            build_text(reply, (struct text){});
            if (row == 0) {
                build_field(reply, TEXT("HEADING")); // the kind of line, for whoever shows it
            }
        }
    }
    if (reply->full) {
        reply_error(reply, TEXT("That is more than one reply can hold."));
    }
}

// LIST: shows the chosen records as a table: a column for each name of the names
// clause, or with none, for the identifier and every name in the dictionary.
void do_list(const struct request *request, struct builder *reply) {
    struct file file = file_from(record_part(request->record, clause_file, 0, 0));
    struct text wanted = record_part(request->record, clause_names, 0, 0);
    struct meaning columns[32];
    uint64_t column_count = 0;
    if (!choose(request, file)) {
        reply_error(reply, why);
        return;
    }
    for (uint64_t index = 1; column_count < 32; index++) {
        struct text name = record_part(wanted, 0, index, 0);
        struct text entry = {};
        if (wanted.length == 0) {
            // No names asked for: the identifier, then the dictionary's names in the
            // order of their fields, for as far as the fields have names.
            struct text rest = names;
            while (set_next(&rest, &entry) && name.length == 0) {
                if (text_number(record_part(entry, 1, 0, 0)) == column_count &&
                    record_part(entry, 9, 0, 0).length == 0) {
                    name = record_part(entry, 0, 0, 0);
                }
            }
            if (name.length == 0 && column_count == 0) {
                columns[column_count++] = (struct meaning){.heading = TEXT("ID")};
                continue;
            }
        }
        if (name.length == 0 && wanted.length == 0) {
            // And after them the derived names, as the dictionary has them.
            for (struct text rest = names; set_next(&rest, &entry) && column_count < 32;) {
                if (record_part(entry, 9, 0, 0).length > 0) {
                    meaning_of(record_part(entry, 0, 0, 0), &columns[column_count++]);
                }
            }
        }
        if (name.length == 0) {
            break;
        }
        if (!meaning_of(name, &columns[column_count++])) {
            reply_error(reply, why);
            return;
        }
    }
    // In a stream, the headings come with the first portion only, and the columns keep
    // the widths that portion gave them.
    static uint8_t widths_bytes[128];
    struct builder widths = {.bytes = widths_bytes, .capacity = sizeof widths_bytes};
    struct text position = record_part(stream, 0, 1, 0);
    bool later = text_same(position, TEXT("MORE")) || text_same(position, TEXT("LAST"));
    fit(columns, column_count, chosen, chosen_count,
        text_number(record_part(request->record, clause_across, 0, 0)), later);
    build_record(&widths, (struct text){});
    for (uint64_t column = 0; column < column_count; column++) {
        build_number(&widths, subvalue_mark, columns[column].width);
    }
    reply_begin(reply);
    reply_carry(reply, carried + chosen_count, (struct text){widths_bytes + 4, widths.length - 4});
    lines(reply, columns, column_count, chosen, chosen_count, !later);
}

// READ: shows each chosen record as it is: a line for each field that holds anything,
// under the name the dictionary gives the field, or else its number, and a line for
// each further value of it.
void do_read(const struct request *request, struct builder *reply) {
    struct file file = file_from(record_part(request->record, clause_file, 0, 0));
    if (!choose(request, file)) {
        reply_error(reply, why);
        return;
    }
    reply_begin(reply);
    reply_carry(reply, carried + chosen_count, (struct text){});
    for (uint64_t index = 0; index < chosen_count; index++) {
        struct text record = chosen[index];
        struct text labels[64];
        uint8_t numbers[64][8];
        uint64_t fields = 1;
        uint64_t wide = 0;
        for (uint64_t at = 0; at < record.length; at++) {
            fields += record.bytes[at] == field_mark ? 1 : 0;
        }
        fields = fields < 64 ? fields : 64;
        // What each field is called: the dictionary's name for it, or its number.
        for (uint64_t field = 1; field < fields; field++) {
            struct text entry = {};
            struct builder number = {.bytes = numbers[field], .capacity = sizeof numbers[field]};
            build_record(&number, (struct text){});
            build_number(&number, 0, field);
            labels[field] = (struct text){numbers[field] + 4, number.length - 4};
            for (struct text rest = names; set_next(&rest, &entry);) {
                if (record_part(entry, 1, 0, 0).length > 0 &&
                    text_number(record_part(entry, 1, 0, 0)) == field) {
                    labels[field] = record_part(entry, 0, 0, 0);
                    break;
                }
            }
            bool holds = record_part(record, field, 0, 0).length > 0;
            wide = holds && labels[field].length > wide ? labels[field].length : wide;
        }
        // And what the dictionary's derived names come to for it, after its fields.
        struct text derived_names[16];
        struct meaning derived[16];
        uint64_t derived_count = 0;
        struct text entry = {};
        for (struct text rest = names; set_next(&rest, &entry) && derived_count < 16;) {
            if (record_part(entry, 9, 0, 0).length > 0 &&
                meaning_of(record_part(entry, 0, 0, 0), &derived[derived_count])) {
                derived_names[derived_count] = record_part(entry, 0, 0, 0);
                wide = derived_names[derived_count].length > wide
                           ? derived_names[derived_count].length
                           : wide;
                derived_count++;
            }
        }
        if (index > 0) {
            build_record(reply, (struct text){});
        }
        build_record(reply, file.name);
        build_text(reply, TEXT(" "));
        build_text(reply, record_part(record, 0, 0, 0));
        build_field(reply, TEXT("HEADING"));
        for (uint64_t line = 1; line < fields + derived_count; line++) {
            struct text label = line < fields ? labels[line] : derived_names[line - fields];
            struct text held = line < fields ? record_part(record, line, 0, 0)
                                             : value_of(record, &derived[line - fields]);
            for (uint64_t value = 1; held.length > 0 && value <= values_in(held); value++) {
                struct text part = record_part(held, 0, value, 0);
                build_record(reply, value == 1 ? label : (struct text){});
                for (uint64_t pad = value == 1 ? label.length : 0; pad < wide + 2; pad++) {
                    build_text(reply, TEXT(" "));
                }
                for (uint64_t at = 0; at < part.length; at++) {
                    uint8_t byte = part.bytes[at] == subvalue_mark ? ',' : part.bytes[at];
                    build_text(reply, (struct text){&byte, 1});
                }
            }
        }
    }
    if (reply->full) {
        reply_error(reply, TEXT("That is more than one reply can hold."));
    }
}

// SELECT: produces the chosen records, for THEN, or with a target keeps them in the
// file the target names, making it if need be with a copy of this file's dictionary.
// With names, each record is produced as its identifier and then its value of each
// name, a field each: so derived names can be had as plain fields, by whoever asks.
void do_select(const struct request *request, struct builder *reply) {
    static uint8_t picked_bytes[8 << 20];
    struct builder picked = {.bytes = picked_bytes, .capacity = sizeof picked_bytes};
    struct file file = file_from(record_part(request->record, clause_file, 0, 0));
    struct text target = record_part(request->record, clause_target, 0, 0);
    struct text wanted = record_part(request->record, clause_names, 0, 0);
    struct meaning picks[64];
    uint64_t pick_count = 0;
    if (!choose(request, file)) {
        reply_error(reply, why);
        return;
    }
    for (; pick_count < 64 && record_part(wanted, 0, pick_count + 1, 0).length > 0; pick_count++) {
        if (!meaning_of(record_part(wanted, 0, pick_count + 1, 0), &picks[pick_count])) {
            reply_error(reply, why);
            return;
        }
    }
    for (uint64_t index = 0; pick_count > 0 && index < chosen_count; index++) {
        uint64_t start = picked.length;
        build_record(&picked, record_part(chosen[index], 0, 0, 0));
        for (uint64_t pick = 0; pick < pick_count; pick++) {
            build_field(&picked, value_of(chosen[index], &picks[pick]));
        }
        chosen[index] = (struct text){picked.bytes + start + 4, picked.length - start - 4};
    }
    if (picked.full) {
        reply_error(reply, TEXT("That is more records than can be worked on at once."));
        return;
    }
    reply_begin(reply);
    if (target.length == 0) {
        reply_carry(reply, carried + chosen_count, (struct text){});
        for (uint64_t index = 0; index < chosen_count; index++) {
            build_record(reply, chosen[index]);
        }
        return;
    }
    struct file to = file_from(target);
    struct text status = {};
    struct text answer = {};
    ask_begin(TEXT("SCAN"), to);
    if (!ask_send(to, &status, &answer)) {
        // The target is not a file yet: make it, and give it this file's names.
        to.name = capitals(to.name);
        static uint8_t dictionary_bytes[80];
        struct builder dictionary = {.bytes = dictionary_bytes,
                                     .capacity = sizeof dictionary_bytes};
        struct text record = {};
        struct text rest = names;
        build_record(&dictionary, TEXT("DICT."));
        build_text(&dictionary, to.name);
        struct text set = built(&dictionary);
        set_next(&set, &record);
        struct file its_names = {record, {}, storage};
        if (!create(to.name, (struct text){})) {
            reply_error(reply, why);
            return;
        }
        ask_begin(TEXT("WRITE"), its_names);
        while (set_next(&rest, &record)) {
            build_record(&ask, record);
        }
        if (names.length > 0 && !ask_send(its_names, &status, &answer)) {
            reply_error(reply, why);
            return;
        }
    }
    if (!write_chosen(to, nullptr, request)) {
        reply_error(reply, why);
        return;
    }
    build_count(reply, carried + chosen_count, TEXT("record"), TEXT(" selected"));
    reply_carry(reply, carried + chosen_count, (struct text){});
}

// Shows a table of the chosen records group by group, for a sentence that counts or
// totals BY some names: a row for each run of records alike in those names, with how
// many they are or the total of each name wanted, and a last row for them all. The
// records come in the order of those names (see choose), so those of a group lie
// together.
static void tally(const struct request *request, struct builder *reply, struct text wanted) {
    static uint8_t rows_bytes[1 << 20];
    struct builder rows = {.bytes = rows_bytes, .capacity = sizeof rows_bytes};
    struct text order = record_part(request->record, clause_order, 0, 0);
    struct meaning columns[32];
    struct meaning summed[16];
    // Of the group in hand and of them all: how many records, then the total of each name.
    int64_t totals[2][17];
    uint64_t keys = 0;
    uint64_t sums = 0;
    uint64_t row_count = 0;
    memset(totals, 0, sizeof totals);
    for (; keys < 8 && record_part(order, 0, keys + 1, 0).length > 0; keys++) {
        if (!meaning_of(record_part(order, 0, keys + 1, 1), &columns[keys])) {
            reply_error(reply, why);
            return;
        }
    }
    for (; sums < 16 && record_part(wanted, 0, sums + 1, 0).length > 0; sums++) {
        if (!meaning_of(record_part(wanted, 0, sums + 1, 0), &summed[sums])) {
            reply_error(reply, why);
            return;
        }
    }
    // What is shown of the tallies: how many, if no name is totalled, else each total.
    uint64_t first = sums == 0 ? 0 : 1;
    for (uint64_t record = 0; record <= chosen_count; record++) {
        bool ends = record == chosen_count;
        for (uint64_t key = 0; record > 0 && !ends && key < keys; key++) {
            ends = !text_same(value_of(chosen[record], &columns[key]),
                              value_of(chosen[record - 1], &columns[key]));
        }
        // A group has ended: its row is written; and after the last group, the row
        // for them all.
        for (uint64_t all = 0; ends && record > 0 && all <= (record == chosen_count ? 1 : 0);
             all++) {
            uint64_t start = rows.length;
            build_record(&rows, (struct text){});
            for (uint64_t key = 0; key < keys; key++) {
                build_field(&rows, all == 0   ? value_of(chosen[record - 1], &columns[key])
                                   : key == 0 ? TEXT("Total")
                                              : (struct text){});
            }
            for (uint64_t tallied = first; tallied <= sums; tallied++) {
                build_amount(&rows, field_mark,
                             totals[all][tallied] * (tallied == 0 ? amount_unit : 1));
            }
            memset(totals[all], 0, sizeof totals[all]);
            spare[row_count++] = (struct text){rows.bytes + start + 4, rows.length - start - 4};
        }
        for (uint64_t tallied = 0; record < chosen_count && tallied <= sums; tallied++) {
            int64_t found = tallied == 0 ? 1 : 0;
            struct text field =
                tallied == 0 ? (struct text){} : value_of(chosen[record], &summed[tallied - 1]);
            for (uint64_t value = 1; record_part(field, 0, value, 0).length > 0; value++) {
                found += text_amount(record_part(field, 0, value, 0));
            }
            totals[0][tallied] += found;
            totals[1][tallied] += found;
        }
    }
    // The table's columns: the names the groups are made by, where the rows have them,
    // then what was counted or totalled.
    for (uint64_t key = 0; key < keys; key++) {
        columns[key].field = key + 1;
        columns[key].derived = (struct text){};
    }
    for (uint64_t tallied = first; tallied <= sums; tallied++) {
        columns[keys + tallied - first] = (struct meaning){
            .field = keys + 1 + tallied - first,
            .number = true,
            .heading = tallied == 0 ? TEXT("Records") : summed[tallied - 1].heading,
        };
    }
    if (rows.full || row_count >= most_chosen) {
        reply_error(reply, TEXT("That is more groups than can be shown at once."));
        return;
    }
    fit(columns, keys + sums + 1 - first, spare, row_count,
        text_number(record_part(request->record, clause_across, 0, 0)), false);
    reply_begin(reply);
    reply_carry(reply, carried + chosen_count, (struct text){});
    lines(reply, columns, keys + sums + 1 - first, spare, row_count, true);
}

// COUNT: says how many records were chosen; or BY some names, how many in each group.
void do_count(const struct request *request, struct builder *reply) {
    struct file file = file_from(record_part(request->record, clause_file, 0, 0));
    if (!choose(request, file)) {
        reply_error(reply, why);
        return;
    }
    if (record_part(request->record, clause_order, 0, 0).length > 0) {
        tally(request, reply, (struct text){});
        return;
    }
    reply_begin(reply);
    build_count(reply, carried + chosen_count, TEXT("record"), (struct text){});
    reply_carry(reply, carried + chosen_count, (struct text){});
}

// SUM: totals each name of the names clause over the chosen records; or BY some names,
// over each group of them.
void do_sum(const struct request *request, struct builder *reply) {
    struct file file = file_from(record_part(request->record, clause_file, 0, 0));
    struct text wanted = record_part(request->record, clause_names, 0, 0);
    if (!choose(request, file)) {
        reply_error(reply, why);
        return;
    }
    if (record_part(request->record, clause_order, 0, 0).length > 0) {
        tally(request, reply, wanted);
        return;
    }
    // In a stream, each name's total so far is carried from portion to portion.
    static uint8_t totals_bytes[256];
    struct builder totals = {.bytes = totals_bytes, .capacity = sizeof totals_bytes};
    build_record(&totals, (struct text){});
    reply_begin(reply);
    for (uint64_t index = 1; record_part(wanted, 0, index, 0).length > 0; index++) {
        struct meaning meaning;
        int64_t total = text_amount(record_part(stream, 0, 2, 2 + index));
        if (!meaning_of(record_part(wanted, 0, index, 0), &meaning)) {
            reply_error(reply, why);
            return;
        }
        for (uint64_t record = 0; record < chosen_count; record++) {
            struct text field = value_of(chosen[record], &meaning);
            for (uint64_t value = 1; record_part(field, 0, value, 0).length > 0; value++) {
                total += text_amount(record_part(field, 0, value, 0));
            }
        }
        build_text(reply, index > 1 ? TEXT("  ") : (struct text){});
        build_amount(reply, 0, total);
        build_amount(&totals, subvalue_mark, total);
    }
    reply_carry(reply, carried + chosen_count, (struct text){totals_bytes + 4, totals.length - 4});
}

// CREATE: makes a file for each identifier of the records clause, of the kind the
// parameter KIND says: STRUCTURED unless it is RAW.
void do_create(const struct request *request, struct builder *reply) {
    struct text wanted = record_part(request->record, clause_records, 0, 0);
    struct text kind = parameter_kind;
    uint64_t count = 0;
    memcpy(change_bytes, "NEW", 3);
    joined.length = 3;
    for (; record_part(wanted, 0, count + 1, 0).length > 0; count++) {
        if (!create(capitals(record_part(wanted, 0, count + 1, 0)), kind)) {
            reply_error(reply, why);
            return;
        }
    }
    reply_begin(reply);
    build_count(reply, count, TEXT("file"), TEXT(" created"));
}

// Adds to the request being written a record with every name of the names clause
// set to the target.
static void set_names(struct text record, const struct request *request) {
    static uint8_t stage_bytes[2][1 << 20];
    struct text wanted = record_part(request->record, clause_names, 0, 0);
    struct text target = record_part(request->record, clause_target, 0, 0);
    for (uint64_t index = 1; record_part(wanted, 0, index, 0).length > 0; index++) {
        struct builder stage = {.bytes = stage_bytes[index % 2], .capacity = sizeof stage_bytes[0]};
        struct meaning meaning = {};
        meaning_of(record_part(wanted, 0, index, 0), &meaning);
        build_record(&stage, (struct text){});
        build_changed(&stage, record, meaning.field, 0, 0, target);
        struct text set = built(&stage);
        set_next(&set, &record);
    }
    build_record(&ask, record);
}

// NEW: makes one record by asking for it a name at a time: each name of the dictionary
// that stands for a field, in the order of the fields. An answer comes back as one
// more piece of quoted text on the end of the sentence (the text clause), which the
// shared reader and the terminal see to; when there is one for every name the record
// is written. Its identifier is the one the sentence gives, or else one more than the
// greatest number any record of the file has, which the first question puts on the
// sentence.
void do_new(const struct request *request, struct builder *reply) {
    static uint8_t stage_bytes[2][1 << 16];
    struct file file = file_from(record_part(request->record, clause_file, 0, 0));
    struct text given = record_part(request->record, clause_records, 1, 0);
    struct text texts = record_part(request->record, clause_text, 0, 0);
    struct text fields[32];
    struct meaning meanings[32];
    uint8_t number_bytes[32];
    struct builder number = {.bytes = number_bytes, .capacity = sizeof number_bytes};
    uint64_t field_count = 0;
    uint64_t greatest = 0;
    struct text entry = {};
    if (!choose(request, file)) {
        reply_error(reply, why);
        return;
    }
    for (uint64_t field = 1; field < 64 && field_count < 32; field++) {
        for (struct text rest = names; set_next(&rest, &entry);) {
            if (record_part(entry, 9, 0, 0).length == 0 && record_part(entry, 1, 0, 0).length > 0 &&
                text_number(record_part(entry, 1, 0, 0)) == field &&
                meaning_of(record_part(entry, 0, 0, 0), &meanings[field_count])) {
                fields[field_count++] = record_part(entry, 0, 0, 0);
                break;
            }
        }
    }
    for (uint64_t index = 0; index < chosen_count; index++) {
        uint64_t numbered = text_number(record_part(chosen[index], 0, 0, 0));
        greatest = numbered > greatest ? numbered : greatest;
    }
    if (field_count == 0 ||
        (given.length > 0 ? chosen_count > 0 : chosen_count > 0 && greatest == 0)) {
        reply_error(reply,
                    field_count == 0
                        ? TEXT("The file's fields have no names yet: HELP NAMES says how.")
                    : given.length > 0
                        ? TEXT("There is such a record already: SET changes it.")
                        : TEXT("Say what to call the record: NEW, the file, then its identifier."));
        return;
    }
    build_record(&number, (struct text){});
    build_number(&number, 0, greatest + 1);
    struct text identifier =
        given.length > 0 ? given : (struct text){number_bytes + 4, number.length - 4};
    uint64_t answered = texts.length == 0 ? 0 : values_in(texts);
    if (answered < field_count) {
        *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
        build_record(reply, TEXT("ASK"));
        build_field(reply, meanings[answered].heading);
        build_text(reply, answered == 0 ? TEXT("? (Enter leaves one empty; Control+C gives up)")
                                        : TEXT("?"));
        build_field(reply, TEXT("TEXT"));
        build_field(reply, given.length == 0 && answered == 0 ? identifier : (struct text){});
        return;
    }
    // The record is put together a field at a time, each on the last.
    struct text record = identifier;
    for (uint64_t index = 0; index < field_count; index++) {
        struct builder stage = {.bytes = stage_bytes[index % 2], .capacity = sizeof stage_bytes[0]};
        struct text answer = record_part(texts, 0, index + 1, 0);
        build_record(&stage, (struct text){});
        build_changed(&stage, record, meanings[index].field, 0, 0,
                      text_same(answer, TEXT(" ")) ? (struct text){} : answer);
        struct text set = built(&stage);
        set_next(&set, &record);
    }
    struct text status = {};
    struct text answer = {};
    ask_begin(TEXT("WRITE"), file);
    build_field(&ask, (struct text){});
    build_field(&ask, joined);
    build_record(&ask, record);
    if (!ask_send(file, &status, &answer)) {
        reply_error(reply, why);
        return;
    }
    reply_begin(reply);
    build_text(reply, file.name);
    build_text(reply, TEXT(" "));
    build_text(reply, identifier);
    build_text(reply, TEXT(" made"));
}

// SET: writes the target into each name of the names clause, in the chosen records
// and in a new record for each identifier of the records clause that has none.
void do_set(const struct request *request, struct builder *reply) {
    struct file file = file_from(record_part(request->record, clause_file, 0, 0));
    struct text wanted = record_part(request->record, clause_records, 0, 0);
    struct text names_wanted = record_part(request->record, clause_names, 0, 0);
    if (!choose(request, file)) {
        reply_error(reply, why);
        return;
    }
    for (uint64_t index = 1; record_part(names_wanted, 0, index, 0).length > 0; index++) {
        struct meaning meaning;
        if (!meaning_of(record_part(names_wanted, 0, index, 0), &meaning)) {
            reply_error(reply, why);
            return;
        }
        if (meaning.derived.length > 0 || meaning.field == 0) {
            reply_error(reply,
                        meaning.derived.length > 0
                            ? TEXT("That name is worked out from other data: it cannot be set.")
                            : TEXT("A record's identifier cannot be set."));
            return;
        }
    }
    for (uint64_t index = 1; record_part(wanted, 0, index, 0).length > 0; index++) {
        struct text identifier = record_part(wanted, 0, index, 0);
        bool found = false;
        for (uint64_t record = 0; record < chosen_count && !found; record++) {
            found = text_same(record_part(chosen[record], 0, 0, 0), identifier);
        }
        if (!found && chosen_count < most_chosen && request->records.length == 0 &&
            record_part(request->record, clause_selection, 0, 0).length == 0) {
            chosen[chosen_count++] = identifier;
        }
    }
    if (!write_chosen(file, set_names, request)) {
        reply_error(reply, why);
        return;
    }
    reply_begin(reply);
    build_count(reply, carried + chosen_count, TEXT("record"), TEXT(" set"));
    reply_carry(reply, carried + chosen_count, (struct text){});
}

// COPY: writes the chosen records to the file the target names. Asked to check, it
// asks the module that serves the target, if that is not the storage engine, what the
// write would do that the user should agree to first: that module's operation CHECK,
// given the records. A module that has no such operation has nothing to ask.
void do_copy(const struct request *request, struct builder *reply) {
    struct file file = file_from(record_part(request->record, clause_file, 0, 0));
    struct file to = file_from(record_part(request->record, clause_target, 0, 0));
    if (record_part(request->record, clause_check, 0, 0).length > 0) {
        struct text status = {};
        struct text answer = {};
        reply_begin(reply);
        if (text_same(to.server, storage) || !choose(request, file)) {
            return;
        }
        ask_begin(TEXT("CHECK"), to);
        for (uint64_t index = 0; index < chosen_count; index++) {
            build_record(&ask, chosen[index]);
        }
        if (ask_send(to, &status, &answer)) {
            build_text(reply, record_part(status, 1, 0, 0));
            build_field(reply, record_part(status, 2, 0, 0));
        }
        return;
    }
    if (!choose(request, file) || !write_chosen(to, nullptr, request)) {
        reply_error(reply, why);
        return;
    }
    reply_begin(reply);
    build_count(reply, carried + chosen_count, TEXT("record"), TEXT(" copied"));
    reply_carry(reply, carried + chosen_count, (struct text){});
}

// DELETE: removes the chosen records; or, with no records clause, selection or
// records passed in, the whole file, its dictionary and its word. Asked to check, it
// says what it would do and, in field 2 of the reply, how many records that is.
void do_delete(const struct request *request, struct builder *reply) {
    static uint8_t dictionary_bytes[80];
    struct builder dictionary = {.bytes = dictionary_bytes, .capacity = sizeof dictionary_bytes};
    struct file file = file_from(record_part(request->record, clause_file, 0, 0));
    struct file vocabulary = {TEXT("VOCABULARY"), {}, storage};
    struct text status = {};
    struct text answer = {};
    struct text record = {};
    bool whole = request->records.length == 0 &&
                 record_part(request->record, clause_records, 0, 0).length == 0 &&
                 record_part(request->record, clause_selection, 0, 0).length == 0;
    bool check = record_part(request->record, clause_check, 0, 0).length > 0;
    if (!choose(request, file)) {
        reply_error(reply, why);
        return;
    }
    reply_begin(reply);
    if (check) {
        build_text(reply, TEXT("Delete "));
        if (whole) {
            build_text(reply, TEXT("the whole file "));
        } else {
            build_count(reply, chosen_count, TEXT("record"), TEXT(" from "));
        }
        build_text(reply, file.name);
        build_text(reply, TEXT("?"));
        build_number(reply, field_mark, whole ? UINT32_MAX : chosen_count);
        return;
    }
    if (whole) {
        build_record(&dictionary, TEXT("DICT."));
        build_text(&dictionary, file.name);
        struct text set = built(&dictionary);
        set_next(&set, &record);
        struct file its_names = {record, file.owner, storage};
        ask_begin(TEXT("DROP"), file);
        if (!ask_send(file, &status, &answer)) {
            reply_error(reply, why);
            return;
        }
        ask_begin(TEXT("DROP"), its_names);
        ask_send(its_names, &status, &answer); // a raw file has no dictionary to drop
        ask_begin(TEXT("DELETE"), vocabulary);
        build_field(&ask, file.name);
        ask_send(vocabulary, &status, &answer);
        build_text(reply, file.name);
        build_text(reply, TEXT(" deleted"));
        return;
    }
    ask_begin(TEXT("DELETE"), file);
    build_field(&ask, (struct text){});
    for (uint64_t index = 0; index < chosen_count; index++) {
        build_part(&ask, index > 0 ? value_mark : 0, record_part(chosen[index], 0, 0, 0));
    }
    build_field(&ask, (struct text){});
    build_field(&ask, joined);
    if (chosen_count > 0 && !ask_send(file, &status, &answer)) {
        reply_error(reply, why);
        return;
    }
    build_count(reply, carried + chosen_count, TEXT("record"), TEXT(" deleted"));
    reply_carry(reply, carried + chosen_count, (struct text){});
}
