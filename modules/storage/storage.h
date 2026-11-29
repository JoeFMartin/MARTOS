// What storage.c holds that the other parts of the storage engine use.
#ifndef STORAGE_STORAGE_H
#define STORAGE_STORAGE_H

#include "file.h"

extern const struct text system_account; // which may reach every file and change

// Returns the record that lists a file, given the account that owns it, a space and
// the file's name; or nothing. Field 1 is the block of the file's heading. The record
// stays readable only until the next call.
struct text storage_listed(struct text listing);

static inline uint64_t storage_file(struct text listing) {
    return text_number(record_part(storage_listed(listing), 1, 0, 0));
}

// Memory that is free while a request changes records: two stretches of this size.
constexpr uint64_t scratch_bytes = 4 << 20;
extern uint8_t storage_scratch[2 * scratch_bytes];

#endif
