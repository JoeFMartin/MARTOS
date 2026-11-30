// The keeper (spec section 6, "Moving memory to disk"). When the machine's memory runs
// short, the core says which pages have gone unused longest, by priority level, and
// the keeper writes them to an area of the disk that is its alone; when a module
// touches such a page, the core asks the keeper to bring it back. The area is wiped at
// every start-up, and no account can read it.
#include "declared.h"

constexpr uint64_t page = 4096;
// The area is the disk partition of this type, which build.py also knows.
static const uint8_t area_type[16] = {'M', 'A', 'R', 'T', 'I', 'N', 'O', 'S',
                                      'K', 'E', 'E', 'P', 'E', 'R', '0', '1'};
static uint64_t area_at;     // the area's first disk block
static uint64_t page_blocks; // disk blocks in a page
static uint64_t brought;     // pages brought back since the last look at how many

static uint8_t request_bytes[1 << 17];
static uint8_t moved_bytes[1 << 17];

// Sends what was written to a module. Returns false if it failed; the records after
// the reply's first are left in answer.
static bool send(struct text module, const struct builder *request, struct text *answer) {
    struct text why = {};
    *answer = module_call(module, built(request));
    return !request->full && !reply_failed(answer, &why);
}

// BEGIN: the manager's request once the disk can be reached. Finds the area, tells
// the core how many pages it holds, wipes it unless pages are kept there already
// (the keeper itself was started again), and asks to be woken every so often.
void do_begin(const struct request *request, struct builder *reply) {
    static const uint8_t zeroes[1 << 16];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    (void)request;
    build_record(&ask, TEXT("SIZE"));
    bool found = send(TEXT("NVME"), &ask, &answer);
    uint64_t block_bytes = text_number(record_part(set_find(answer, TEXT("SIZE")), 2, 0, 0));
    ask.length = 0;
    build_record(&ask, TEXT("PARTITION"));
    build_field(&ask, (struct text){area_type, sizeof area_type});
    if (!found || block_bytes == 0 || page % block_bytes != 0 ||
        !send(TEXT("NVME"), &ask, &answer)) {
        reply_error(reply, TEXT("The disk has no area for memory moved to disk."));
        return;
    }
    struct text area = set_find(answer, TEXT("PARTITION"));
    page_blocks = page / block_bytes;
    area_at = text_number(record_part(area, 1, 0, 0));
    uint64_t room = text_number(record_part(area, 2, 0, 0)) / page_blocks;
    uint64_t places = parameter_area < room ? parameter_area : room;
    ask.length = 0;
    build_record(&ask, TEXT("KEEPER"));
    build_number(&ask, field_mark, places);
    if (!send(TEXT("CORE"), &ask, &answer)) {
        reply_error(reply, TEXT("The core would not have this keeper."));
        return;
    }
    if (text_number(record_part(set_find(answer, TEXT("USED")), 1, 0, 0)) == 0) {
        for (uint64_t place = 0; place < places; place += sizeof zeroes / page) {
            ask.length = 0;
            build_record(&ask, TEXT("WRITE"));
            build_number(&ask, field_mark, area_at + place * page_blocks);
            build_record(&ask, TEXT("DATA"));
            build_field(&ask, (struct text){zeroes, sizeof zeroes});
            send(TEXT("NVME"), &ask, &answer);
        }
    }
    ask.length = 0;
    build_record(&ask, TEXT("TIMER"));
    build_number(&ask, field_mark, parameter_period);
    build_field(&ask, TEXT("EVERY"));
    send(TEXT("CORE"), &ask, &answer);
}

// TIMER: time to look whether memory is short. As long as the core has pages to move
// out, they are written to their places, a few at a time. Now and then the pages
// brought back are counted: many mean the machine is relying on the disk for memory.
void do_timer(const struct request *request, struct builder *reply) {
    static uint64_t looks;
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    struct text record = {};
    (void)request;
    (void)reply;
    for (int round = 0; round < 2048 && page_blocks != 0; round++) {
        ask.length = 0;
        build_record(&ask, TEXT("OUT"));
        build_number(&ask, field_mark, 16);
        if (!send(TEXT("CORE"), &ask, &answer) || answer.length == 0 ||
            answer.length > sizeof moved_bytes) {
            break;
        }
        // One message to the disk: each page to its place.
        memcpy(moved_bytes, answer.bytes, answer.length);
        struct text moved = {moved_bytes, answer.length};
        ask.length = 0;
        build_record(&ask, TEXT("WRITE"));
        build_field(&ask, (struct text){});
        for (struct text rest = moved; set_next(&rest, &record);) {
            uint64_t place = text_number(record_part(record, 1, 0, 0));
            build_number(&ask, rest.bytes == moved.bytes + record.length + 4 ? 0 : value_mark,
                         area_at + place * page_blocks);
        }
        for (struct text rest = moved; set_next(&rest, &record);) {
            // The page's contents come after the record's name, a mark, the place, a mark.
            build_record(&ask, TEXT("DATA"));
            build_field(&ask, (struct text){record.bytes + record.length - page, page});
        }
        send(TEXT("NVME"), &ask, &answer);
    }
    if (++looks % 60 == 0) {
        if (brought > parameter_heavy) {
            event(event_reliedon, TEXT("much memory is being brought back from disk"));
        }
        brought = 0;
    }
}

// BRING: the core's request when a module touches memory that is on disk. Field 1 is
// the place it is kept at, field 2 the number of the copy that waits and field 3 the
// page's address. The page is read and handed back to the core.
void do_bring(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    struct text data = {};
    (void)reply;
    if (!text_same(request->module, TEXT("CORE"))) {
        return;
    }
    build_record(&ask, TEXT("READ"));
    build_number(&ask, field_mark,
                 area_at + text_number(record_part(request->record, 1, 0, 0)) * page_blocks);
    build_number(&ask, field_mark, page_blocks);
    if (!send(TEXT("NVME"), &ask, &answer) || !set_next(&answer, &data)) {
        return;
    }
    ask.length = 0;
    build_record(&ask, TEXT("BACK"));
    build_field(&ask, record_part(request->record, 2, 0, 0));
    build_field(&ask, record_part(request->record, 3, 0, 0));
    build_record(&ask, TEXT("PAGE"));
    build_field(&ask, record_raw(data));
    send(TEXT("CORE"), &ask, &answer);
    brought++;
}
