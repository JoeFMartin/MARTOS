// Changes and undo (spec section 5, "Undo"). Before a request changes or removes a
// record, the record's old value is saved. The values saved for one change are listed
// by a record of the system account's CHANGES file:
//     the change's number, then: 1 the time, 2 the account, 3 the file, 4 how many
//     records, 5 YES once the change has been undone, 6 the bytes its old values take.
// The old values themselves are records of the raw file OLDVALUES. The record NEXT of
// CHANGES, never shown, holds the number the next change will get. The identifier LAST
// stands, in reading and in undoing, for the account's latest change not yet undone.
#ifndef STORAGE_CHANGES_H
#define STORAGE_CHANGES_H

#include "file.h"

// Implemented by storage.c: returns the heading's block of the file listed under an
// account, a space and a name; or 0.
uint64_t storage_file(struct text listing);
extern const struct text system_account; // which may reach every file and change
// Memory that is free while a request changes records: two stretches of this size.
constexpr uint64_t scratch_bytes = 4 << 20;
extern uint8_t storage_scratch[2 * scratch_bytes];

// Begins saving old values: for a new change, or adding to the one named. Returns
// false if this disk keeps no changes.
bool change_begin(uint64_t named);

// Saves the present value of a record that is about to be written or removed.
enum outcome change_note(struct text listing, struct text identifier, uint64_t file, bool removing);

// Writes the change's record and reports its number. The oldest changes are
// forgotten once they are older than the parameter UNDOSECONDS allows, or all the old
// values together take more kilobytes than the parameter UNDOSPACE.
enum outcome change_end(const struct request *request, uint64_t *number);

// Undoes a change, by its number or LAST, if it is the account's to undo and nothing
// has since changed the same records. Returns false with the reply written if not.
bool change_undo(const struct request *request, struct text number, struct builder *reply);

// Adds to a reply the account's latest change that has not been undone, under the
// identifier LAST, and reports its version. Uses only the start of scratch memory.
enum outcome change_latest(const struct request *request, struct builder *to, uint64_t *version);

// Forgets a change of the request's account, and the old values kept for it.
enum outcome change_purge(const struct request *request, uint64_t number);

#endif
