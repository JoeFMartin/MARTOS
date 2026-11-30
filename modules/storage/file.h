// A file: records reached by identifier through growing hashing (spec section 5,
// "How a record is found"). A file is named here by the block that holds its heading.
#ifndef STORAGE_FILE_H
#define STORAGE_FILE_H

#include "module.h"

enum outcome {
    fine,
    absent,   // no record has that identifier
    conflict, // the record is not at the version the writer based its change on
    failed,   // the disk failed, a block is damaged, or there is no room
};

constexpr uint64_t longest_identifier = 1024;

// Makes an empty file and returns its heading's block, or 0.
uint64_t file_create(void);

// Gives back every block of a file.
enum outcome file_destroy(uint64_t file);

// Adds the record with this identifier to a set, and reports its version.
enum outcome file_get(uint64_t file, struct text identifier, struct builder *to, uint64_t *version);

// Writes a record, replacing any with the same identifier. Version 0 means the write
// is a single step; any other is the version the change was based on.
enum outcome file_put(uint64_t file, struct text record, uint64_t based_on);

enum outcome file_remove(uint64_t file, struct text identifier, uint64_t based_on);

// Adds the records of a file to a set, a slot at a time, starting at the slot given
// and stopping when the set is full, or holds at least as many records as most says,
// if that is not 0. Each record's version is added to versions as a value. On return
// slot is where to carry on, or 0 when the file has been read through.
enum outcome file_scan(uint64_t file, uint64_t *slot, struct builder *to, struct builder *versions,
                       uint64_t most);

// Adds a version to the list of versions a reply's first record ends with: the first
// straight after the field mark, the rest as further values.
void version_add(struct builder *versions, uint64_t version);

#endif
