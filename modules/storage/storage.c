// The storage engine's operations (spec section 5). Every request names a file in
// field 1. The file belongs to the account the request is made for, unless a second
// value of field 1 names another account: then the file must be one that account
// shares, or the request must be made for the system account. A request is carried
// out completely or not at all.
#include "blocks.h"
#include "changes.h"
#include "declared.h"
#include "file.h"
#include "index.h"

// Where READ and SCAN write their replies. The first record of such a reply lists
// what follows it, so it is written last, into the room left before the records.
constexpr uint64_t head_room = 65536;
static uint8_t head_bytes[head_room];
uint8_t storage_scratch[2 * scratch_bytes]; // also where READ and SCAN write their replies
static struct builder head;
static struct builder records;

const struct text system_account = {(const uint8_t *)"SYSTEM", 6};

static void begin_reply(void) {
    head = (struct builder){.bytes = head_bytes, .capacity = head_room - 32};
    records = (struct builder){.bytes = storage_scratch + head_room,
                               .capacity = sizeof storage_scratch - head_room};
    build_record(&head, TEXT("OK"));
    build_field(&head, (struct text){});
}

// Leaves in a reply being written only what the account may see of a file of the
// engine's own: of the changes, its own and never the counter; of the list of files,
// those whose identifiers begin with its name. The system account sees them all. The
// versions in the first record are kept in step.
static void own_only(const struct request *request, bool files) {
    static uint8_t version_bytes[head_room];
    struct builder versions = {.bytes = version_bytes, .capacity = sizeof version_bytes};
    struct text all = built(&records);
    struct text status = {};
    struct text record = {};
    struct text head_set = built(&head);
    bool everything = text_same(request->account, system_account);
    set_next(&head_set, &status);
    struct text next = record_part(status, 2, 0, 0);
    build_record(&versions, TEXT("OK"));
    build_field(&versions, (struct text){});
    records.length = 0;
    for (uint64_t index = 1; set_next(&all, &record); index++) {
        struct text identifier = record_part(record, 0, 0, 0);
        struct text account = request->account;
        bool own = files ? identifier.length > account.length &&
                               identifier.bytes[account.length] == ' ' &&
                               text_same((struct text){identifier.bytes, account.length}, account)
                         : text_same(record_part(record, 2, 0, 0), account);
        if (!text_same(identifier, TEXT("NEXT")) && (everything || own)) {
            version_add(&versions, text_number(record_part(status, 1, index, 0)));
            // The records only ever move towards the start, so this copies safely.
            uint8_t *to = records.bytes + records.length;
            for (uint64_t at = 0; at < record.length + 4; at++) {
                to[at] = (record.bytes - 4)[at];
            }
            records.length += record.length + 4;
        }
    }
    if (next.length > 0) {
        build_field(&versions, next);
    }
    memcpy(head.bytes, versions.bytes, versions.length);
    head.length = versions.length;
}

static void end_reply(struct builder *reply) {
    uint8_t *start = storage_scratch + head_room - head.length;
    memcpy(start, head.bytes, head.length);
    *reply = (struct builder){.bytes = start,
                              .capacity = head.length + records.length,
                              .length = head.length + records.length};
}

// The account that owns a request's file.
static struct text owner(const struct request *request) {
    struct text named = record_part(request->record, 1, 2, 0);
    return named.length > 0 ? named : request->account;
}

// Every file is a record in one file of the engine's own: the identifier is the
// owning account, a space and the file's name; field 1 is the block of the file's
// heading, field 2 its kind, and field 3 is ALL if every account may read it.
// Returns that record for a request's file; with no block given, just its identifier.
static struct text listing(const struct request *request, uint64_t file) {
    static uint8_t bytes[2200];
    struct builder builder = {.bytes = bytes, .capacity = sizeof bytes};
    struct text set = {};
    struct text record = {};
    build_record(&builder, owner(request));
    build_text(&builder, TEXT(" "));
    build_text(&builder, record_part(request->record, 1, 1, 0));
    if (file != 0) {
        build_number(&builder, field_mark, file);
        build_field(&builder, record_part(request->record, 2, 0, 0));
        build_field(&builder, record_part(request->record, 3, 0, 0));
    }
    set = built(&builder);
    set_next(&set, &record);
    return builder.full ? (struct text){} : record;
}

// Makes sure the disk's storage area is open. Writes the reply if it cannot be.
static bool open(struct builder *reply) {
    static bool opened;
    if (!opened) {
        struct text why = blocks_open();
        opened = why.length == 0;
        if (!opened) {
            reply_error(reply, why);
        }
    }
    return opened;
}

// Says whether a request is made for the account that owns its file, or for the
// system account, which may reach every file.
static bool owns(const struct request *request) {
    return text_same(owner(request), request->account) ||
           text_same(request->account, system_account);
}

struct text storage_listed(struct text listed) {
    static uint8_t bytes[2300];
    struct builder found = {.bytes = bytes, .capacity = sizeof bytes};
    struct text set = {};
    struct text record = {};
    uint64_t version = 0;
    if (file_get(area.files_at, listed, &found, &version) == fine) {
        set = built(&found);
        set_next(&set, &record);
    }
    return record;
}

// Says whether a request's file's name begins as given.
static bool begins(const struct request *request, struct text start) {
    struct text name = record_part(request->record, 1, 1, 0);
    return name.length > start.length && text_same((struct text){name.bytes, start.length}, start);
}

// A dictionary's name is DICT. and its file's name. When a request has changed a
// dictionary, the indexes of its file are made those the dictionary now asks for.
static enum outcome dictionary_changed(const struct request *request) {
    struct text name = record_part(request->record, 1, 1, 0);
    return begins(request, TEXT("DICT."))
               ? index_settle(owner(request), (struct text){name.bytes + 5, name.length - 5}, true)
               : fine;
}

// Says whether a request's file is the system account's CHANGES, which the engine
// serves in its own way (see changes.h).
static bool is_changes(const struct request *request) {
    return text_same(record_part(request->record, 1, 1, 0), TEXT("CHANGES")) &&
           text_same(owner(request), system_account);
}

// Says whether a request's file is the system account's FILES: the engine's own list
// of every file (see listing), of which an account may scan the part that is its own.
static bool is_files(const struct request *request) {
    return text_same(record_part(request->record, 1, 1, 0), TEXT("FILES")) &&
           text_same(owner(request), system_account);
}

static struct indexes indexed; // the indexes of the file a request is changing

// Returns the block of the heading of a request's file, or 0 if there is no such file
// that the request's account may read, or may change. An index changes only with its
// file. For a change, the file's indexes are found too.
static uint64_t lookup(const struct request *request, bool changing) {
    struct text record = storage_listed(listing(request, 0));
    bool shared = !changing && text_same(record_part(record, 3, 0, 0), TEXT("ALL"));
    uint64_t file = owns(request) || shared ? text_number(record_part(record, 1, 0, 0)) : 0;
    if (changing && (file == 0 || begins(request, TEXT("INDEX.")))) {
        return 0;
    }
    if (changing) {
        indexed = index_of(listing(request, 0), record);
    }
    return file;
}

// Opens the disk and finds a request's file. Writes the reply if either fails.
static uint64_t file_of(const struct request *request, struct builder *reply, bool changing) {
    uint64_t file = open(reply) ? lookup(request, changing) : 0;
    if (file == 0 && reply->length == 0) {
        reply_error(reply, TEXT("There is no file of that name."));
    }
    return file;
}

// Ends a request: keeps its changes if all went well, drops them if not.
static void finish(struct builder *reply, enum outcome outcome) {
    if (outcome == fine && blocks_keep()) {
        return;
    }
    blocks_drop();
    reply_error(reply, outcome == absent     ? TEXT("There is no such record.")
                       : outcome == conflict ? TEXT("A record has changed since it was read.")
                                             : TEXT("The disk failed, or is full."));
}

// PREPARE: lays out an empty storage area. Field 1 is the journal's size in blocks.
// Everything the area held is lost.
void do_prepare(const struct request *request, struct builder *reply) {
    struct text why = blocks_prepare(text_number(record_part(request->record, 1, 0, 0)));
    if (why.length == 0) {
        // The file that lists every file, and the two that undoing needs.
        static const char *const listed[] = {"SYSTEM CHANGES\xfe%\xfeSTRUCTURED\xfe"
                                             "ALL",
                                             "SYSTEM OLDVALUES\xfe%\xfeRAW"};
        area.files_at = file_create();
        area_changed();
        for (uint64_t index = 0; index < 2 && area.files_at != 0; index++) {
            uint8_t bytes[80];
            struct builder record = {.bytes = bytes, .capacity = sizeof bytes};
            uint64_t file = file_create();
            build_record(&record, (struct text){});
            for (const char *at = listed[index]; *at != 0; at++) {
                if (*at == '%') {
                    build_number(&record, 0, file);
                } else {
                    build_text(&record, (struct text){(const uint8_t *)at, 1});
                }
            }
            if (file == 0 ||
                file_put(area.files_at, (struct text){bytes + 4, record.length - 4}, 0) != fine) {
                area.files_at = 0;
            }
        }
        why = area.files_at != 0 && blocks_keep() ? why : TEXT("The disk could not be written.");
    }
    if (why.length > 0) {
        blocks_drop();
        reply_error(reply, why);
    }
}

// CREATE: makes an empty file. Field 2 is its kind, STRUCTURED or RAW, and field 3 is
// ALL if every account may read it.
void do_create(const struct request *request, struct builder *reply) {
    if (!open(reply)) {
        return;
    }
    if (!owns(request) || lookup(request, false) != 0 || begins(request, TEXT("INDEX."))) {
        reply_error(reply, owns(request) ? TEXT("There is a file of that name already.")
                                         : TEXT("A file can be made only in your own account."));
        return;
    }
    uint64_t file = file_create();
    struct text record = listing(request, file);
    enum outcome outcome =
        file == 0 || record.length == 0 ? failed : file_put(area.files_at, record, 0);
    // The file's dictionary may be there already, and ask for indexes.
    outcome = outcome == fine
                  ? index_settle(owner(request), record_part(request->record, 1, 1, 0), true)
                  : outcome;
    finish(reply, outcome == fine ? dictionary_changed(request) : outcome);
}

// DROP: removes a file and all its records.
void do_drop(const struct request *request, struct builder *reply) {
    if (is_changes(request)) {
        reply_error(reply, TEXT("That file is the engine's own. Delete its records instead."));
        return;
    }
    uint64_t file = file_of(request, reply, true);
    if (file != 0) {
        // Its indexes go first, then the file, then, if it was a dictionary, the
        // indexes it asked for.
        enum outcome outcome =
            index_settle(owner(request), record_part(request->record, 1, 1, 0), false);
        outcome = outcome == fine ? file_destroy(file) : outcome;
        outcome = outcome == fine ? file_remove(area.files_at, listing(request, 0), 0) : outcome;
        finish(reply, outcome == fine ? dictionary_changed(request) : outcome);
    }
}

// Dictionary rules (spec section 2, "Dictionary"). A dictionary record may say, in
// field 5, that its field holds a NUMBER or a DATE, and in fields 6 and 7 the least
// and most a number may be. Each of the three may instead be @ and a field number:
// the rule is then read from that field of the record being written.
static uint8_t rules_bytes[1 << 16];

// Loads the dictionary of a request's file: DICT. and the file's name, in the file's
// own account or else the system's. Every dictionary's dictionary is the system's
// DICT.DICT. Returns its records as a set, which is empty if there is none.
static struct text rules_of(const struct request *request) {
    static uint8_t bytes[2400];
    static uint8_t found_bytes[2400];
    struct builder rules = {.bytes = rules_bytes, .capacity = sizeof rules_bytes};
    struct text name = record_part(request->record, 1, 1, 0);
    bool of_dictionary = name.length > 5 && text_same((struct text){name.bytes, 5}, TEXT("DICT."));
    for (int layer = of_dictionary ? 1 : 0; layer < 2 && rules.length == 0; layer++) {
        struct builder listed = {.bytes = bytes, .capacity = sizeof bytes};
        struct builder found = {.bytes = found_bytes, .capacity = sizeof found_bytes};
        struct builder versions = {.bytes = bytes + 1200, .capacity = 1200};
        struct text set = {};
        struct text record = {};
        uint64_t version = 0;
        uint64_t slot = 0;
        listed.capacity = 1200;
        build_record(&listed, layer == 0 ? owner(request) : system_account);
        build_text(&listed, TEXT(" DICT."));
        build_text(&listed, of_dictionary ? TEXT("DICT") : name);
        set = built(&listed);
        set_next(&set, &record);
        if (file_get(area.files_at, record, &found, &version) != fine) {
            continue;
        }
        set = built(&found);
        set_next(&set, &record);
        do {
            versions.length = 0;
            build_record(&versions, (struct text){});
            if (file_scan(text_number(record_part(record, 1, 0, 0)), &slot, &rules, &versions, 0) !=
                fine) {
                break;
            }
        } while (slot != 0);
    }
    return built(&rules);
}

static bool is_number(struct text text) {
    uint64_t digits = 0;
    uint64_t points = 0;
    for (uint64_t at = text.length > 0 && text.bytes[0] == '-' ? 1 : 0; at < text.length; at++) {
        if (text.bytes[at] == '.') {
            points++;
        } else if (text.bytes[at] >= '0' && text.bytes[at] <= '9') {
            digits++;
        } else {
            return false;
        }
    }
    return digits > 0 && points <= 1;
}

static bool is_date(struct text text) {
    for (uint64_t at = 0; at < text.length; at++) {
        bool dash = at == 4 || at == 7;
        if (dash ? text.bytes[at] != '-' : text.bytes[at] < '0' || text.bytes[at] > '9') {
            return false;
        }
    }
    return text.length == 10;
}

// Says whether a record keeps every rule. If not, the reply says which it breaks and
// what would be accepted.
static bool rules_kept(struct text rules, struct text record, struct builder *reply) {
    struct text entry = {};
    while (set_next(&rules, &entry)) {
        struct text parts[3];
        for (uint64_t part = 0; part < 3; part++) {
            parts[part] = record_part(entry, 5 + part, 0, 0);
            if (parts[part].length > 1 && parts[part].bytes[0] == '@') {
                struct text field = {parts[part].bytes + 1, parts[part].length - 1};
                parts[part] = record_part(record, text_number(field), 0, 0);
            }
        }
        bool number = text_same(parts[0], TEXT("NUMBER"));
        bool date = text_same(parts[0], TEXT("DATE"));
        struct text field = record_part(record, text_number(record_part(entry, 1, 0, 0)), 0, 0);
        for (uint64_t index = 1; (number || date) && record_part(field, 0, index, 0).length > 0;
             index++) {
            struct text value = record_part(field, 0, index, 0);
            bool kept =
                date ? is_date(value)
                     : is_number(value) &&
                           (parts[1].length == 0 || text_amount(value) >= text_amount(parts[1])) &&
                           (parts[2].length == 0 || text_amount(value) <= text_amount(parts[2]));
            if (kept) {
                continue;
            }
            reply_error(reply, record_part(entry, 0, 0, 0));
            build_text(reply,
                       date ? TEXT(" must be a date, like 2024-03-05") : TEXT(" must be a number"));
            if (number && parts[1].length > 0) {
                build_text(reply, TEXT(" from "));
                build_text(reply, parts[1]);
            }
            if (number && parts[2].length > 0) {
                build_text(reply, TEXT(" up to "));
                build_text(reply, parts[2]);
            }
            build_text(reply, TEXT("."));
            return false;
        }
    }
    return true;
}

// Begins keeping the old values of the records a request changes, as the field of
// the request that may name a change says: nothing or NEW for a change of its own, a
// number to add to that change, or NONE to keep no old values, for what will never
// be undone.
static bool keeping(const struct request *request, uint64_t field) {
    struct text named = record_part(request->record, field, 0, 0);
    return !text_same(named, TEXT("NONE")) && change_begin(text_number(named));
}

// Writes the reply to a request that changed records: OK, and in field 1 the change's
// number if the request asked to know it.
static void finish_change(const struct request *request, struct builder *reply,
                          enum outcome outcome, bool kept, uint64_t field) {
    uint64_t number = 0;
    if (outcome == fine && kept) {
        outcome = change_end(request, &number);
    }
    finish(reply, outcome == fine ? dictionary_changed(request) : outcome);
    if (reply->length == 0 && kept && record_part(request->record, field, 0, 0).length > 0) {
        build_record(reply, TEXT("OK"));
        build_number(reply, field_mark, number);
    }
}

// WRITE: writes the records sent with the request, replacing any with the same
// identifiers. Field 2 may hold, as values, the version each change was based on; a
// record that has moved on since then stops the whole request, and so does a record
// that breaks a rule of the file's dictionary. The old values are kept, as one change,
// so that the request can be undone. Field 3 may name a change (see keeping); the
// reply then gives the change's number.
// A write to the system account's CHANGES file undoes changes: each record sent whose
// field 5 is YES names a change to undo.
void do_write(const struct request *request, struct builder *reply) {
    struct text rest = request->records;
    struct text record = {};
    enum outcome outcome = fine;
    if (is_changes(request)) {
        bool undone = open(reply);
        while (undone && set_next(&rest, &record)) {
            undone = !text_same(record_part(record, 5, 0, 0), TEXT("YES")) ||
                     change_undo(request, record_part(record, 0, 0, 0), reply);
        }
        if (!undone || !blocks_keep()) {
            blocks_drop();
            if (reply->length == 0) {
                reply_error(reply, TEXT("The disk failed, or is full."));
            }
        }
        return;
    }
    uint64_t file = file_of(request, reply, true);
    if (file == 0) {
        return;
    }
    struct text rules = rules_of(request);
    for (struct text checked = rest; rules.length > 0 && set_next(&checked, &record);) {
        if (!rules_kept(rules, record, reply)) {
            return;
        }
    }
    bool kept = keeping(request, 3);
    for (uint64_t index = 1; outcome == fine && set_next(&rest, &record); index++) {
        if (kept) {
            outcome = change_note(listing(request, 0), record_part(record, 0, 0, 0), file, false);
        }
        if (outcome == fine) {
            outcome = index_put(&indexed, file, record,
                                text_number(record_part(request->record, 2, index, 0)));
        }
    }
    finish_change(request, reply, outcome, kept, 3);
}

// READ: replies with the records whose identifiers are the values of field 2, in that
// order, leaving out any that do not exist. Field 1 of the reply's first record holds
// their versions as values.
void do_read(const struct request *request, struct builder *reply) {
    uint64_t file = file_of(request, reply, false);
    enum outcome outcome = fine;
    if (file == 0) {
        return;
    }
    begin_reply();
    for (uint64_t index = 1; outcome != failed; index++) {
        struct text identifier = record_part(request->record, 2, index, 0);
        uint64_t version = 0;
        if (identifier.length == 0) {
            break;
        }
        outcome = is_changes(request) && text_same(identifier, TEXT("LAST"))
                      ? change_latest(request, &records, &version)
                  : identifier.length > longest_identifier
                      ? failed // so that nobody takes it that there is no such record
                      : file_get(file, identifier, &records, &version);
        if (outcome == fine) {
            version_add(&head, version);
        }
    }
    if (outcome == failed || records.full || head.full) {
        reply_error(reply, TEXT("The disk could not be read, or the records are too many."));
        return;
    }
    if (is_changes(request)) {
        own_only(request, false);
    }
    end_reply(reply);
}

// SCAN: replies with the records of a file, a part at a time. Field 2 says where to
// carry on from, and is empty to begin; field 3 may say how many records a part is to
// hold, about. In the reply's first record, field 1 holds the records' versions and
// field 2 where to carry on, which is empty at the end. The system account's FILES is
// the list of the files there are: an account is given the records of its own.
void do_scan(const struct request *request, struct builder *reply) {
    bool files = is_files(request);
    uint64_t file = files ? (open(reply) ? area.files_at : 0) : file_of(request, reply, false);
    uint64_t slot = text_number(record_part(request->record, 2, 0, 0));
    if (file == 0) {
        return;
    }
    begin_reply();
    if (file_scan(file, &slot, &records, &head,
                  text_number(record_part(request->record, 3, 0, 0))) != fine) {
        reply_error(reply, TEXT("The disk could not be read, or a record is too big."));
        return;
    }
    head.capacity = head_room;
    if (slot != 0) {
        build_number(&head, field_mark, slot);
    }
    if (files || is_changes(request)) {
        own_only(request, files);
    }
    end_reply(reply);
}

// DELETE: removes the records whose identifiers are the values of field 2. Field 3
// may hold the versions the removals were based on, as WRITE's field 2 does, and
// field 4 a change to add to, as WRITE's field 3 does. Deleting records of the system
// account's CHANGES file purges: it forgets those changes, if they are the account's
// own, and the old values kept for them. A long purge is kept a part at a time.
void do_delete(const struct request *request, struct builder *reply) {
    enum outcome outcome = fine;
    bool purging = is_changes(request);
    uint64_t file = purging ? (open(reply) ? 1 : 0) : file_of(request, reply, true);
    if (file == 0) {
        return;
    }
    bool kept = !purging && keeping(request, 4);
    for (uint64_t index = 1; outcome == fine; index++) {
        struct text identifier = record_part(request->record, 2, index, 0);
        if (identifier.length == 0) {
            break;
        }
        if (purging) {
            outcome = change_purge(request, text_number(identifier));
            outcome = outcome == fine && index % 16 == 0 && !blocks_keep() ? failed : outcome;
            continue;
        }
        if (kept) {
            outcome = change_note(listing(request, 0), identifier, file, true);
        }
        if (outcome == fine) {
            outcome = index_remove(&indexed, file, identifier,
                                   text_number(record_part(request->record, 3, index, 0)));
        }
    }
    finish_change(request, reply, outcome, kept, 4);
}

// TIMER: the core's request when changes have waited in memory as long as they may.
void do_timer(const struct request *request, struct builder *reply) {
    (void)reply;
    if (text_same(request->module, TEXT("CORE"))) {
        blocks_flush();
    }
}

// GIVE: the manager's request when the engine is about to be replaced (spec section 4,
// "Replacing a module while running"). All its state is on the disk once what waits
// is written, so it has nothing to hand over.
void do_give(const struct request *request, struct builder *reply) {
    if (!text_same(request->module, TEXT("MANAGER")) || !blocks_flush()) {
        reply_error(reply, TEXT("What was waiting could not be written."));
    }
}
