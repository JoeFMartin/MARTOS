// The storage engine's operations (spec section 5). Every request names a file in
// field 1; the file belongs to the account the request is made for. A request is
// carried out completely or not at all.
#include "blocks.h"
#include "declared.h"
#include "file.h"

// Where READ and SCAN write their replies. The first record of such a reply lists
// what follows it, so it is written last, into the room left before the records.
constexpr uint64_t head_room = 65536;
static uint8_t head_bytes[head_room];
static uint8_t reply_bytes[8 << 20];
static struct builder head;
static struct builder records;

static void begin_reply(void) {
    head = (struct builder){.bytes = head_bytes, .capacity = head_room - 32};
    records = (struct builder){.bytes = reply_bytes + head_room,
                               .capacity = sizeof reply_bytes - head_room};
    build_record(&head, TEXT("OK"));
    build_field(&head, (struct text){});
}

static void end_reply(struct builder *reply) {
    uint8_t *start = reply_bytes + head_room - head.length;
    memcpy(start, head.bytes, head.length);
    *reply = (struct builder){.bytes = start,
                              .capacity = head.length + records.length,
                              .length = head.length + records.length};
}

// Every file is a record in one file of the engine's own: the identifier is the
// account, a space and the file's name; field 1 is the block of the file's heading
// and field 2 its kind. Returns that record for a request's file; with no block given,
// just its identifier.
static struct text listing(const struct request *request, uint64_t file) {
    static uint8_t bytes[2200];
    struct builder builder = {.bytes = bytes, .capacity = sizeof bytes};
    struct text set = {};
    struct text record = {};
    build_record(&builder, request->account);
    build_text(&builder, TEXT(" "));
    build_text(&builder, record_part(request->record, 1, 0, 0));
    if (file != 0) {
        build_number(&builder, field_mark, file);
        build_field(&builder, record_part(request->record, 2, 0, 0));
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

// Returns the block of the heading of a request's file, or 0 if there is no such file.
static uint64_t lookup(const struct request *request) {
    static uint8_t bytes[2200];
    struct builder found = {.bytes = bytes, .capacity = sizeof bytes};
    struct text set = {};
    struct text record = {};
    uint64_t version = 0;
    if (file_get(area.files_at, listing(request, 0), &found, &version) != fine) {
        return 0;
    }
    set = built(&found);
    set_next(&set, &record);
    return text_number(record_part(record, 1, 0, 0));
}

// Opens the disk and finds a request's file. Writes the reply if either fails.
static uint64_t file_of(const struct request *request, struct builder *reply) {
    uint64_t file = open(reply) ? lookup(request) : 0;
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
        area.files_at = file_create();
        area_changed();
        why = area.files_at != 0 && blocks_keep() ? why : TEXT("The disk could not be written.");
    }
    if (why.length > 0) {
        blocks_drop();
        reply_error(reply, why);
    }
}

// CREATE: makes an empty file. Field 2 is its kind, STRUCTURED or RAW.
void do_create(const struct request *request, struct builder *reply) {
    if (!open(reply)) {
        return;
    }
    if (lookup(request) != 0) {
        reply_error(reply, TEXT("There is a file of that name already."));
        return;
    }
    uint64_t file = file_create();
    struct text record = listing(request, file);
    finish(reply, file == 0 || record.length == 0 ? failed : file_put(area.files_at, record, 0));
}

// DROP: removes a file and all its records.
void do_drop(const struct request *request, struct builder *reply) {
    uint64_t file = file_of(request, reply);
    if (file != 0) {
        enum outcome outcome = file_destroy(file);
        finish(reply,
               outcome == fine ? file_remove(area.files_at, listing(request, 0), 0) : outcome);
    }
}

// WRITE: writes the records sent with the request, replacing any with the same
// identifiers. Field 2 may hold, as values, the version each change was based on; a
// record that has moved on since then stops the whole request.
void do_write(const struct request *request, struct builder *reply) {
    uint64_t file = file_of(request, reply);
    struct text rest = request->records;
    struct text record = {};
    enum outcome outcome = fine;
    if (file == 0) {
        return;
    }
    for (uint64_t index = 1; outcome == fine && set_next(&rest, &record); index++) {
        outcome = file_put(file, record, text_number(record_part(request->record, 2, index, 0)));
    }
    finish(reply, outcome);
}

// READ: replies with the records whose identifiers are the values of field 2, in that
// order, leaving out any that do not exist. Field 1 of the reply's first record holds
// their versions as values.
void do_read(const struct request *request, struct builder *reply) {
    uint64_t file = file_of(request, reply);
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
        outcome = file_get(file, identifier, &records, &version);
        if (outcome == fine) {
            version_add(&head, version);
        }
    }
    if (outcome == failed || records.full || head.full) {
        reply_error(reply, TEXT("The disk could not be read, or the records are too many."));
        return;
    }
    end_reply(reply);
}

// SCAN: replies with the records of a file, a part at a time. Field 2 says where to
// carry on from, and is empty to begin. In the reply's first record, field 1 holds
// the records' versions and field 2 where to carry on, which is empty at the end.
void do_scan(const struct request *request, struct builder *reply) {
    uint64_t file = file_of(request, reply);
    uint64_t slot = text_number(record_part(request->record, 2, 0, 0));
    if (file == 0) {
        return;
    }
    begin_reply();
    if (file_scan(file, &slot, &records, &head) != fine) {
        reply_error(reply, TEXT("The disk could not be read, or a record is too big."));
        return;
    }
    head.capacity = head_room;
    if (slot != 0) {
        build_number(&head, field_mark, slot);
    }
    end_reply(reply);
}

// DELETE: removes the records whose identifiers are the values of field 2. Field 3
// may hold the versions the removals were based on, as WRITE's field 2 does.
void do_delete(const struct request *request, struct builder *reply) {
    uint64_t file = file_of(request, reply);
    enum outcome outcome = fine;
    if (file == 0) {
        return;
    }
    for (uint64_t index = 1; outcome == fine; index++) {
        struct text identifier = record_part(request->record, 2, index, 0);
        if (identifier.length == 0) {
            break;
        }
        outcome =
            file_remove(file, identifier, text_number(record_part(request->record, 3, index, 0)));
    }
    finish(reply, outcome);
}
