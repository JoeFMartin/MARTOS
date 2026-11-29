#include "changes.h"
#include "declared.h"
#include "index.h"

static const struct text counts = {(const uint8_t *)"NEXT", 4};
static const struct text last = {(const uint8_t *)"LAST", 4};

static uint64_t changes_at; // the heading of CHANGES
static uint64_t old_at;     // the heading of OLDVALUES
static uint64_t change;     // the change being added to
static uint64_t noted;      // how many old values it has
static uint64_t held;       // and how many bytes they take

// What the record NEXT holds: the number the next change gets, the oldest change
// that may still be kept, and how many bytes all the old values kept take.
static uint64_t next;
static uint64_t oldest;
static uint64_t total;

// Reads one record of a file into scratch memory, and returns it.
static struct text fetch(uint64_t file, struct text identifier, uint64_t half, uint64_t *version) {
    struct builder found = {.bytes = storage_scratch + half * scratch_bytes,
                            .capacity = scratch_bytes};
    struct text set = {};
    struct text record = {};
    *version = 0;
    if (file_get(file, identifier, &found, version) == fine && !found.full) {
        set = built(&found);
        set_next(&set, &record);
    }
    return record;
}

// Reads a change's record by its number.
static struct text numbered(uint64_t number, uint64_t *version) {
    uint8_t bytes[32];
    struct builder place = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&place, (struct text){});
    build_number(&place, 0, number);
    return fetch(changes_at, (struct text){bytes + 4, place.length - 4}, 0, version);
}

// Writes the identifier of an old value: the change's number, a dot, and its place.
static void build_place(struct builder *builder, uint64_t number, uint64_t place) {
    build_record(builder, (struct text){});
    build_number(builder, 0, number);
    build_number(builder, '.', place);
}

// Finds the two files and reads the counts. Returns false if this disk has no such files.
static bool found(void) {
    uint64_t version = 0;
    changes_at = storage_file(TEXT("SYSTEM CHANGES"));
    old_at = storage_file(TEXT("SYSTEM OLDVALUES"));
    if (changes_at == 0 || old_at == 0) {
        return false;
    }
    struct text record = fetch(changes_at, counts, 0, &version);
    next = text_number(record_part(record, 1, 0, 0));
    oldest = text_number(record_part(record, 2, 0, 0));
    total = text_number(record_part(record, 3, 0, 0));
    next = next == 0 ? 1 : next;
    oldest = oldest == 0 ? 1 : oldest;
    return true;
}

static enum outcome counts_keep(void) {
    uint8_t bytes[96];
    struct builder record = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&record, counts);
    build_number(&record, field_mark, next);
    build_number(&record, field_mark, oldest);
    build_number(&record, field_mark, total);
    return file_put(changes_at, (struct text){bytes + 4, record.length - 4}, 0);
}

bool change_begin(uint64_t named) {
    uint64_t version = 0;
    if (!found()) {
        return false;
    }
    struct text existing = named == 0 ? (struct text){} : numbered(named, &version);
    change = existing.length > 0 ? named : next++;
    noted = text_number(record_part(existing, 4, 0, 0));
    held = text_number(record_part(existing, 6, 0, 0));
    return true;
}

// An old value is a raw record: its place, then the file's listing, the record's
// identifier, the version the change left the record at (0 if it removed it), E if
// the record existed before or A if it was absent, and last the old record itself.
enum outcome change_note(struct text listing, struct text identifier, uint64_t file,
                         bool removing) {
    struct builder saved = {.bytes = storage_scratch + scratch_bytes, .capacity = scratch_bytes};
    uint64_t version = 0;
    struct text present = fetch(file, identifier, 0, &version);
    build_place(&saved, change, ++noted);
    build_field(&saved, listing);
    build_field(&saved, identifier);
    build_number(&saved, field_mark, removing ? 0 : version + 1);
    build_field(&saved, version == 0 ? TEXT("A") : TEXT("E"));
    build_field(&saved, present);
    if (saved.full) {
        return failed; // the record is too long for its old value to be kept
    }
    held += saved.length;
    total += saved.length;
    return file_put(old_at, (struct text){saved.bytes + 4, saved.length - 4}, 0);
}

// Forgets a change, given its record, and the old values kept for it.
static void forget(struct text listed) {
    uint8_t bytes[64];
    struct builder place = {.bytes = bytes, .capacity = sizeof bytes};
    uint64_t number = text_number(record_part(listed, 0, 0, 0));
    uint64_t count = text_number(record_part(listed, 4, 0, 0));
    uint64_t size = text_number(record_part(listed, 6, 0, 0));
    total -= size < total ? size : total;
    for (uint64_t index = 1; index <= count; index++) {
        place.length = 0;
        build_place(&place, number, index);
        file_remove(old_at, (struct text){bytes + 4, place.length - 4}, 0);
    }
    place.length = 0;
    build_record(&place, (struct text){});
    build_number(&place, 0, number);
    file_remove(changes_at, (struct text){bytes + 4, place.length - 4}, 0);
}

// Says whether a change is the request's account's, or the account is the system's.
static bool own(const struct request *request, struct text listed) {
    return text_same(request->account, system_account) ||
           text_same(record_part(listed, 2, 0, 0), request->account);
}

enum outcome change_purge(const struct request *request, uint64_t number) {
    uint64_t version = 0;
    struct text listed = found() ? numbered(number, &version) : (struct text){};
    if (listed.length == 0 || !own(request, listed)) {
        return absent;
    }
    forget(listed);
    return counts_keep();
}

enum outcome change_end(const struct request *request, uint64_t *number) {
    constexpr uint64_t most_at_once = 8; // so that no one request has too much to forget
    uint8_t bytes[256];
    uint8_t ask_bytes[32];
    struct builder listed = {.bytes = bytes, .capacity = sizeof bytes};
    struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
    struct text why = {};
    uint64_t version = 0;
    build_record(&ask, TEXT("TIME"));
    struct text answer = module_call(TEXT("CORE"), built(&ask));
    reply_failed(&answer, &why);
    struct text now = record_part(set_find(answer, TEXT("TIME")), 2, 0, 0);
    build_record(&listed, (struct text){});
    build_number(&listed, 0, change);
    build_field(&listed, now);
    build_field(&listed, request->account);
    build_field(&listed, record_part(request->record, 1, 1, 0));
    build_number(&listed, field_mark, noted);
    build_field(&listed, (struct text){});
    build_number(&listed, field_mark, held);
    *number = change;
    if (file_put(changes_at, (struct text){bytes + 4, listed.length - 4}, 0) != fine) {
        return failed;
    }
    // The oldest changes go once they are too old or the old values take too much room.
    for (uint64_t gone = 0; gone < most_at_once && oldest < change; oldest++) {
        struct text old = numbered(oldest, &version);
        if (old.length == 0) {
            continue;
        }
        if (total <= parameter_undospace * 1024 &&
            text_number(record_part(old, 1, 0, 0)) + parameter_undoseconds >= text_number(now)) {
            break;
        }
        forget(old);
        gone++;
    }
    return counts_keep();
}

// Reads the account's latest change that has not been undone, or returns nothing.
static struct text latest(const struct request *request, uint64_t *version) {
    for (uint64_t number = next; number > oldest; number--) {
        struct text record = numbered(number - 1, version);
        if (record.length > 0 && !text_same(record_part(record, 5, 0, 0), TEXT("YES")) &&
            own(request, record)) {
            return record;
        }
    }
    return (struct text){};
}

// Returns the part of a raw record after so many field marks.
static struct text after_marks(struct text record, uint64_t marks) {
    uint64_t at = 0;
    for (; at < record.length && marks > 0; at++) {
        marks -= record.bytes[at] == field_mark ? 1 : 0;
    }
    return (struct text){record.bytes + at, record.length - at};
}

bool change_undo(const struct request *request, struct text number, struct builder *reply) {
    uint8_t bytes[300];
    struct builder place = {.bytes = bytes, .capacity = 64};
    struct builder listed = {.bytes = bytes + 64, .capacity = sizeof bytes - 64};
    uint64_t version = 0;
    struct text record = !found()                  ? (struct text){}
                         : text_same(number, last) ? latest(request, &version)
                                                   : fetch(changes_at, number, 0, &version);
    if (record.length == 0 || !own(request, record) || text_same(number, counts)) {
        reply_error(reply, TEXT("There is no such change of yours."));
        return false;
    }
    if (text_same(record_part(record, 5, 0, 0), TEXT("YES"))) {
        reply_error(reply, TEXT("That change has been undone already."));
        return false;
    }
    // The change's own record, with YES in field 5, for when the undoing is done.
    build_record(&listed, (struct text){});
    build_changed(&listed, record, 5, 0, 0, TEXT("YES"));
    uint64_t which = text_number(record_part(record, 0, 0, 0));
    uint64_t count = text_number(record_part(record, 4, 0, 0));
    // First see that every record is as the change left it; then put each back, the
    // last changed first.
    for (int pass = 0; pass < 2; pass++) {
        for (uint64_t index = count; index >= 1; index--) {
            place.length = 0;
            build_place(&place, which, index);
            struct text old =
                fetch(old_at, (struct text){place.bytes + 4, place.length - 4}, 1, &version);
            struct text identifier = record_part(old, 2, 0, 0);
            struct text its_file = storage_listed(record_part(old, 1, 0, 0));
            uint64_t file = text_number(record_part(its_file, 1, 0, 0));
            uint64_t left_at = text_number(record_part(old, 3, 0, 0));
            bool existed = text_same(record_part(old, 4, 0, 0), TEXT("E"));
            if (old.length == 0 || file == 0) {
                reply_error(reply, TEXT("The old values of that change are no longer kept."));
                return false;
            }
            if (pass == 0) {
                fetch(file, identifier, 0, &version);
                if (version != left_at) {
                    reply_error(reply, record_part(old, 1, 0, 0));
                    build_text(reply, TEXT(" "));
                    build_text(reply, identifier);
                    build_text(reply,
                               TEXT(" has been changed since, so the change cannot be undone."));
                    return false;
                }
                continue;
            }
            struct indexes indexes = index_of(record_part(old, 1, 0, 0), its_file);
            if (existed ? index_put(&indexes, file, after_marks(old, 5), 0) != fine
                        : index_remove(&indexes, file, identifier, 0) == failed) {
                reply_error(reply, TEXT("The disk failed, or is full."));
                return false;
            }
        }
    }
    if (file_put(changes_at, (struct text){listed.bytes + 4, listed.length - 4}, 0) != fine) {
        reply_error(reply, TEXT("The disk failed, or is full."));
        return false;
    }
    return true;
}

enum outcome change_latest(const struct request *request, struct builder *to, uint64_t *version) {
    struct text record = found() ? latest(request, version) : (struct text){};
    if (record.length == 0) {
        return absent;
    }
    build_record(to, last);
    build_field(to, after_marks(record, 1));
    return fine;
}
