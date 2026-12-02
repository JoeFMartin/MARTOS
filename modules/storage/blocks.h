// The disk as the storage engine sees it (spec section 5, "Space on disk" and
// "Surviving a crash"): equal blocks, each with a check value, changed only through
// a journal, with a map of which are free.
#ifndef STORAGE_BLOCKS_H
#define STORAGE_BLOCKS_H

#include "module.h"

constexpr uint64_t block_bytes = 4096;
constexpr uint64_t payload = block_bytes - 4; // the last four bytes are the check value

// What block 0 of the storage area records.
struct area {
    uint8_t mark[8]; // "MARTINOS"
    uint64_t blocks; // in the whole area
    uint64_t journal_at;
    uint64_t journal_blocks;
    uint64_t map_at;
    uint64_t map_blocks;
    uint64_t files_at; // the heading of the file that lists every file
    // An area that has been made bigger since it was laid out has a second run of map
    // blocks, for the blocks the first does not reach.
    uint64_t more_map_at;
    uint64_t more_map_blocks;
    // How the area is laid out: storage_format, for an area this engine made. One laid
    // out before layouts were numbered says 0.
    uint64_t format;
};
// The layout this engine makes and keeps. An area of an older layout is turned into
// this one when it is opened; one of a newer layout is refused, and left as it is. A
// change to how anything is kept on the disk takes the next number, and with it the
// step in blocks_open that turns the layout before into it.
constexpr uint64_t storage_format = 1;
extern struct area area;

// Finds the storage area on the disk and finishes any change a crash interrupted.
// Returns why it could not, or nothing.
struct text blocks_open(void);

// Lays out an empty storage area with a journal of this many blocks. Not yet kept.
struct text blocks_prepare(uint64_t journal_blocks);

// Makes a change to area part of the changes to keep.
void area_changed(void);

// Returns a block's contents, or null if the disk failed or the block is damaged.
// What block_read returns stays put only until the next call here; what the other two
// return stays until the changes are kept or dropped.
const uint8_t *block_read(uint64_t block);
uint8_t *block_change(uint64_t block); // to be written when the changes are kept
uint8_t *block_fresh(uint64_t block);  // as above, starting from zeroes, not from the disk

// Keeps every change since the last keep or drop, all or none (the journal), or drops
// them. With the parameter WRITEWAIT above 0, what is kept may wait in memory that
// many seconds before it is written (spec section 5, "Surviving a crash"); what
// waits is then written together, all or none. blocks_flush writes it at once.
bool blocks_keep(void);
void blocks_drop(void);
bool blocks_flush(void);

// Takes a run of free blocks, or returns 0. Gives a run back once the changes are kept.
uint64_t blocks_take(uint64_t count);
void blocks_give(uint64_t first, uint64_t count);

// A long run of bytes kept in a run of blocks of its own. Writing is immediate: the
// run means nothing until a kept change points at it.
uint64_t run_blocks(uint64_t bytes);
bool run_write(uint64_t first, struct text bytes);
bool run_read(uint64_t first, uint64_t bytes, struct builder *to);

#endif
