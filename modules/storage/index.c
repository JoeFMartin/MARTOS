#include "index.h"
#include "blocks.h"

// Where an index's record is read, and where it is written anew.
constexpr uint64_t entry_room = 1 << 20;
static uint8_t entry_bytes[2][entry_room];

// Writes the listing of the index of one field of a listed file.
static struct text index_listing(struct text listing, uint64_t field) {
    static uint8_t bytes[2200];
    struct builder builder = {.bytes = bytes, .capacity = sizeof bytes};
    uint64_t space = 0;
    while (space < listing.length && listing.bytes[space] != ' ') {
        space++;
    }
    build_record(&builder, (struct text){listing.bytes, space});
    build_text(&builder, TEXT(" INDEX."));
    build_text(&builder, (struct text){listing.bytes + space + 1, listing.length - space - 1});
    build_number(&builder, '.', field);
    return (struct text){bytes + 4, builder.length - 4};
}

struct indexes index_of(struct text listing, struct text listed) {
    struct indexes indexes = {};
    struct text fields = record_part(listed, 4, 0, 0);
    // The fields first: finding the indexes' files reads other listings over this one.
    while (indexes.count < most_indexes) {
        indexes.field[indexes.count] = text_number(record_part(fields, 0, indexes.count + 1, 0));
        if (indexes.field[indexes.count] == 0) {
            break;
        }
        indexes.count++;
    }
    for (uint64_t index = 0; index < indexes.count; index++) {
        indexes.file[index] = storage_file(index_listing(listing, indexes.field[index]));
    }
    return indexes;
}

// Takes the next value off the front of a field's text.
static bool value_next(struct text *rest, struct text *value) {
    uint64_t at = 0;
    if (rest->bytes == nullptr) {
        return false;
    }
    while (at < rest->length && rest->bytes[at] != value_mark) {
        at++;
    }
    *value = (struct text){rest->bytes, at};
    *rest = at < rest->length ? (struct text){rest->bytes + at + 1, rest->length - at - 1}
                              : (struct text){};
    return true;
}

static bool has_value(struct text values, struct text wanted) {
    struct text value = {};
    while (value_next(&values, &value)) {
        if (text_same(value, wanted)) {
            return true;
        }
    }
    return false;
}

// Adds one more value to a field being written.
static void value_add(struct builder *builder, uint64_t *count, struct text value) {
    if ((*count)++ > 0) {
        build_part(builder, value_mark, value);
    } else {
        build_text(builder, value);
    }
}

// Adds a record's identifier to those an index holds for one value, or takes it
// away. A value that is empty, or too long to be an identifier, is not indexed.
static enum outcome entry_change(uint64_t index, struct text value, struct text identifier,
                                 bool adding) {
    struct builder read = {.bytes = entry_bytes[0], .capacity = entry_room};
    struct builder written = {.bytes = entry_bytes[1], .capacity = entry_room};
    struct text set = {};
    struct text entry = {};
    struct text held = {};
    struct text one = {};
    uint64_t version = 0;
    uint64_t kept = 0;
    if (value.length == 0 || value.length > longest_identifier) {
        return fine;
    }
    enum outcome outcome = file_get(index, value, &read, &version);
    if (outcome == failed || read.full) {
        return failed;
    }
    set = built(&read);
    set_next(&set, &entry);
    held = record_part(entry, 1, 0, 0);
    held.bytes = held.length == 0 ? nullptr : held.bytes;
    build_record(&written, value);
    build_field(&written, (struct text){});
    while (value_next(&held, &one)) {
        if (!text_same(one, identifier)) {
            value_add(&written, &kept, one);
        }
    }
    if (adding) {
        value_add(&written, &kept, identifier);
    }
    if (written.full) {
        return failed;
    }
    return kept > 0      ? file_put(index, (struct text){written.bytes + 4, written.length - 4}, 0)
           : version > 0 ? file_remove(index, value, 0)
                         : fine;
}

// Brings a file's indexes in step with a record about to be written, or with none
// given, removed: each index loses the record under the values its field no longer
// has, and gains it under those that are new.
static enum outcome entries(const struct indexes *indexes, uint64_t file, struct text identifier,
                            struct text record) {
    struct builder found = {.bytes = storage_scratch, .capacity = scratch_bytes};
    struct text set = {};
    struct text old = {};
    uint64_t version = 0;
    enum outcome outcome =
        indexes->count == 0 ? fine : file_get(file, identifier, &found, &version);
    if (outcome == failed || found.full) {
        return failed;
    }
    set = built(&found);
    set_next(&set, &old);
    outcome = fine;
    for (uint64_t index = 0; index < indexes->count; index++) {
        struct text sides[2] = {record_part(old, indexes->field[index], 0, 0),
                                record_part(record, indexes->field[index], 0, 0)};
        for (int adding = 0; adding < 2; adding++) {
            struct text rest = sides[adding];
            struct text value = {};
            while (outcome == fine && rest.length > 0 && value_next(&rest, &value)) {
                if (!has_value(sides[1 - adding], value)) {
                    outcome = entry_change(indexes->file[index], value, identifier, adding == 1);
                }
            }
        }
    }
    return outcome;
}

enum outcome index_put(const struct indexes *indexes, uint64_t file, struct text record,
                       uint64_t based_on) {
    enum outcome outcome = entries(indexes, file, record_part(record, 0, 0, 0), record);
    return outcome == fine ? file_put(file, record, based_on) : outcome;
}

enum outcome index_remove(const struct indexes *indexes, uint64_t file, struct text identifier,
                          uint64_t based_on) {
    enum outcome outcome = entries(indexes, file, identifier, (struct text){});
    return outcome == fine ? file_remove(file, identifier, based_on) : outcome;
}

// Makes the index of one field of a file and fills it from the file's records.
static enum outcome build(struct text listing, struct text shared, uint64_t file, uint64_t field) {
    constexpr uint64_t part = 32; // records between one keeping and the next
    uint8_t bytes[2300];
    struct builder listed = {.bytes = bytes, .capacity = sizeof bytes};
    struct text name = index_listing(listing, field);
    uint64_t stale = storage_file(name); // an index half built when the system last stopped
    uint64_t index = file_create();
    uint64_t slot = 0;
    uint64_t done = 0;
    build_record(&listed, name);
    build_number(&listed, field_mark, index);
    build_field(&listed, TEXT("STRUCTURED"));
    build_field(&listed, shared);
    if (index == 0 || listed.full || (stale != 0 && file_destroy(stale) != fine) ||
        file_put(area.files_at, (struct text){bytes + 4, listed.length - 4}, 0) != fine) {
        return failed;
    }
    do {
        struct builder records = {.bytes = storage_scratch, .capacity = sizeof storage_scratch};
        struct builder versions = {.bytes = entry_bytes[1], .capacity = entry_room};
        struct text record = {};
        build_record(&versions, (struct text){});
        if (file_scan(file, &slot, &records, &versions) != fine) {
            return failed;
        }
        for (struct text rest = built(&records); set_next(&rest, &record);) {
            struct text values = record_part(record, field, 0, 0);
            struct text value = {};
            while (values.length > 0 && value_next(&values, &value)) {
                if (entry_change(index, value, record_part(record, 0, 0, 0), true) != fine) {
                    return failed;
                }
            }
            if (++done % part == 0 && !blocks_keep()) {
                return failed;
            }
        }
    } while (slot != 0);
    return fine;
}

enum outcome index_settle(struct text account, struct text name, bool keep) {
    static uint8_t listing_bytes[2][1100];
    static uint8_t listed_bytes[2300];
    struct builder listing = {.bytes = listing_bytes[0], .capacity = sizeof listing_bytes[0]};
    struct builder dictionary = {.bytes = listing_bytes[1], .capacity = sizeof listing_bytes[1]};
    struct builder changed = {.bytes = listed_bytes, .capacity = sizeof listed_bytes};
    uint8_t fields_bytes[200];
    struct builder fields = {.bytes = fields_bytes, .capacity = sizeof fields_bytes};
    uint64_t wanted[most_indexes];
    uint64_t wanted_count = 0;
    uint64_t slot = 0;
    enum outcome outcome = fine;
    build_record(&listing, account);
    build_text(&listing, TEXT(" "));
    build_text(&listing, name);
    build_record(&dictionary, account);
    build_text(&dictionary, TEXT(" DICT."));
    build_text(&dictionary, name);
    struct text file_listing = {listing.bytes + 4, listing.length - 4};
    struct text listed = storage_listed(file_listing);
    if (listed.length == 0 || listing.full || dictionary.full) {
        return fine; // no such file, so no indexes
    }
    // The record that lists the file is read over by what follows: keep what is needed.
    uint64_t file = text_number(record_part(listed, 1, 0, 0));
    bool shared = text_same(record_part(listed, 3, 0, 0), TEXT("ALL"));
    struct indexes current = index_of(file_listing, listed);
    uint64_t names =
        keep ? storage_file((struct text){dictionary.bytes + 4, dictionary.length - 4}) : 0;
    while (names != 0) {
        struct builder records = {.bytes = storage_scratch, .capacity = sizeof storage_scratch};
        struct builder versions = {.bytes = entry_bytes[1], .capacity = entry_room};
        struct text record = {};
        build_record(&versions, (struct text){});
        if (file_scan(names, &slot, &records, &versions) != fine) {
            return failed;
        }
        for (struct text rest = built(&records); set_next(&rest, &record);) {
            uint64_t field = text_number(record_part(record, 1, 0, 0));
            bool known = field == 0 || !text_same(record_part(record, 8, 0, 0), TEXT("YES"));
            for (uint64_t index = 0; index < wanted_count; index++) {
                known = known || wanted[index] == field;
            }
            if (!known && wanted_count < most_indexes) {
                wanted[wanted_count++] = field;
            }
        }
        names = slot == 0 ? 0 : names;
    }
    build_record(&fields, (struct text){});
    for (uint64_t index = 0; index < wanted_count; index++) {
        build_number(&fields, index > 0 ? value_mark : 0, wanted[index]);
    }
    bool same = wanted_count == current.count;
    for (uint64_t index = 0; index < current.count; index++) {
        bool still = false;
        for (uint64_t other = 0; other < wanted_count; other++) {
            still = still || wanted[other] == current.field[index];
        }
        same = same && still;
        if (!still && outcome == fine) {
            outcome = current.file[index] == 0 ? fine : file_destroy(current.file[index]);
            file_remove(area.files_at, index_listing(file_listing, current.field[index]), 0);
        }
    }
    if (same || outcome != fine) {
        return outcome;
    }
    for (uint64_t index = 0; index < wanted_count && outcome == fine; index++) {
        bool had = false;
        for (uint64_t other = 0; other < current.count; other++) {
            had = had || wanted[index] == current.field[other];
        }
        if (!had) {
            outcome =
                build(file_listing, shared ? TEXT("ALL") : (struct text){}, file, wanted[index]);
        }
    }
    // Last, the file's own listing says which fields are indexed: from here on every
    // write keeps the indexes in step.
    listed = storage_listed(file_listing);
    build_record(&changed, (struct text){});
    build_changed(&changed, listed, 4, 0, 0, (struct text){fields_bytes + 4, fields.length - 4});
    if (outcome != fine || listed.length == 0 || changed.full) {
        return failed;
    }
    return file_put(area.files_at, (struct text){listed_bytes + 4, changed.length - 4}, 0);
}
