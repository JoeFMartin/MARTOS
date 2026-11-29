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

// A stretch of memory nothing else is using, in whole pages.
struct memory_region {
    uint64_t base; // physical address
    uint64_t length;
};

struct handover {
    struct display display;
    const struct memory_region *free_memory;
    uint64_t free_memory_count;
    uint64_t direct_map; // the loader mapped all memory here: physical address 0 is at this address
    const uint8_t *bundle; // the start-up modules, as a set of records: name, then built code
    uint64_t bundle_bytes;
};

// The core's first loader-independent code. The loader's entry code calls it once.
[[noreturn]] void core_start(const struct handover *handover);

#endif
