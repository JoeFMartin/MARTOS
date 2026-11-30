#include "blocks.h"
#include "declared.h"

static const struct text disk = {(const uint8_t *)"NVME", 4};

struct area area;
static uint64_t area_at;       // the area's first disk block
static uint64_t disk_fraction; // disk blocks in one of ours

// Recently used blocks: the engine's working memory, as many blocks as the parameter
// CACHE says when the engine starts (spec section 6, "Memory limits"). Each block has
// one row of the table it can be in. A changed block stays until the changes are
// kept, and a kept one until it is on the disk.
constexpr uint64_t row_places = 4;
struct held {
    uint64_t block;
    uint64_t used; // when it was last asked for
    bool present;
    bool changed; // by the request in hand
    bool waiting; // kept, by an earlier request, but not yet written to the disk
    uint8_t bytes[block_bytes];
};
static struct held *holds;
static struct held *holds_end;
static uint64_t rows;
static uint64_t now;
static bool overfull; // a change could not be held, so nothing is kept until the next drop

// Runs given back. They are freed only when the changes are kept, so that nothing
// taken meanwhile can overwrite what the disk still points at.
constexpr uint64_t most_given = 8192;
static struct {
    uint64_t first, count;
} given[most_given];
static uint64_t given_count;

// Where messages to the disk driver are written: a journal's worth of blocks, twice.
constexpr uint64_t most_changes = (payload - 8) / 8;

// A waiting block that the request in hand changes has its waiting contents saved
// first: they go back if the request is dropped, and they are what is written if
// what waits must go to the disk before the request is done.
static struct {
    struct held *held;
    uint8_t bytes[block_bytes];
} saved[most_changes];
static uint64_t saved_count;
static bool freed_waiting; // waiting changes gave blocks back, which the disk still points at
static bool timer_set;     // the core has been asked to say when the wait is over

static bool flush(bool before_request);
static uint8_t message_bytes[(2 * most_changes + 4) * (block_bytes + 16)];
static struct builder message = {.bytes = message_bytes, .capacity = sizeof message_bytes};

// The check value: CRC-32 of the block's payload.
static uint32_t check(const uint8_t *bytes) {
    static uint32_t table[256];
    if (table[1] == 0) {
        for (uint32_t byte = 0; byte < 256; byte++) {
            uint32_t value = byte;
            for (int bit = 0; bit < 8; bit++) {
                value = value >> 1 ^ (value & 1 ? 0xedb88320 : 0);
            }
            table[byte] = value;
        }
    }
    uint32_t value = UINT32_MAX;
    for (uint64_t at = 0; at < payload; at++) {
        value = value >> 8 ^ table[(value ^ bytes[at]) & 0xff];
    }
    return ~value;
}

static void seal(uint8_t *bytes) {
    uint32_t value = check(bytes);
    memcpy(bytes + payload, &value, sizeof value);
}

static bool sealed(const uint8_t *bytes) {
    uint32_t value = 0;
    memcpy(&value, bytes + payload, sizeof value);
    return value == check(bytes);
}

// Messages to the disk driver. A message names runs of disk blocks, as values of its
// first field. A read gives the length of each run as values of its second field; a
// write is followed by a raw record of data for each run, in the same order.
static void disk_begin(struct text operation) {
    message.length = 0;
    message.full = false;
    build_record(&message, operation);
}

static void disk_run(uint64_t block) {
    bool first = message.bytes[message.length - 1] > '9'; // only the operation's name so far
    build_number(&message, first ? field_mark : value_mark, area_at + block * disk_fraction);
}

static void disk_data(const uint8_t *bytes, uint64_t blocks) {
    build_record(&message, TEXT("DATA"));
    build_field(&message, (struct text){bytes, blocks * block_bytes});
}

static bool disk_send(struct text *answer) {
    struct text why = {};
    *answer = module_call(disk, built(&message));
    return !message.full && !reply_failed(answer, &why);
}

// Reads a run of disk blocks in one message.
static bool disk_read(uint64_t disk_block, uint64_t disk_blocks, struct text *data) {
    struct text answer = {};
    disk_begin(TEXT("READ"));
    build_number(&message, field_mark, disk_block);
    build_number(&message, field_mark, disk_blocks);
    if (!disk_send(&answer) || !set_next(&answer, data)) {
        return false;
    }
    *data = record_raw(*data);
    return true;
}

// Returns the place a block is held in, reading it from the disk if asked to and
// putting out a block that is neither changed nor waiting if the row is full. If the
// row is full of such blocks, what waits is written first, to make room.
static struct held *held_for(uint64_t block, bool load) {
    struct held *row = &holds[block % rows * row_places];
    struct held *choice = nullptr;
    for (int attempt = 0; attempt < 2 && choice == nullptr; attempt++) {
        for (struct held *held = row; held < row + row_places; held++) {
            if (held->present && held->block == block) {
                held->used = ++now;
                return held;
            }
            if (!held->changed && !held->waiting &&
                (choice == nullptr || held->used < choice->used)) {
                choice = held;
            }
        }
        if (choice == nullptr && !flush(true)) {
            return nullptr;
        }
    }
    struct text data = {};
    if (choice == nullptr) {
        overfull = true;
        return nullptr;
    }
    choice->present = false;
    if (!load) {
        // Its contents are for whoever asked to write.
    } else if (disk_read(area_at + block * disk_fraction, disk_fraction, &data) &&
               data.length == block_bytes && sealed(data.bytes)) {
        memcpy(choice->bytes, data.bytes, block_bytes);
    } else {
        // Damage is never passed off as data (spec section 5, "Space on disk").
        uint8_t bytes[64];
        struct builder detail = {.bytes = bytes, .capacity = sizeof bytes};
        build_record(&detail, TEXT("block "));
        build_number(&detail, 0, block);
        build_text(&detail, TEXT(" could not be read, or is damaged"));
        event(event_damaged, (struct text){bytes + 4, detail.length - 4});
        return nullptr;
    }
    choice->present = true;
    choice->block = block;
    choice->used = ++now;
    return choice;
}

const uint8_t *block_read(uint64_t block) {
    const struct held *held = held_for(block, true);
    return held == nullptr ? nullptr : held->bytes;
}

static uint8_t *changing(uint64_t block, bool load) {
    struct held *held = held_for(block, load);
    if (held == nullptr) {
        return nullptr;
    }
    if (held->waiting && !held->changed) {
        if (saved_count == most_changes) {
            overfull = true;
            return nullptr;
        }
        saved[saved_count].held = held;
        memcpy(saved[saved_count++].bytes, held->bytes, block_bytes);
    }
    held->changed = true;
    if (!load) {
        memset(held->bytes, 0, block_bytes);
    }
    return held->bytes;
}

uint8_t *block_change(uint64_t block) { return changing(block, true); }

uint8_t *block_fresh(uint64_t block) { return changing(block, false); }

// Forgets the changes of the request in hand, or with only_changed false every block
// held. A changed block that was waiting goes back to what was waiting.
// Gets the working memory from the core, the first time it is needed.
static bool holds_ready(void) {
    uint8_t bytes[48];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    if (holds != nullptr) {
        return true;
    }
    rows = parameter_cache / row_places;
    build_record(&ask, TEXT("MEMORY"));
    build_number(&ask, field_mark, rows * row_places * sizeof(struct held));
    struct text answer = module_call(TEXT("CORE"), built(&ask));
    if (reply_failed(&answer, &why)) {
        return false;
    }
    uint64_t at = text_number(record_part(set_find(answer, TEXT("AT")), 1, 0, 0));
    holds = (struct held *)at;
    holds_end = holds + rows * row_places;
    memset(holds, 0, rows * row_places * sizeof(struct held));
    return true;
}

static void forget(bool only_changed) {
    for (uint64_t index = 0; index < saved_count && only_changed; index++) {
        memcpy(saved[index].held->bytes, saved[index].bytes, block_bytes);
        saved[index].held->changed = false;
    }
    for (struct held *held = holds; held < holds_end; held++) {
        if (held->changed || !only_changed) {
            held->present = held->changed = held->waiting = false;
        }
    }
    saved_count = 0;
    given_count = 0;
    overfull = false;
}

void blocks_drop(void) { forget(true); }

// The map of free blocks: one bit a block, set when the block is in use.
constexpr uint64_t map_bits = payload * 8;

static void map_set(uint64_t block, bool in_use) {
    uint8_t *bits = block_change(area.map_at + block / map_bits);
    if (bits != nullptr) {
        uint8_t bit = (uint8_t)(1 << block % map_bits % 8);
        uint8_t *byte = &bits[block % map_bits / 8];
        *byte = in_use ? *byte | bit : *byte & (uint8_t)~bit;
    }
}

static bool map_used(uint64_t block) {
    const uint8_t *bits = block_read(area.map_at + block / map_bits);
    return bits == nullptr || (bits[block % map_bits / 8] >> block % map_bits % 8 & 1) != 0;
}

uint64_t blocks_take(uint64_t count) {
    static uint64_t next;
    uint64_t run = 0;
    for (uint64_t tried = 0; tried < area.blocks + count; tried++, next++) {
        if (next >= area.blocks) {
            next = 0;
            run = 0;
        }
        run = map_used(next) ? 0 : run + 1;
        if (run == count) {
            uint64_t first = ++next - count;
            for (uint64_t block = first; block < next; block++) {
                map_set(block, true);
            }
            return first;
        }
    }
    return 0;
}

void blocks_give(uint64_t first, uint64_t count) {
    if (given_count > 0 && given[given_count - 1].first + given[given_count - 1].count == first) {
        given[given_count - 1].count += count;
        return;
    }
    if (given_count == most_given) {
        overfull = true;
        return;
    }
    given[given_count].first = first;
    given[given_count++].count = count;
}

// The journal is a run of blocks. The first is a list: how many blocks are changing
// and which. The new contents follow in that order. A list that reads back whole
// means all the contents were written first, so the change can be finished however
// often it is interrupted.
struct journal {
    uint64_t count;
    uint64_t blocks[most_changes];
};
static struct journal journal;
static const uint8_t *contents[most_changes];
static uint8_t empty_list[block_bytes];

// A write message's two halves for finishing a journalled change: every block into
// its place, then the journal's list emptied.
static void finish_runs(void) {
    for (uint64_t index = 0; index < journal.count; index++) {
        disk_run(journal.blocks[index]);
    }
    disk_run(area.journal_at);
}

static void finish_data(void) {
    for (uint64_t index = 0; index < journal.count; index++) {
        disk_data(contents[index], 1);
    }
    seal(empty_list);
    disk_data(empty_list, 1);
}

// Writes every waiting block to the disk through the journal. With before_request,
// the request in hand is not part of it: a block that request has changed is written
// as it was waiting. If the disk fails, what waited is lost, and so is the request.
static bool flush(bool before_request) {
    static uint8_t list[block_bytes];
    struct text answer = {};
    journal.count = 0;
    for (struct held *held = holds; held < holds_end; held++) {
        uint8_t *bytes = held->bytes;
        for (uint64_t index = 0; index < saved_count && before_request && held->changed; index++) {
            bytes = saved[index].held == held ? saved[index].bytes : bytes;
        }
        if (held->waiting && journal.count < most_changes) {
            seal(bytes);
            contents[journal.count] = bytes;
            journal.blocks[journal.count++] = held->block;
        }
    }
    if (journal.count > 0) {
        // One message, carried out in order: the new contents into the journal, the
        // list that makes them count, then the finishing.
        memset(list, 0, sizeof list);
        memcpy(list, &journal, sizeof journal);
        seal(list);
        disk_begin(TEXT("WRITE"));
        disk_run(area.journal_at + 1);
        disk_run(area.journal_at);
        finish_runs();
        build_record(&message, TEXT("DATA"));
        build_field(&message, (struct text){});
        for (uint64_t index = 0; index < journal.count; index++) {
            build_text(&message, (struct text){contents[index], block_bytes});
        }
        disk_data(list, 1);
        finish_data();
        if (!disk_send(&answer)) {
            event(event_lost, TEXT("the disk would not take changes that were waiting"));
            forget(false);
            return false;
        }
    }
    for (struct held *held = holds; held < holds_end; held++) {
        held->waiting = false;
    }
    // What the request in hand has changed now has nothing waiting beneath it.
    saved_count = before_request ? 0 : saved_count;
    freed_waiting = false;
    return true;
}

bool blocks_flush(void) {
    timer_set = false;
    return flush(false);
}

bool blocks_keep(void) {
    uint8_t bytes[32];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    uint64_t room = area.journal_blocks - 1 < most_changes ? area.journal_blocks - 1 : most_changes;
    uint64_t all = 0;
    uint64_t changed = 0;
    bool freed = given_count > 0;
    for (uint64_t index = 0; index < given_count; index++) {
        for (uint64_t block = given[index].first; block < given[index].first + given[index].count;
             block++) {
            map_set(block, false);
        }
    }
    for (struct held *held = holds; held < holds_end; held++) {
        all += held->changed || held->waiting ? 1 : 0;
        changed += held->changed ? 1 : 0;
    }
    if (!overfull && all > room && all > changed) {
        // Too much for the journal at once: what was waiting goes to the disk first.
        if (!flush(true)) {
            return false;
        }
        all = changed;
    }
    if (overfull || all > room) {
        blocks_drop();
        return false;
    }
    for (struct held *held = holds; held < holds_end; held++) {
        held->waiting = held->waiting || held->changed;
        held->changed = false;
    }
    saved_count = 0;
    given_count = 0;
    freed_waiting = freed_waiting || freed;
    if (parameter_writewait == 0) {
        return flush(false);
    }
    if (!timer_set) {
        build_record(&ask, TEXT("TIMER"));
        build_number(&ask, field_mark, parameter_writewait * 100);
        module_call(TEXT("CORE"), built(&ask));
        timer_set = true;
    }
    return true;
}

uint64_t run_blocks(uint64_t bytes) { return (bytes + payload - 1) / payload; }

bool run_write(uint64_t first, struct text bytes) {
    static uint8_t block[block_bytes];
    struct text answer = {};
    // The run may be of blocks that waiting changes gave back and the disk still
    // points at: those changes must be on the disk before the blocks are written over.
    if (freed_waiting && !flush(true)) {
        return false;
    }
    disk_begin(TEXT("WRITE"));
    disk_run(first);
    build_record(&message, TEXT("DATA"));
    build_field(&message, (struct text){});
    for (uint64_t at = 0; at < bytes.length; at += payload) {
        uint64_t part = bytes.length - at < payload ? bytes.length - at : payload;
        memset(block, 0, sizeof block);
        memcpy(block, bytes.bytes + at, part);
        seal(block);
        build_text(&message, (struct text){block, block_bytes});
    }
    return disk_send(&answer);
}

bool run_read(uint64_t first, uint64_t bytes, struct builder *to) {
    struct text data = {};
    if (!disk_read(area_at + first * disk_fraction, run_blocks(bytes) * disk_fraction, &data) ||
        data.length != run_blocks(bytes) * block_bytes) {
        return false;
    }
    for (uint64_t at = 0; at < bytes; at += payload, data.bytes += block_bytes) {
        if (!sealed(data.bytes)) {
            return false;
        }
        build_text(to, (struct text){data.bytes, bytes - at < payload ? bytes - at : payload});
    }
    return true;
}

// The disk's partition table (GPT) is in disk block 1. Each of its entries gives a
// type, 16 bytes, and at bytes 32 and 40 the partition's first and last disk block.
// The storage area is the partition of this type, which build.py also knows.
static const uint8_t area_type[16] = {'M', 'A', 'R', 'T', 'I', 'N', 'O', 'S',
                                      'S', 'T', 'O', 'R', 'A', 'G', 'E', '1'};

static uint64_t number(const uint8_t *at, uint64_t bytes) {
    uint64_t value = 0;
    memcpy(&value, at, bytes);
    return value;
}

// Finds the area on the disk, and how many of the disk's blocks make one of ours.
static struct text find_area(void) {
    struct text answer = {};
    struct text table = {};
    disk_begin(TEXT("SIZE"));
    if (!disk_send(&answer)) {
        return TEXT("The disk does not answer.");
    }
    uint64_t disk_bytes = text_number(record_part(set_find(answer, TEXT("SIZE")), 2, 0, 0));
    if (disk_bytes == 0 || block_bytes % disk_bytes != 0) {
        return TEXT("The disk's blocks do not fit the storage engine's.");
    }
    disk_fraction = block_bytes / disk_bytes;
    if (!disk_read(1, 1, &table) || !text_same((struct text){table.bytes, 8}, TEXT("EFI PART"))) {
        return TEXT("The disk has no partition table.");
    }
    uint64_t entries_at = number(table.bytes + 72, 8);
    uint64_t entry_count = number(table.bytes + 80, 4);
    uint64_t entry_bytes = number(table.bytes + 84, 4);
    if (!disk_read(entries_at, (entry_count * entry_bytes + disk_bytes - 1) / disk_bytes, &table)) {
        return TEXT("The disk's partition table cannot be read.");
    }
    for (uint64_t entry = 0; entry < entry_count; entry++, table.bytes += entry_bytes) {
        if (text_same((struct text){table.bytes, 16}, (struct text){area_type, 16})) {
            area_at = number(table.bytes + 32, 8);
            area.blocks = (number(table.bytes + 40, 8) + 1 - area_at) / disk_fraction;
            return (struct text){};
        }
    }
    return TEXT("The disk has no storage area.");
}

struct text blocks_open(void) {
    static uint8_t journalled[most_changes * block_bytes];
    struct text data = {};
    struct text answer = {};
    struct text why = holds_ready() ? find_area() : TEXT("There is no memory to work in.");
    if (why.length > 0) {
        return why;
    }
    forget(false);
    const uint8_t *heading = block_read(0);
    if (heading == nullptr || !text_same((struct text){heading, 8}, TEXT("MARTINOS"))) {
        return TEXT("The disk's storage area has not been prepared.");
    }
    memcpy(&area, heading, sizeof area);
    // Finish a change that a crash interrupted after its list was written.
    if (disk_read(area_at + area.journal_at * disk_fraction, disk_fraction, &data) &&
        data.length == block_bytes && sealed(data.bytes)) {
        memcpy(&journal, data.bytes, sizeof journal);
        if (journal.count > 0 && journal.count <= most_changes) {
            if (!disk_read(area_at + (area.journal_at + 1) * disk_fraction,
                           journal.count * disk_fraction, &data)) {
                return TEXT("The journal cannot be read.");
            }
            memcpy(journalled, data.bytes, journal.count * block_bytes);
            for (uint64_t index = 0; index < journal.count; index++) {
                contents[index] = journalled + index * block_bytes;
            }
            disk_begin(TEXT("WRITE"));
            finish_runs();
            finish_data();
            if (!disk_send(&answer)) {
                return TEXT("The journal cannot be finished.");
            }
            forget(false);
        }
    }
    return (struct text){};
}

struct text blocks_prepare(uint64_t journal_blocks) {
    struct text answer = {};
    struct text why = holds_ready() ? find_area() : TEXT("There is no memory to work in.");
    if (why.length > 0) {
        return why;
    }
    forget(false);
    memcpy(area.mark, "MARTINOS", sizeof area.mark);
    area.journal_at = 1;
    area.journal_blocks = journal_blocks;
    area.map_at = area.journal_at + area.journal_blocks;
    area.map_blocks = (area.blocks + map_bits - 1) / map_bits;
    area.files_at = 0;
    uint64_t used = area.map_at + area.map_blocks;
    if (journal_blocks < 2 || used >= area.blocks) {
        return TEXT("The storage area is too small for that journal.");
    }
    // The journal must read as empty before anything is kept through it.
    journal.count = 0;
    disk_begin(TEXT("WRITE"));
    finish_runs();
    finish_data();
    if (!disk_send(&answer)) {
        return TEXT("The disk cannot be written.");
    }
    for (uint64_t block = area.map_at; block < used; block++) {
        block_fresh(block);
    }
    for (uint64_t block = 0; block < used; block++) {
        map_set(block, true);
    }
    area_changed();
    return (struct text){};
}

void area_changed(void) {
    uint8_t *heading = block_fresh(0);
    if (heading != nullptr) {
        memcpy(heading, &area, sizeof area);
    }
}
