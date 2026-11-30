// The handover: what the boot loader gives the core at start-up (spec section 8).
// The core depends on this interface and not on any particular loader. It holds only
// what the core uses so far.
#ifndef CORE_HANDOVER_H
#define CORE_HANDOVER_H

#include <stdint.h>

// The firmware's display area: a region of memory where each value is one pixel.
struct display {
    uint8_t *pixels;      // the top-left pixel, or null when the machine has no display
    uint64_t width;       // pixels in a row
    uint64_t height;      // rows
    uint64_t row_bytes;   // bytes from the start of one row to the start of the next
    uint64_t pixel_bytes; // bytes in one pixel
};

// A stretch of the machine's memory, in whole pages. Addresses outside every region
// are not memory: they belong to devices or to nothing.
enum memory_kind {
    memory_none,     // not memory at all
    memory_free,     // nothing is using it, so the core may hand it out
    memory_used,     // the boot loader's, the core's or the bundle's
    memory_firmware, // the firmware's tables, which the device finder reads
};
struct memory_region {
    uint64_t base; // physical address
    uint64_t length;
    enum memory_kind kind;
};

struct handover {
    struct display display;
    const struct memory_region *memory;
    uint64_t memory_count;
    uint64_t direct_map; // the loader mapped all memory here: physical address 0 is at this address
    uint64_t firmware_tables; // physical address of the firmware's table of tables, or 0
    const uint8_t *bundle;    // the start-up bundle: a set of records (see bundle_choose)
    uint64_t bundle_bytes;
    bool recovery; // a recovery start was chosen: every module keeps its default settings
    // How many processors the machine has, and how to start another: it then runs the
    // function given, which gets its number (the starting one is 0) and never returns.
    uint64_t processors;
    void (*processor_start)(uint64_t which, void (*entry)(uint64_t which));
};

// The bundle is kept twice, so that it can be written anew while the system runs and
// a crash in the middle loses nothing. Each copy begins with a record BUNDLE: field
// 1 says how new the copy is, field 2 how many bytes follow the record and field 3
// their hash. Given what the loader read of one more copy, this makes it the
// handover's bundle if it is whole and newer than the one there.
void bundle_choose(struct handover *handover, const uint8_t *bytes, uint64_t length);

// The core's first loader-independent code. The loader's entry code calls it once.
[[noreturn]] void core_start(const struct handover *handover);

#endif
