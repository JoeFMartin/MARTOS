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
    const uint8_t *bundle;    // the start-up modules, as a set of records: name, then built code
    uint64_t bundle_bytes;
};

// The core's first loader-independent code. The loader's entry code calls it once.
[[noreturn]] void core_start(const struct handover *handover);

#endif
