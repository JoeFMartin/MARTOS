// The machine's memory: handed out one page at a time, and moved into, out of and
// between confined spaces.
#ifndef CORE_MEMORY_H
#define CORE_MEMORY_H

#include "handover.h"

// Takes charge of the free memory the boot loader reported.
void memory_start(const struct handover *handover);

// Where the core can read and write the memory at a physical address.
void *memory_at(uint64_t physical);

// Takes one page, filled with zeroes. Returns its physical address, or 0 when none is left.
uint64_t page_take(void);

// Gives back a page that page_take returned.
void page_give(uint64_t physical);

// Says how many pages are free.
uint64_t pages_free(void);

// Says what a stretch of physical addresses is. A stretch that is partly memory is
// reported as memory, and memory_used wins over the firmware's.
enum memory_kind memory_kind(uint64_t physical, uint64_t length);

// The physical address behind a pointer memory_at returned.
uint64_t memory_where(const void *pointer);

// Bytes in a space. Space 0 is the core's own memory, where the address is a pointer.
struct span {
    uint64_t space;
    uint64_t address;
    uint64_t length;
};

// Puts fresh zeroed pages over a stretch of a space. Fails if memory runs out or
// something is there already; the pages it did place stay for the caller to clear.
bool space_fill(uint64_t space, uint64_t address, uint64_t length, unsigned access);

// Gives back whatever pages a stretch of a space holds.
void space_empty(uint64_t space, uint64_t address, uint64_t length);

// Copies bytes into a space. Fails if either end is not memory its space's module can reach.
bool space_copy(uint64_t to_space, uint64_t to, struct span from);

#endif
