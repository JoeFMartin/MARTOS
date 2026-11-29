#include "file.h"
#include "blocks.h"
#include "declared.h"

// Numbers in blocks are stored lowest byte first.
static uint64_t get(const uint8_t *block, uint64_t at, uint64_t bytes) {
    uint64_t value = 0;
    memcpy(&value, block + at, bytes);
    return value;
}

static void set(uint8_t *block, uint64_t at, uint64_t bytes, uint64_t value) {
    memcpy(block + at, &value, bytes);
}

// A file's heading block: three numbers, then the blocks of its slot tables. A slot
// table is nothing but the first block of each slot it covers.
enum { heading_records = 0, heading_bytes = 8, heading_slots = 16, heading_tables = 24 };
constexpr uint64_t table_slots = payload / 8;
constexpr uint64_t most_tables = (payload - heading_tables) / 8;

// A slot is a chain of blocks. Each starts with the next block of the chain and how
// many bytes of entries follow. An entry is a length, a version, and that many bytes:
// the record itself, or for a long record its identifier, followed by the run of
// blocks the record is in and the record's length.
enum { chain_next = 0, chain_used = 8, chain_entries = 16 };
enum { entry_length = 0, entry_version = 4, entry_bytes = 8 };
constexpr uint64_t chain_room = payload - chain_entries;
constexpr uint32_t is_long = 1u << 31;
constexpr uint64_t long_tail = 16; // the run's first block and the record's length
constexpr uint64_t longest_short = longest_identifier; // a record over this gets a run of its own

// A file grows by a slot when its entries fill more of its slots' first blocks than
// the parameter FILL says, in hundredths, and shrinks by one when they fill less than
// a third of that.

// Where the entries of a slot are held while the slot is split or merged.
static uint8_t moving[64 * block_bytes];

static uint64_t entry_size(const uint8_t *entry) {
    uint64_t length = get(entry, entry_length, 4);
    return entry_bytes + (length & ~is_long) + (length & is_long ? long_tail : 0);
}

static struct text entry_identifier(const uint8_t *entry) {
    struct text bytes = {entry + entry_bytes, get(entry, entry_length, 4) & ~is_long};
    return record_part(bytes, 0, 0, 0);
}

static uint64_t hash(struct text identifier) {
    uint64_t value = 0xcbf29ce484222325;
    for (uint64_t at = 0; at < identifier.length; at++) {
        value = (value ^ identifier.bytes[at]) * 0x100000001b3;
    }
    return value;
}

// The largest power of two that is not more than slots.
static uint64_t level(uint64_t slots) {
    uint64_t power = 1;
    while (power * 2 <= slots) {
        power *= 2;
    }
    return power;
}

// Growing hashing: slots up to the split point have been divided in two already.
static uint64_t slot_of(struct text identifier, uint64_t slots) {
    uint64_t slot = hash(identifier) % level(slots);
    return slot < slots - level(slots) ? hash(identifier) % (2 * level(slots)) : slot;
}

// Returns the first block of a slot's chain, or 0.
static uint64_t slot_first(uint64_t file, uint64_t slot) {
    const uint8_t *heading = block_read(file);
    const uint8_t *table =
        heading == nullptr ? nullptr
                           : block_read(get(heading, heading_tables + 8 * (slot / table_slots), 8));
    return table == nullptr ? 0 : get(table, 8 * (slot % table_slots), 8);
}

// Where an entry is: its block, its place in the block, and the block before in the chain.
struct place {
    uint64_t block;
    uint64_t at;
    uint64_t before;
};

static enum outcome find(uint64_t first, struct text identifier, struct place *place) {
    *place = (struct place){};
    for (uint64_t block = first, before = 0; block != 0;) {
        const uint8_t *bytes = block_read(block);
        if (bytes == nullptr) {
            return failed;
        }
        uint64_t end = chain_entries + get(bytes, chain_used, 8);
        for (uint64_t at = chain_entries; at < end; at += entry_size(bytes + at)) {
            if (text_same(entry_identifier(bytes + at), identifier)) {
                *place = (struct place){block, at, before};
                return fine;
            }
        }
        before = block;
        block = get(bytes, chain_next, 8);
    }
    return absent;
}

// Adds an entry to a chain: in the first block with room, or in a new last block.
static enum outcome chain_add(uint64_t first, const uint8_t *entry) {
    uint64_t size = entry_size(entry);
    uint64_t block = first;
    for (;;) {
        const uint8_t *bytes = block_read(block);
        if (bytes == nullptr) {
            return failed;
        }
        if (get(bytes, chain_used, 8) + size <= chain_room) {
            break;
        }
        uint64_t next = get(bytes, chain_next, 8);
        if (next == 0) {
            next = blocks_take(1);
            uint8_t *last = block_change(block);
            if (next == 0 || last == nullptr || block_fresh(next) == nullptr) {
                return failed;
            }
            set(last, chain_next, 8, next);
        }
        block = next;
    }
    uint8_t *bytes = block_change(block);
    if (bytes == nullptr) {
        return failed;
    }
    uint64_t used = get(bytes, chain_used, 8);
    memcpy(bytes + chain_entries + used, entry, size);
    set(bytes, chain_used, 8, used + size);
    return fine;
}

// Takes an entry out of its block. A block left empty leaves the chain, unless it is
// the chain's first. A long record's run is given back.
static enum outcome chain_remove(struct place place) {
    uint8_t *bytes = block_change(place.block);
    if (bytes == nullptr) {
        return failed;
    }
    const uint8_t *entry = bytes + place.at;
    uint64_t size = entry_size(entry);
    if (get(entry, entry_length, 4) & is_long) {
        const uint8_t *tail = entry + size - long_tail;
        blocks_give(get(tail, 0, 8), run_blocks(get(tail, 8, 8)));
    }
    uint64_t used = get(bytes, chain_used, 8) - size;
    for (uint64_t at = place.at; at < chain_entries + used; at++) {
        bytes[at] = bytes[at + size];
    }
    set(bytes, chain_used, 8, used);
    if (used == 0 && place.before != 0) {
        uint8_t *before = block_change(place.before);
        if (before == nullptr) {
            return failed;
        }
        set(before, chain_next, 8, get(bytes, chain_next, 8));
        blocks_give(place.block, 1);
    }
    return fine;
}

// Empties a slot into moving and returns how many bytes of entries that was. The
// slot keeps its first block if asked to; every other block is given back.
static bool slot_empty(uint64_t first, bool keep_first, uint64_t *moved) {
    *moved = 0;
    for (uint64_t block = first; block != 0;) {
        uint8_t *bytes = block == first && keep_first ? block_change(block) : nullptr;
        const uint8_t *read = bytes != nullptr ? bytes : block_read(block);
        if (read == nullptr || *moved + get(read, chain_used, 8) > sizeof moving) {
            return false;
        }
        uint64_t next = get(read, chain_next, 8);
        memcpy(moving + *moved, read + chain_entries, get(read, chain_used, 8));
        *moved += get(read, chain_used, 8);
        if (bytes != nullptr) {
            set(bytes, chain_next, 8, 0);
            set(bytes, chain_used, 8, 0);
        } else {
            blocks_give(block, 1);
        }
        block = next;
    }
    return true;
}

// Adds or removes one slot when the file's entries have outgrown or deserted its slots.
static enum outcome resize(uint64_t file) {
    uint8_t *heading = block_change(file);
    if (heading == nullptr) {
        return failed;
    }
    uint64_t slots = get(heading, heading_slots, 8);
    uint64_t filled = get(heading, heading_bytes, 8) * 100 / (slots * chain_room);
    bool grow = filled > parameter_fill && slots / table_slots < most_tables;
    bool shrink = !grow && slots > 1 && filled < parameter_fill / 3;
    if (!grow && !shrink) {
        return fine;
    }
    // Growing splits the slot at the split point into itself and a new last slot;
    // shrinking folds the last slot back into the one it was split from.
    uint64_t last = grow ? slots : slots - 1;
    uint64_t partner = last - level(last);
    uint64_t table = get(heading, heading_tables + 8 * (last / table_slots), 8);
    uint64_t partner_first = slot_first(file, partner);
    uint64_t last_first = grow ? blocks_take(1) : slot_first(file, last);
    uint64_t moved = 0;
    if (grow && last % table_slots == 0) {
        table = blocks_take(1);
        if (table == 0 || block_fresh(table) == nullptr) {
            return failed;
        }
        set(heading, heading_tables + 8 * (last / table_slots), 8, table);
    }
    uint8_t *slots_table = block_change(table);
    if (partner_first == 0 || last_first == 0 || slots_table == nullptr ||
        (grow && block_fresh(last_first) == nullptr)) {
        return failed;
    }
    if (!slot_empty(grow ? partner_first : last_first, grow, &moved)) {
        return fine; // too much in one slot to move at once: leave the file as it is
    }
    set(slots_table, 8 * (last % table_slots), 8, grow ? last_first : 0);
    set(heading, heading_slots, 8, grow ? slots + 1 : slots - 1);
    if (shrink && last % table_slots == 0) {
        blocks_give(table, 1);
        set(heading, heading_tables + 8 * (last / table_slots), 8, 0);
    }
    for (uint64_t at = 0; at < moved; at += entry_size(moving + at)) {
        bool to_last = grow && slot_of(entry_identifier(moving + at), slots + 1) == last;
        if (chain_add(to_last ? last_first : partner_first, moving + at) != fine) {
            return failed;
        }
    }
    return fine;
}

uint64_t file_create(void) {
    uint64_t file = blocks_take(1);
    uint64_t table = blocks_take(1);
    uint64_t first = blocks_take(1);
    uint8_t *heading = file == 0 ? nullptr : block_fresh(file);
    uint8_t *slots = table == 0 ? nullptr : block_fresh(table);
    if (heading == nullptr || slots == nullptr || first == 0 || block_fresh(first) == nullptr) {
        return 0;
    }
    set(heading, heading_slots, 8, 1);
    set(heading, heading_tables, 8, table);
    set(slots, 0, 8, first);
    return file;
}

enum outcome file_destroy(uint64_t file) {
    const uint8_t *heading = block_read(file);
    uint64_t slots = heading == nullptr ? 0 : get(heading, heading_slots, 8);
    uint64_t moved = 0;
    for (uint64_t slot = 0; slot < slots; slot++) {
        // Emptying a slot gives back its blocks; its long records' runs go one by one.
        uint64_t first = slot_first(file, slot);
        if (first == 0 || !slot_empty(first, false, &moved)) {
            return failed;
        }
        for (uint64_t at = 0; at < moved; at += entry_size(moving + at)) {
            if (get(moving + at, entry_length, 4) & is_long) {
                const uint8_t *tail = moving + at + entry_size(moving + at) - long_tail;
                blocks_give(get(tail, 0, 8), run_blocks(get(tail, 8, 8)));
            }
        }
    }
    for (uint64_t table = 0; table * table_slots < slots; table++) {
        heading = block_read(file);
        if (heading == nullptr) {
            return failed;
        }
        blocks_give(get(heading, heading_tables + 8 * table, 8), 1);
    }
    blocks_give(file, 1);
    return slots == 0 ? failed : fine;
}

// Adds the record an entry stands for to a set.
static bool entry_record(const uint8_t *entry, struct builder *to) {
    uint64_t length = get(entry, entry_length, 4);
    if ((length & is_long) == 0) {
        build_record(to, (struct text){entry + entry_bytes, length});
        return true;
    }
    const uint8_t *tail = entry + entry_size(entry) - long_tail;
    build_record(to, (struct text){});
    return run_read(get(tail, 0, 8), get(tail, 8, 8), to);
}

enum outcome file_get(uint64_t file, struct text identifier, struct builder *to,
                      uint64_t *version) {
    const uint8_t *heading = block_read(file);
    if (heading == nullptr) {
        return failed;
    }
    struct place place;
    uint64_t slot = slot_of(identifier, get(heading, heading_slots, 8));
    enum outcome outcome = find(slot_first(file, slot), identifier, &place);
    if (outcome != fine) {
        return outcome;
    }
    const uint8_t *bytes = block_read(place.block);
    if (bytes == nullptr) {
        return failed;
    }
    *version = get(bytes + place.at, entry_version, 4);
    return entry_record(bytes + place.at, to) ? fine : failed;
}

// Changes what a file's heading says it holds, then lets the file grow or shrink.
static enum outcome account_for(uint64_t file, int64_t records, int64_t bytes) {
    uint8_t *heading = block_change(file);
    if (heading == nullptr) {
        return failed;
    }
    set(heading, heading_records, 8, get(heading, heading_records, 8) + (uint64_t)records);
    set(heading, heading_bytes, 8, get(heading, heading_bytes, 8) + (uint64_t)bytes);
    return resize(file);
}

// Removes the entry with this identifier, if there is one, checking its version if
// asked to. Reports the version it had and the bytes its entry took.
static enum outcome take_out(uint64_t first, struct text identifier, uint64_t based_on,
                             uint64_t *version, uint64_t *size) {
    struct place place;
    enum outcome outcome = find(first, identifier, &place);
    *version = 0;
    *size = 0;
    if (outcome == fine) {
        const uint8_t *bytes = block_read(place.block);
        if (bytes == nullptr) {
            return failed;
        }
        *version = get(bytes + place.at, entry_version, 4);
        *size = entry_size(bytes + place.at);
        outcome = based_on != 0 && based_on != *version ? conflict : chain_remove(place);
    } else if (outcome == absent && based_on != 0) {
        outcome = conflict;
    }
    return outcome;
}

enum outcome file_put(uint64_t file, struct text record, uint64_t based_on) {
    static uint8_t entry[entry_bytes + longest_short + long_tail];
    const uint8_t *heading = block_read(file);
    struct text identifier = record_part(record, 0, 0, 0);
    if (heading == nullptr || identifier.length == 0 || identifier.length > longest_short) {
        return failed;
    }
    uint64_t first = slot_first(file, slot_of(identifier, get(heading, heading_slots, 8)));
    uint64_t version = 0;
    uint64_t old_size = 0;
    enum outcome outcome = take_out(first, identifier, based_on, &version, &old_size);
    if (outcome != fine && outcome != absent) {
        return outcome;
    }
    set(entry, entry_version, 4, version + 1);
    if (record.length <= longest_short) {
        set(entry, entry_length, 4, record.length);
        memcpy(entry + entry_bytes, record.bytes, record.length);
    } else {
        uint64_t run = blocks_take(run_blocks(record.length));
        if (run == 0 || !run_write(run, record)) {
            return failed;
        }
        set(entry, entry_length, 4, identifier.length | is_long);
        memcpy(entry + entry_bytes, identifier.bytes, identifier.length);
        set(entry, entry_bytes + identifier.length, 8, run);
        set(entry, entry_bytes + identifier.length + 8, 8, record.length);
    }
    if (chain_add(first, entry) != fine) {
        return failed;
    }
    return account_for(file, outcome == absent ? 1 : 0,
                       (int64_t)entry_size(entry) - (int64_t)old_size);
}

enum outcome file_remove(uint64_t file, struct text identifier, uint64_t based_on) {
    const uint8_t *heading = block_read(file);
    if (heading == nullptr) {
        return failed;
    }
    uint64_t first = slot_first(file, slot_of(identifier, get(heading, heading_slots, 8)));
    uint64_t version = 0;
    uint64_t old_size = 0;
    enum outcome outcome = take_out(first, identifier, based_on, &version, &old_size);
    return outcome == fine ? account_for(file, -1, -(int64_t)old_size) : outcome;
}

void version_add(struct builder *versions, uint64_t version) {
    bool first = versions->bytes[versions->length - 1] == field_mark;
    build_number(versions, first ? 0 : value_mark, version);
}

enum outcome file_scan(uint64_t file, uint64_t *slot, struct builder *to,
                       struct builder *versions) {
    const uint8_t *heading = block_read(file);
    uint64_t slots = heading == nullptr ? 0 : get(heading, heading_slots, 8);
    uint64_t started_at = *slot;
    for (; *slot < slots; ++*slot) {
        struct builder before = *to;
        struct builder versions_before = *versions;
        for (uint64_t block = slot_first(file, *slot); block != 0;) {
            const uint8_t *bytes = block_read(block);
            if (bytes == nullptr) {
                return failed;
            }
            uint64_t end = chain_entries + get(bytes, chain_used, 8);
            for (uint64_t at = chain_entries; at < end; at += entry_size(bytes + at)) {
                version_add(versions, get(bytes + at, entry_version, 4));
                if (!entry_record(bytes + at, to)) {
                    return failed;
                }
            }
            block = get(bytes, chain_next, 8);
        }
        if (to->full || versions->full) {
            // This slot did not fit: take it back out, and carry on from it next time.
            *to = before;
            *versions = versions_before;
            return *slot == started_at ? failed : fine;
        }
    }
    *slot = 0;
    return slots == 0 ? failed : fine;
}
