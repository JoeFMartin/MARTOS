// Backing up: BACKUP copies every file the account at the terminal keeps in the storage
// engine to the storage device from outside, and RESTORE puts them back, over what is
// there. On the device a backup is the folder BACKUP/<ACCOUNT>. Its file FILES lists
// what was saved, a record for each file: its name, its kind, ALL if every account may
// read it, and how many parts it was saved in. F<file>.<part> is one part of a file's
// records, as a set; files count from 1 in the order FILES has them. A part is under
// what the FAT module serves as one file.
#include "declared.h"

constexpr uint64_t part_most = 3 << 20;
static uint8_t request_bytes[4 << 20];
static uint8_t held[9 << 20]; // a reply, kept while other calls are made
static uint8_t list_bytes[1 << 16];
static uint8_t saved_bytes[1 << 16];

static struct text account;
static struct text why;

// The path on the device of a part of a file, or of the list of files if file is 0.
static struct text path(uint64_t file, uint64_t part) {
    static uint8_t bytes[128];
    struct builder name = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&name, TEXT("BACKUP/"));
    build_text(&name, account);
    build_text(&name, file == 0 ? TEXT("/FILES") : TEXT("/F"));
    if (file != 0) {
        build_number(&name, 0, file);
        build_number(&name, '.', part);
    }
    return (struct text){bytes + 4, name.length - 4};
}

// Writes bytes to the device as one file of the backup. Returns false, with why, if
// they cannot be written.
static bool put(uint64_t file, uint64_t part, struct text bytes) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&ask, TEXT("WRITE"));
    build_field(&ask, TEXT("OUTSIDE.RAW"));
    build_record(&ask, path(file, part));
    build_field(&ask, bytes);
    struct text answer = module_call(TEXT("FAT"), built(&ask));
    return !reply_failed(&answer, &why);
}

// Reads one file of the backup from the device. Returns false, with why, if it is not there.
static bool get(uint64_t file, uint64_t part, struct text *bytes) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text record = {};
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("OUTSIDE.RAW"));
    build_field(&ask, path(file, part));
    struct text answer = module_call(TEXT("FAT"), built(&ask));
    if (reply_failed(&answer, &why)) {
        return false;
    }
    why = TEXT("There is no backup of this account on the device, or part of it is missing.");
    if (!set_next(&answer, &record)) {
        return false;
    }
    *bytes = record_raw(record);
    return true;
}

// Asks the storage engine for the next portion of a file's records, from where the
// last one said to carry on, and keeps the reply. Returns false, with why, if it fails.
static bool scan(struct text file, struct text owner, uint8_t *where, uint64_t *where_length,
                 struct text *records) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text status = {};
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, file);
    build_part(&ask, owner.length > 0 ? value_mark : 0, owner);
    build_field(&ask, (struct text){where, *where_length});
    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
    why = TEXT("A file has more in one portion than can be held.");
    if (answer.length > sizeof held) {
        return false;
    }
    memcpy(held, answer.bytes, answer.length);
    *records = (struct text){held, answer.length};
    struct text all = *records;
    if (reply_failed(&all, &why)) {
        return false;
    }
    set_next(records, &status);
    struct text next = record_part(status, 2, 0, 0);
    *where_length = next.length <= 32 ? next.length : 0;
    memcpy(where, next.bytes, *where_length);
    return true;
}

// Only an account's own work is backed up. The system is built anew instead, and what
// it keeps of its own stays when it is.
static bool allowed(const struct request *request, struct builder *reply) {
    account = request->account;
    if (text_same(account, TEXT("SYSTEM"))) {
        reply_error(reply,
                    TEXT("The system account is not backed up: enter your own account first."));
        return false;
    }
    return true;
}

// SAVE: what the verb BACKUP runs. The reply's line says how much was saved.
void do_save(const struct request *request, struct builder *reply) {
    struct builder list = {.bytes = list_bytes, .capacity = sizeof list_bytes};
    struct builder saved = {.bytes = saved_bytes, .capacity = sizeof saved_bytes};
    struct text records = {};
    struct text record = {};
    uint8_t where[32];
    uint64_t where_length = 0;
    uint64_t files = 0;
    uint64_t count = 0;
    uint64_t left_out = 0;
    bool fine = allowed(request, reply);
    // The account's files, from the storage engine's own list of them: each record's
    // identifier is the account, a space and the file's name. An index is not saved:
    // it is made again from its file.
    do {
        fine = fine && scan(TEXT("FILES"), TEXT("SYSTEM"), where, &where_length, &records);
        while (fine && set_next(&records, &record)) {
            struct text name = record_part(record, 0, 0, 0);
            name = (struct text){name.bytes + account.length + 1, name.length - account.length - 1};
            if (name.length > 6 && text_same((struct text){name.bytes, 6}, TEXT("INDEX."))) {
                continue;
            }
            build_record(&list, name);
            build_field(&list, record_part(record, 2, 0, 0));
            build_field(&list, record_part(record, 3, 0, 0));
        }
    } while (fine && where_length > 0);
    // Each file's records go to the device a portion at a time, and a portion in parts.
    struct text entry = {};
    for (struct text rest = built(&list); fine && set_next(&rest, &entry);) {
        uint64_t parts = 0;
        files++;
        do {
            fine =
                scan(record_part(entry, 0, 0, 0), (struct text){}, where, &where_length, &records);
            const uint8_t *start = records.bytes;
            uint64_t length = 0;
            while (fine && set_next(&records, &record)) {
                uint64_t size = record.length + 4; // a record in a set follows its length
                bool too_big = size > part_most;
                if (length > 0 && (too_big || length + size > part_most)) {
                    fine = put(files, ++parts, (struct text){start, length});
                    length = 0;
                }
                start = length > 0 ? start
                        : too_big  ? record.bytes + record.length
                                   : record.bytes - 4;
                length += too_big ? 0 : size;
                count += too_big ? 0 : 1;
                left_out += too_big ? 1 : 0;
            }
            if (fine && length > 0) {
                fine = put(files, ++parts, (struct text){start, length});
            }
        } while (fine && where_length > 0);
        build_record(&saved, entry);
        build_number(&saved, field_mark, parts);
    }
    if (fine && !list.full && !saved.full && put(0, 0, built(&saved))) {
        build_record(reply, TEXT("OK"));
        build_field(reply, (struct text){});
        build_count(reply, files, TEXT("file"), TEXT(" backed up, "));
        build_count(reply, count, TEXT("record"), (struct text){});
        if (left_out > 0) {
            build_text(reply, TEXT("; "));
            build_count(reply, left_out, TEXT("record"), TEXT(" too big to save left out"));
        }
    } else if (reply->length == 0) {
        reply_error(reply, list.full || saved.full ? TEXT("The account has too many files to list.")
                                                   : why);
    }
    module_end();
}

// RESTORE: puts back every file of the account's backup: makes the files that are not
// there, and writes the records saved over those there now. A record made since the
// backup stays. Asked to check, it says what it would do, and that it must be agreed to.
void do_restore(const struct request *request, struct builder *reply) {
    struct text list = {};
    struct text entry = {};
    struct text bytes = {};
    uint64_t files = 0;
    bool fine = allowed(request, reply) && get(0, 0, &list) && list.length <= sizeof list_bytes;
    memcpy(list_bytes, list.bytes, fine ? list.length : 0);
    list = (struct text){list_bytes, fine ? list.length : 0};
    for (struct text rest = list; set_next(&rest, &entry);) {
        files++;
    }
    if (fine && record_part(request->record, clause_check, 0, 0).length > 0) {
        build_record(reply, TEXT("OK"));
        build_field(reply, TEXT("Put back the "));
        build_count(reply, files, TEXT("file"), TEXT(" of the backup, over what is there now?"));
        build_number(reply, field_mark, UINT32_MAX);
        module_end();
        return;
    }
    // Every file is made before any is written: a dictionary's file is there when the
    // dictionary's records arrive. A file that is there already says so, and stays.
    for (int pass = 0; pass < 2; pass++) {
        uint64_t file = 0;
        for (struct text rest = list; fine && set_next(&rest, &entry);) {
            uint64_t parts = pass == 0 ? 1 : text_number(record_part(entry, 3, 0, 0));
            file++;
            for (uint64_t part = 1; fine && part <= parts; part++) {
                // A part is read before the request is begun: reading it is a request too.
                struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
                fine = pass == 0 || get(file, part, &bytes);
                build_record(&ask, pass == 0 ? TEXT("CREATE") : TEXT("WRITE"));
                build_field(&ask, record_part(entry, 0, 0, 0));
                build_field(&ask, pass == 0 ? record_part(entry, 1, 0, 0) : (struct text){});
                build_field(&ask, pass == 0 ? record_part(entry, 2, 0, 0) : TEXT("NONE"));
                if (pass == 1 && fine) {
                    // The part is a set of records: it follows the request as it is.
                    fine = ask.length + bytes.length <= ask.capacity;
                    memcpy(ask.bytes + ask.length, bytes.bytes, fine ? bytes.length : 0);
                    ask.length += fine ? bytes.length : 0;
                }
                if (fine) {
                    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
                    fine = pass == 0 || !reply_failed(&answer, &why);
                }
            }
        }
    }
    if (fine) {
        build_record(reply, TEXT("OK"));
        build_field(reply, (struct text){});
        build_count(reply, files, TEXT("file"), TEXT(" put back"));
    } else if (reply->length == 0) {
        reply_error(reply, why);
    }
    module_end();
}
