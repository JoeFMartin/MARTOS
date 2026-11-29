// Indexes (spec section 5, "Finding records by field"). An index of one field of a
// file is itself a file, listed in the same account as INDEX., the file's name, a dot
// and the field's number. Each of its records is one value of the field, and holds
// in field 1, as values, the identifiers of the records that have that value. The
// record that lists the file names its indexed fields in field 4, as values.
#ifndef STORAGE_INDEX_H
#define STORAGE_INDEX_H

#include "storage.h"

// The indexes of one file: each one's field and the block of its heading.
constexpr uint64_t most_indexes = 8;
struct indexes {
    uint64_t field[most_indexes];
    uint64_t file[most_indexes];
    uint64_t count;
};

// Finds a file's indexes, given its listing and the record that lists it.
struct indexes index_of(struct text listing, struct text listed);

// As file_put and file_remove, but keeping the file's indexes in step, in the same
// change to the disk.
enum outcome index_put(const struct indexes *indexes, uint64_t file, struct text record,
                       uint64_t based_on);
enum outcome index_remove(const struct indexes *indexes, uint64_t file, struct text identifier,
                          uint64_t based_on);

// Makes a file's indexes those its dictionary asks for: the fields of the names whose
// dictionary records have YES in field 8. The dictionary is the file's own account's.
// Indexes no longer asked for go; new ones are built from the file's records, and
// kept a part at a time. With keep false, every index goes.
enum outcome index_settle(struct text account, struct text name, bool keep);

#endif
