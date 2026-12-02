// The reader of FAT volumes (spec section 11, "The stick as a file"): serves what is on
// a storage device from outside as two files. OUTSIDE has a record for each text file:
// its identifier is the file's path in capitals and each line is a field, the shape of
// a record of SOURCE. OUTSIDE.RAW has a raw record for every file, text or not. An
// identifier that ends in / stands for every file in that folder and the folders in it.
// Writing a record writes the file, making the folders its path names; deleting one
// removes the file.
// The device is read in blocks through the module that drives it; nothing here knows
// what kind of device that is.
#include "declared.h"

constexpr uint64_t block = 512;

// The module that drives the device, and how the volume on it is laid out: places are
// counted in blocks from the start of the device, clusters from 2.
static uint8_t driver_bytes[32];
static struct text driver;
static uint64_t cluster_blocks;
static uint64_t tables;       // where the table of cluster chains begins
static uint64_t table_blocks; // how long that table is
static uint64_t table_count;  // and how many copies of it follow one another
static uint64_t notes;        // FAT32: the block that notes how much is free; 0 if none
static uint64_t free_from;    // where the look for a free cluster carries on
static uint64_t top;          // the top folder: where it begins, or its first cluster
static uint64_t top_blocks;   // how long the top folder is, if it is kept apart; else 0
static uint64_t data;         // where cluster 2 begins
static uint64_t clusters;     // one more than the highest cluster's number
static bool wide;             // a chain's links are four bytes each (FAT32), not two

// The biggest file that is served, and room for it up to the end of its last cluster.
constexpr uint64_t most = 4 << 20;
static uint8_t file[most + 128 * block];

static uint64_t number(const uint8_t *at, uint64_t bytes) {
    uint64_t value = 0;
    while (bytes > 0) {
        value = value << 8 | at[--bytes];
    }
    return value;
}

// Reads blocks of the device into memory. Returns false if they cannot be read.
static bool blocks_read(uint64_t first, uint64_t count, uint8_t *to) {
    uint8_t bytes[64];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    struct text record = {};
    if (driver.length == 0) {
        return false;
    }
    build_record(&ask, TEXT("READ"));
    build_number(&ask, field_mark, first);
    build_number(&ask, field_mark, count);
    struct text answer = module_call(driver, built(&ask));
    if (reply_failed(&answer, &why) || !set_next(&answer, &record) ||
        record_raw(record).length < count * block) {
        return false;
    }
    memcpy(to, record_raw(record).bytes, count * block);
    return true;
}

// The one block kept in memory, so that it need not be read twice running, and so
// that a change to it can be written back.
static uint8_t kept[block];
static uint64_t kept_after; // one more than the block kept; 0 for none

// Writes blocks of the device. Returns false if they cannot be written.
static bool blocks_write(uint64_t first, uint64_t count, const uint8_t *from) {
    static uint8_t ask_bytes[128 * block + 64];
    struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
    struct text why = {};
    if (driver.length == 0) {
        return false;
    }
    if (from != kept && kept_after > first && kept_after <= first + count) {
        kept_after = 0; // the block kept is being written over
    }
    build_record(&ask, TEXT("WRITE"));
    build_number(&ask, field_mark, first);
    build_record(&ask, TEXT("DATA"));
    build_field(&ask, (struct text){from, count * block});
    struct text answer = module_call(driver, built(&ask));
    return !reply_failed(&answer, &why);
}

// Writes the block kept back where it came from, after a change to it.
static bool kept_write(void) { return kept_after != 0 && blocks_write(kept_after - 1, 1, kept); }

// Returns one block, kept until another is asked for; null if it cannot be read.
static const uint8_t *block_at(uint64_t place) {
    if (driver.length == 0 || kept_after != place + 1) {
        kept_after = 0;
        if (!blocks_read(place, 1, kept)) {
            return nullptr;
        }
        kept_after = place + 1;
    }
    return kept;
}

// Says whether a FAT volume begins at a block, and if so notes how it is laid out.
static bool volume_at(uint64_t first) {
    const uint8_t *boot = block_at(first);
    if (boot == nullptr || boot[510] != 0x55 || boot[511] != 0xaa ||
        (boot[0] != 0xeb && boot[0] != 0xe9) || number(boot + 11, 2) != block || boot[13] == 0 ||
        boot[16] == 0 || number(boot + 14, 2) == 0) {
        return false;
    }
    uint64_t top_entries = number(boot + 17, 2);
    uint64_t blocks = number(boot + 19, 2) != 0 ? number(boot + 19, 2) : number(boot + 32, 4);
    uint64_t table = number(boot + 22, 2) != 0 ? number(boot + 22, 2) : number(boot + 36, 4);
    uint64_t after_tables = first + number(boot + 14, 2) + boot[16] * table;
    uint64_t apart = (top_entries * 32 + block - 1) / block;
    if (first + blocks <= after_tables + apart) {
        return false;
    }
    cluster_blocks = boot[13];
    tables = first + number(boot + 14, 2);
    table_blocks = table;
    table_count = boot[16];
    free_from = 2;
    data = after_tables + apart;
    clusters = (first + blocks - data) / cluster_blocks + 2;
    // The count of clusters says how wide the links are. Fewer than 4085 would be the
    // oldest kind, with links of a byte and a half, which is not read.
    wide = clusters - 2 >= 65525;
    top = wide ? number(boot + 44, 4) : after_tables;
    top_blocks = wide ? 0 : apart;
    notes = wide && number(boot + 48, 2) != 0 ? first + number(boot + 48, 2) : 0;
    return clusters - 2 >= 4085;
}

// Finds the volume: at the start of the device, or in one of the parts its table of
// parts names, in either of the two ways such a table is written (MBR and GPT).
static bool volume_find(void) {
    uint8_t parts[block];
    const uint8_t *first = block_at(0);
    bool newer = false;
    if (first == nullptr || volume_at(0)) {
        return first != nullptr;
    }
    memcpy(parts, block_at(0), block);
    for (const uint8_t *part = parts + 446; part < parts + 510; part += 16) {
        newer = newer || part[4] == 0xee;
        if (part[4] != 0xee && number(part + 8, 4) != 0 && volume_at(number(part + 8, 4))) {
            return true;
        }
    }
    const uint8_t *heading = newer ? block_at(1) : nullptr;
    uint64_t entries = heading == nullptr ? 0 : number(heading + 72, 8);
    uint64_t count = heading == nullptr ? 0 : number(heading + 80, 4);
    uint64_t size = heading == nullptr ? 0 : number(heading + 84, 4);
    for (uint64_t index = 0; size >= 48 && size <= block && index < count && index < 128; index++) {
        const uint8_t *entry = block_at(entries + index * size / block);
        uint64_t begins = entry == nullptr ? 0 : number(entry + index * size % block + 32, 8);
        if (begins != 0 && volume_at(begins)) {
            return true;
        }
    }
    return false;
}

// The cluster after one in its chain, or 0 at the chain's end.
static uint64_t cluster_next(uint64_t cluster) {
    uint64_t at = cluster * (wide ? 4 : 2);
    const uint8_t *table = block_at(tables + at / block);
    uint64_t next = table == nullptr ? 0 : number(table + at % block, wide ? 4 : 2);
    next &= wide ? 0x0fffffff : 0xffff;
    return next >= 2 && next < clusters ? next : 0;
}

static uint64_t cluster_place(uint64_t cluster) { return data + (cluster - 2) * cluster_blocks; }

// Sets a cluster's link, in each copy of the table.
static bool link_set(uint64_t cluster, uint64_t next) {
    uint64_t at = cluster * (wide ? 4 : 2);
    for (uint64_t copy = 0; copy < table_count; copy++) {
        if (block_at(tables + copy * table_blocks + at / block) == nullptr) {
            return false;
        }
        for (uint64_t byte = 0; byte < (wide ? 4 : 2); byte++) {
            kept[at % block + byte] = (uint8_t)(next >> 8 * byte);
        }
        if (!kept_write()) {
            return false;
        }
    }
    return true;
}

// Takes a free cluster and marks it the last of a chain, after another cluster of
// that chain if one is given. Returns 0 if the volume is full or cannot be written.
static uint64_t cluster_new(uint64_t after) {
    constexpr uint64_t last = 0x0fffffff;
    for (uint64_t tried = 2; tried < clusters; tried++) {
        uint64_t at = free_from * (wide ? 4 : 2);
        const uint8_t *table = block_at(tables + at / block);
        uint64_t taken = free_from;
        free_from = free_from + 1 < clusters ? free_from + 1 : 2;
        if (table == nullptr) {
            return 0;
        }
        if ((number(table + at % block, wide ? 4 : 2) & last) == 0) {
            return link_set(taken, last) && (after == 0 || link_set(after, taken)) ? taken : 0;
        }
    }
    return 0;
}

// Gives back every cluster of a chain.
static void chain_free(uint64_t cluster) {
    while (cluster >= 2) {
        uint64_t next = cluster_next(cluster);
        link_set(cluster, 0);
        cluster = next;
    }
}

// Fills a cluster with noughts, as a folder's new cluster must be.
static bool cluster_clear(uint64_t cluster) {
    static uint8_t nothing[128 * block];
    return blocks_write(cluster_place(cluster), cluster_blocks, nothing);
}

// A place in a folder: the next of its entries to look at.
struct place {
    bool apart;       // it is the top folder of a volume that keeps that apart
    uint64_t cluster; // else the cluster being read; 0 past the folder's end
    uint64_t at;      // the entry, counted within the cluster or the top folder
};

static struct place place_of(uint64_t cluster) { return (struct place){.cluster = cluster}; }

static struct place place_top(void) { return wide ? place_of(top) : (struct place){.apart = true}; }

// A file or a folder as its folder describes it. The name is UTF-8, in capitals.
struct entry {
    uint8_t name[780];
    uint64_t length;
    bool folder;
    uint64_t cluster;
    uint64_t size;
    uint8_t brief[11];  // its short name, as the folder holds it
    struct place first; // where in the folder its entries begin, the long name's first
    uint64_t slots;     // and how many entries they are
};

// Adds a character to an entry's name.
static void name_add(struct entry *entry, uint64_t character) {
    uint8_t *to = entry->name + entry->length;
    character = character >= 'a' && character <= 'z' ? character - 32 : character;
    character = character >= 0xd800 && character < 0xe000 ? '?' : character;
    if (character < 0x80) {
        to[0] = (uint8_t)character;
        entry->length += 1;
    } else if (character < 0x800) {
        to[0] = (uint8_t)(0xc0 | character >> 6);
        to[1] = (uint8_t)(0x80 | (character & 0x3f));
        entry->length += 2;
    } else {
        to[0] = (uint8_t)(0xe0 | character >> 12);
        to[1] = (uint8_t)(0x80 | (character >> 6 & 0x3f));
        to[2] = (uint8_t)(0x80 | (character & 0x3f));
        entry->length += 3;
    }
}

// Takes the next file or folder off a folder. Returns false at the folder's end. An
// entry is 32 bytes. A long name comes before its entry, in entries of their own that
// hold 13 characters each, the last piece first; without one the name is the short
// one, eight characters and three.
static const uint8_t where[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};

// Returns the entry a place in a folder is at, in the block kept, or null past the
// folder's end. If the folder is to grow, one that ends there is given another
// cluster, cleared, unless it is a top folder that is kept apart, which cannot grow.
static uint8_t *slot(struct place *place, bool grow) {
    if (!place->apart && place->at == cluster_blocks * block / 32) {
        uint64_t next = cluster_next(place->cluster);
        if (next == 0 && grow) {
            next = cluster_new(place->cluster);
            next = next != 0 && cluster_clear(next) ? next : 0;
        }
        place->cluster = next;
        place->at = 0;
    }
    if (place->apart ? place->at == top_blocks * block / 32 : place->cluster < 2) {
        return nullptr;
    }
    uint64_t begins = place->apart ? top : cluster_place(place->cluster);
    return block_at(begins + place->at * 32 / block) == nullptr ? nullptr
                                                                : kept + place->at * 32 % block;
}

static bool folder_next(struct place *place, struct entry *entry) {
    uint16_t named[260];
    uint64_t named_length = 0;
    for (;;) {
        const uint8_t *found = slot(place, false);
        if (found == nullptr || found[0] == 0) {
            return false;
        }
        if (named_length == 0) {
            entry->first = *place;
            entry->slots = 0;
        }
        entry->slots++;
        place->at++;
        if (found[0] == 0xe5 || (found[11] != 0x0f && (found[11] & 0x08) != 0)) {
            named_length = 0; // a deleted entry, or the volume's own name
        } else if (found[11] == 0x0f) {
            uint64_t piece = ((found[0] & 0x3f) - 1) * 13;
            for (uint64_t index = 0; index < 13 && piece + index < 260; index++) {
                named[piece + index] = (uint16_t)number(found + where[index], 2);
            }
            named_length = (found[0] & 0x40) != 0 && piece + 13 <= 260 ? piece + 13 : named_length;
        } else {
            entry->length = 0;
            memcpy(entry->brief, found, sizeof entry->brief);
            entry->folder = (found[11] & 0x10) != 0;
            entry->cluster = number(found + 26, 2) | (wide ? number(found + 20, 2) << 16 : 0);
            entry->size = number(found + 28, 4);
            for (uint64_t index = 0;
                 index < named_length && named[index] != 0 && named[index] != 0xffff; index++) {
                name_add(entry, named[index]);
            }
            for (uint64_t index = 0; named_length == 0 && index < 11; index++) {
                if (index == 8 && found[8] != ' ') {
                    name_add(entry, '.');
                }
                if (found[index] != ' ') {
                    name_add(entry, found[index] < 0x80 ? found[index] : '?');
                }
            }
            named_length = 0;
            if (entry->name[0] != '.' || (entry->length > 1 && entry->name[1] != '.')) {
                return true; // not the folder's entries for itself and the one above
            }
        }
    }
}

// Finds what a path names, its parts divided by /. Nothing names the top folder.
static bool find(struct text path, struct entry *entry) {
    struct place place = place_top();
    entry->folder = true;
    entry->cluster = 0;
    while (path.length > 0) {
        struct text part = {path.bytes, 0};
        bool found = false;
        while (part.length < path.length && part.bytes[part.length] != '/') {
            part.length++;
        }
        uint64_t taken = part.length < path.length ? part.length + 1 : part.length;
        path.bytes += taken;
        path.length -= taken;
        bool inside = entry->folder; // a file has nothing in it to look through
        while (inside && !found && folder_next(&place, entry)) {
            found = text_same((struct text){entry->name, entry->length}, part);
        }
        if (!found) {
            return false;
        }
        place = place_of(entry->cluster);
    }
    return true;
}

// Reads a file's bytes into file. Returns false if it is too big or cannot be read.
static bool file_read(const struct entry *entry) {
    uint64_t cluster = entry->cluster;
    for (uint64_t done = 0; done < entry->size; done += cluster_blocks * block) {
        if (entry->size > most || cluster < 2 ||
            !blocks_read(data + (cluster - 2) * cluster_blocks, cluster_blocks, file + done)) {
            return false;
        }
        cluster = cluster_next(cluster);
    }
    return entry->size <= most;
}

// What a request asks for, and how far the reply has got.
static struct builder *out;
static bool raw;         // the file is OUTSIDE.RAW: every file, as its bytes
static uint64_t passed;  // files come to so far
static uint64_t from;    // the first of them to give
static uint64_t given;   // how many have been given
static uint64_t portion; // the most to give; 0 for no limit
static bool more;        // files were left for the next portion

// Gives a file: adds its record to the reply. As text that is its lines, each a
// field, whichever way the lines end; a file that is not text is passed over. Returns
// false once the portion is full.
static bool give(struct text path, const struct entry *entry) {
    if (passed++ < from) {
        return true;
    }
    if ((portion != 0 && given == portion) ||
        out->capacity - out->length < entry->size + path.length + 64) {
        more = true;
        passed--;
        return false;
    }
    if (!file_read(entry)) {
        return true;
    }
    struct text bytes = {file, entry->size};
    for (uint64_t at = 0; !raw && at < bytes.length; at++) {
        uint8_t byte = bytes.bytes[at];
        if (byte < 9 || (byte > 13 && byte < 32) || byte >= 0xf8) {
            return true;
        }
    }
    build_record(out, path);
    if (raw) {
        build_field(out, bytes);
    } else if (bytes.length >= 3 && number(bytes.bytes, 3) == 0xbfbbef) {
        bytes.bytes += 3; // the mark some programs put at the start of UTF-8 text
        bytes.length -= 3;
    }
    for (uint64_t start = 0, at = 0; !raw && at <= bytes.length; at++) {
        if (at < bytes.length && bytes.bytes[at] != '\n') {
            continue;
        }
        uint64_t end = at > start && bytes.bytes[at - 1] == '\r' ? at - 1 : at;
        if (at < bytes.length || end > start) {
            build_field(out, (struct text){bytes.bytes + start, end - start});
        }
        start = at + 1;
    }
    given++;
    return true;
}

// Gives every file of a folder and of the folders in it, eight deep at most. The
// path so far, with the / after it, is in path_bytes.
static uint8_t path_bytes[1024];

// Copies an identifier into path_bytes in capitals, and returns it there.
static struct text path_of(struct text name) {
    uint64_t length = 0;
    for (; length < name.length && length < sizeof path_bytes - 1; length++) {
        uint8_t byte = name.bytes[length];
        path_bytes[length] = byte >= 'a' && byte <= 'z' ? byte - 32 : byte;
    }
    return (struct text){path_bytes, length};
}

static bool walk(struct place place, uint64_t length, int depth) {
    struct entry entry;
    while (folder_next(&place, &entry)) {
        uint64_t whole = length + entry.length;
        if (whole + 1 > sizeof path_bytes) {
            continue;
        }
        memcpy(path_bytes + length, entry.name, entry.length);
        path_bytes[whole] = '/';
        if (entry.folder ? depth < 8 && !walk(place_of(entry.cluster), whole + 1, depth + 1)
                         : !give((struct text){path_bytes, whole}, &entry)) {
            return false;
        }
    }
    return true;
}

// READ and SCAN. A READ's field 2 holds the identifiers wanted, as values; the reply's
// first record says of each whether it was there. A SCAN's field 2 is where to carry
// on from and its field 3 the most records to give; the reply's first record holds
// how many it gives and, if there are more, where to carry on. That first record is
// written last, into room left for it before the others.
static void serve(const struct request *request, struct builder *reply) {
    static uint8_t reply_bytes[8 << 20];
    struct text wanted = record_part(request->record, 2, 0, 0);
    bool scan = text_same(record_part(request->record, 0, 0, 0), TEXT("SCAN"));
    uint64_t room = 64 + (wanted.length < 65536 ? wanted.length : 65536);
    struct builder first = {.bytes = file, .capacity = room};
    struct builder records = {.bytes = reply_bytes + room, .capacity = sizeof reply_bytes - room};
    out = &records;
    raw = text_same(record_part(request->record, 1, 1, 0), TEXT("OUTSIDE.RAW"));
    passed = given = 0;
    from = scan ? text_number(wanted) : 0;
    portion = scan ? text_number(record_part(request->record, 3, 0, 0)) : 0;
    more = false;
    if (scan) {
        walk(place_top(), 0, 0);
    }
    static uint8_t there[4096]; // of each identifier asked for, whether it was there
    uint64_t asked = 0;
    for (; !scan && asked < sizeof there && record_part(wanted, 0, asked + 1, 0).length > 0;
         asked++) {
        struct text name = record_part(wanted, 0, asked + 1, 0);
        struct entry entry;
        uint64_t length = path_of(name).length;
        bool folder = length > 0 && path_bytes[length - 1] == '/';
        uint64_t before = given;
        length -= folder ? 1 : 0;
        if (find((struct text){path_bytes, length}, &entry) && entry.folder == folder) {
            if (folder) {
                path_bytes[length] = '/';
                walk(entry.cluster == 0 ? place_top() : place_of(entry.cluster),
                     length > 0 ? length + 1 : 0, 0);
            } else {
                give((struct text){path_bytes, length}, &entry);
            }
        }
        there[asked] = given > before ? '1' : '0';
    }
    // The first record, now that what it says is known. (The room for a file's bytes
    // is free again, and is where it is put together.)
    build_record(&first, TEXT("OK"));
    if (scan) {
        build_number(&first, field_mark, given);
        if (more) {
            build_number(&first, field_mark, passed);
        }
    }
    for (uint64_t index = 0; index < asked; index++) {
        build_part(&first, index == 0 ? field_mark : value_mark, (struct text){there + index, 1});
    }
    memcpy(reply_bytes + room - first.length, file, first.length);
    *reply = (struct builder){.bytes = reply_bytes + room - first.length,
                              .capacity = sizeof reply_bytes - room + first.length,
                              .length = first.length + records.length,
                              .full = records.full || more};
    if (reply->full && !scan) {
        reply_error(reply, TEXT("That is more than one reply can hold."));
    }
    reply->full = false;
}

void do_read(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_scan(const struct request *request, struct builder *reply) { serve(request, reply); }

// Adds an entry to a folder, at its end. A name that a short name can hold (eight
// characters and three, in capitals) needs only that; any other gets a short name made
// from it, one no other entry of the folder has, and the long name in entries before it.
static bool entry_add(struct place folder, struct text name, bool is_folder, uint64_t cluster,
                      uint64_t size) {
    uint8_t brief[11];
    uint16_t units[261];
    uint64_t unit_count = 0;
    uint64_t dot = name.length;
    bool plain = true;
    for (struct text rest = name; rest.length > 0 && unit_count < 255;) {
        uint32_t character = text_character(&rest);
        units[unit_count++] = (uint16_t)(character < 0x10000 ? character : '?');
    }
    for (uint64_t at = 0; at < name.length; at++) {
        uint8_t byte = name.bytes[at];
        dot = byte == '.' ? at : dot;
        plain = plain && (byte == '.' || byte == '_' || byte == '-' ||
                          (byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z'));
    }
    uint64_t ending = dot < name.length ? name.length - dot - 1 : 0;
    plain = plain && dot >= 1 && dot <= 8 && ending <= 3;
    for (uint64_t at = 0; at < dot; at++) {
        plain = plain && name.bytes[at] != '.';
    }
    for (uint64_t number_of = 1; number_of < 1000; number_of++) {
        struct place look = folder;
        struct entry other;
        bool taken = false;
        uint64_t digits = number_of < 10 ? 1 : number_of < 100 ? 2 : 3;
        memset(brief, ' ', sizeof brief);
        for (uint64_t at = 0, to = 0; at < dot && to < (plain ? 8 : 7 - digits); at++) {
            uint8_t byte = name.bytes[at];
            brief[to++] = (byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') ? byte : '_';
        }
        for (uint64_t at = 0; at < ending && at < 3; at++) {
            uint8_t byte = name.bytes[dot + 1 + at];
            brief[8 + at] =
                (byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') ? byte : '_';
        }
        for (uint64_t to = 0; !plain && to < 8; to++) {
            if (brief[to] == ' ' || to == 7 - digits) {
                brief[to++] = '~';
                for (uint64_t digit = digits; digit > 0; digit--) {
                    uint64_t power = digit == 3 ? 100 : digit == 2 ? 10 : 1;
                    brief[to++] = (uint8_t)('0' + number_of / power % 10);
                }
                break;
            }
        }
        while (!plain && !taken && folder_next(&look, &other)) {
            taken = text_same((struct text){other.brief, 11}, (struct text){brief, 11});
        }
        if (!taken) {
            break;
        }
    }
    // The end of the folder: the first entry that begins with a nought.
    uint8_t *found = slot(&folder, true);
    while (found != nullptr && found[0] != 0) {
        folder.at++;
        found = slot(&folder, true);
    }
    uint8_t sum = 0;
    for (uint64_t at = 0; at < sizeof brief; at++) {
        sum = (uint8_t)((sum & 1) << 7 | sum >> 1) + brief[at];
    }
    uint64_t pieces = plain ? 0 : (unit_count + 12) / 13;
    for (uint64_t piece = pieces; found != nullptr && piece > 0; piece--) {
        memset(found, 0, 32);
        found[0] = (uint8_t)(piece | (piece == pieces ? 0x40 : 0));
        found[11] = 0x0f;
        found[13] = sum;
        for (uint64_t index = 0; index < 13; index++) {
            uint64_t at = (piece - 1) * 13 + index;
            uint16_t unit = at < unit_count ? units[at] : at == unit_count ? 0 : 0xffff;
            found[where[index]] = (uint8_t)unit;
            found[where[index] + 1] = (uint8_t)(unit >> 8);
        }
        folder.at++;
        found = kept_write() ? slot(&folder, true) : nullptr;
    }
    if (found == nullptr) {
        return false;
    }
    memset(found, 0, 32);
    memcpy(found, brief, sizeof brief);
    found[11] = is_folder ? 0x10 : 0x20;
    found[16] = found[24] = 0x21; // the first day the format can name; nothing here knows the date
    found[20] = (uint8_t)(wide ? cluster >> 16 : 0);
    found[21] = (uint8_t)(wide ? cluster >> 24 : 0);
    found[26] = (uint8_t)cluster;
    found[27] = (uint8_t)(cluster >> 8);
    for (uint64_t byte = 0; byte < 4; byte++) {
        found[28 + byte] = (uint8_t)(size >> 8 * byte);
    }
    return kept_write();
}

// Before the first change to a volume that notes how much of it is free (FAT32), the
// note is marked as not to be trusted, since nothing here keeps it up.
static void changing(void) {
    if (notes != 0 && block_at(notes) != nullptr && number(kept, 4) == 0x41615252) {
        memset(kept + 488, 0xff, 8);
        kept_write();
    }
    notes = 0;
}

// Takes a file out of its folder and gives back its clusters.
static bool file_remove(const struct entry *entry) {
    struct place place = entry->first;
    for (uint64_t index = 0; index < entry->slots; index++, place.at++) {
        uint8_t *found = slot(&place, false);
        if (found == nullptr) {
            return false;
        }
        found[0] = 0xe5;
        if (!kept_write()) {
            return false;
        }
    }
    chain_free(entry->cluster);
    return true;
}

// Writes a file: makes the folders its path names if they are not there, takes away
// a file of that name, and writes the bytes. Returns why it could not, or nothing.
static struct text file_write(struct text path, struct text bytes) {
    static uint8_t tail[128 * block];
    struct place folder = place_top();
    uint64_t folder_cluster = 0;
    struct entry entry;
    for (;;) {
        struct place look = folder;
        struct text part = {path.bytes, 0};
        bool found = false;
        while (part.length < path.length && part.bytes[part.length] != '/') {
            part.length++;
        }
        bool last = part.length == path.length;
        while (!found && folder_next(&look, &entry)) {
            found = text_same((struct text){entry.name, entry.length}, part);
        }
        if (part.length == 0 || part.length > 255 || (found && entry.folder == last)) {
            return last ? TEXT("That is no name for a file, or a folder has it.")
                        : TEXT("A file has the name of a folder the path needs.");
        }
        if (last) {
            if (found && !file_remove(&entry)) {
                return TEXT("The file there could not be taken away.");
            }
            path = part;
            break;
        }
        if (!found) {
            // A new folder: one cluster, which begins with entries for itself and for
            // the folder it is in (0 for the top one).
            entry.cluster = cluster_new(0);
            if (entry.cluster == 0 || !cluster_clear(entry.cluster) ||
                block_at(cluster_place(entry.cluster)) == nullptr) {
                return TEXT("The device is full, or cannot be written.");
            }
            memset(kept, ' ', 11);
            memset(kept + 32, ' ', 11);
            kept[0] = kept[32] = kept[33] = '.';
            kept[11] = kept[43] = 0x10;
            kept[16] = kept[24] = kept[48] = kept[56] = 0x21;
            kept[20] = (uint8_t)(wide ? entry.cluster >> 16 : 0);
            kept[21] = (uint8_t)(wide ? entry.cluster >> 24 : 0);
            kept[26] = (uint8_t)entry.cluster;
            kept[27] = (uint8_t)(entry.cluster >> 8);
            kept[52] = (uint8_t)(wide ? folder_cluster >> 16 : 0);
            kept[53] = (uint8_t)(wide ? folder_cluster >> 24 : 0);
            kept[58] = (uint8_t)folder_cluster;
            kept[59] = (uint8_t)(folder_cluster >> 8);
            uint64_t made = entry.cluster;
            if (!kept_write() || !entry_add(folder, part, true, made, 0)) {
                return TEXT("The device is full, or cannot be written.");
            }
            entry.cluster = made;
        }
        folder = place_of(entry.cluster);
        folder_cluster = entry.cluster;
        path.bytes += part.length + 1;
        path.length -= part.length + 1;
    }
    uint64_t first = 0;
    uint64_t cluster_bytes = cluster_blocks * block;
    for (uint64_t done = 0, cluster = 0; done < bytes.length; done += cluster_bytes) {
        const uint8_t *source = bytes.bytes + done;
        cluster = cluster_new(cluster);
        first = first == 0 ? cluster : first;
        if (bytes.length - done < cluster_bytes) {
            memset(tail, 0, cluster_bytes);
            memcpy(tail, source, bytes.length - done);
            source = tail;
        }
        if (cluster == 0 || !blocks_write(cluster_place(cluster), cluster_blocks, source)) {
            chain_free(first);
            return TEXT("The device is full, or cannot be written.");
        }
    }
    if (!entry_add(folder, path, false, first, bytes.length)) {
        chain_free(first);
        return TEXT("The folder is full, or the device cannot be written.");
    }
    return (struct text){};
}

// WRITE: writes each record sent as a file, in place of one of that name. A record of
// OUTSIDE becomes a text file, a line for each field; one of OUTSIDE.RAW a file of
// the bytes after its identifier.
void do_write(const struct request *request, struct builder *reply) {
    struct text records = request->records;
    struct text record = {};
    struct text why =
        driver.length == 0 ? TEXT("There is no storage device from outside.") : (struct text){};
    bool as_text = !text_same(record_part(request->record, 1, 1, 0), TEXT("OUTSIDE.RAW"));
    changing();
    while (why.length == 0 && set_next(&records, &record)) {
        struct text bytes = record_raw(record);
        if (bytes.length >= most) {
            why = TEXT("A file of more than 4 megabytes cannot be written.");
        } else if (as_text && bytes.length > 0) {
            for (uint64_t at = 0; at < bytes.length; at++) {
                file[at] = bytes.bytes[at] == field_mark ? '\n' : bytes.bytes[at];
            }
            file[bytes.length] = '\n';
            bytes = (struct text){file, bytes.length + 1};
        }
        why = why.length > 0 ? why : file_write(path_of(record_part(record, 0, 0, 0)), bytes);
    }
    if (why.length > 0) {
        reply_error(reply, why);
    }
}

// DELETE: removes the files whose identifiers field 2 holds, as values. A folder
// stays, though the last file in it goes.
void do_delete(const struct request *request, struct builder *reply) {
    struct text wanted = record_part(request->record, 2, 0, 0);
    (void)reply;
    changing();
    for (uint64_t index = 1; record_part(wanted, 0, index, 0).length > 0; index++) {
        struct entry entry;
        if (find(path_of(record_part(wanted, 0, index, 0)), &entry) && !entry.folder) {
            file_remove(&entry);
        }
    }
}

// LOST: the device has gone. There is nothing in the two files until another comes.
void do_lost(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    driver.length = 0;
    kept_after = 0;
}

// DRIVE: takes a storage device to read and write. The record sent along is the device's; its
// field 5 names the module that drives it, which reads its blocks (READ, as the disk
// driver's: the first block, then how many).
void do_drive(const struct request *request, struct builder *reply) {
    struct text records = request->records;
    struct text device = {};
    set_next(&records, &device);
    struct text name = record_part(device, 5, 1, 0);
    driver = (struct text){driver_bytes, name.length <= sizeof driver_bytes ? name.length : 0};
    memcpy(driver_bytes, name.bytes, driver.length);
    if (!volume_find()) {
        driver.length = 0;
        reply_error(reply, TEXT("The device holds nothing this system can read: it reads FAT."));
    }
}
