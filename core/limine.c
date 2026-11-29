// Entry from the Limine boot loader. This is the only file that knows which loader
// started the core: it turns Limine's boot protocol into the handover.
// Protocol: https://github.com/Limine-Bootloader/limine-protocol/blob/trunk/PROTOCOL.md
#include "arch.h"
#include "handover.h"

// How the core asks Limine for one thing. Limine finds each request by the magic
// numbers in its id and points response at the answer before entry. Every request is
// volatile so the compiler reads what the loader wrote.
struct request {
    uint64_t id[4];
    uint64_t revision;
    void *response;
};
#define REQUEST(first, second)                                                                     \
    {                                                                                              \
        .id = {0xc7b1dd30df4c8b88, 0x0a82e883a194f07b, first, second}                              \
    }

static volatile uint64_t base_revision[3] = {0xf9562b2d5c95a6c8, 0x6a7b384944536bdc, 6};
static volatile struct request framebuffers = REQUEST(0x9d5827dcd881dd75, 0xa3148604f6fab11b);
static volatile struct request memory_map = REQUEST(0x67cf3d9d378a806f, 0xe304acdfc50c3c62);
static volatile struct request direct_map = REQUEST(0x48dcf1cb8ad2b852, 0x63984e959a98244b);
static volatile struct request files = REQUEST(0x3e7e279702be32af, 0xca1c4f3bd1280cee);

// Limine's answers. Only the leading fields the core reads are listed.
struct list {
    uint64_t revision;
    uint64_t count;
    void **items;
};

struct limine_framebuffer {
    uint8_t *address;
    uint64_t width;
    uint64_t height;
    uint64_t pitch;
    uint16_t bits_per_pixel;
    uint8_t colour_layout[14];
};

struct limine_memory {
    uint64_t base;
    uint64_t length;
    uint64_t type;
};
// The types that are memory: usable, firmware tables, the loader's own, the core and bundle.
static const uint64_t memory_types[] = {0, 2, 3, 5, 6};

struct limine_file {
    uint64_t revision;
    const uint8_t *address;
    uint64_t size;
};

struct limine_direct_map {
    uint64_t revision;
    uint64_t offset;
};

constexpr uint64_t most_regions = 64;
static struct memory_region regions[most_regions];

// Where Limine starts the core: 64-bit mode, interrupts off, on a stack Limine supplies.
[[noreturn]] void loader_entry(void);

[[noreturn]] void loader_entry(void) {
    const struct list *displays = framebuffers.response;
    const struct list *memory = memory_map.response;
    const struct limine_direct_map *map = direct_map.response;
    const struct list *loaded = files.response;
    // Limine zeroes the third value when it supports the base revision asked for.
    if (base_revision[2] != 0 || memory == nullptr || map == nullptr || loaded == nullptr ||
        loaded->count == 0) {
        arch_serial_write(TEXT("MartinOS: the boot loader did not give what the core needs\n"));
        arch_halt();
    }
    const struct limine_file *bundle = loaded->items[0];
    struct handover handover = {
        .memory = regions,
        .direct_map = map->offset,
        .bundle = bundle->address,
        .bundle_bytes = bundle->size,
    };
    if (displays != nullptr && displays->count > 0) {
        const struct limine_framebuffer *framebuffer = displays->items[0];
        handover.display = (struct display){
            .pixels = framebuffer->address,
            .width = framebuffer->width,
            .height = framebuffer->height,
            .row_bytes = framebuffer->pitch,
            .pixel_bytes = framebuffer->bits_per_pixel / 8,
        };
    }
    for (uint64_t item = 0; item < memory->count; item++) {
        const struct limine_memory *entry = memory->items[item];
        for (uint64_t type = 0; type < sizeof memory_types / sizeof *memory_types; type++) {
            if (entry->type == memory_types[type] && handover.memory_count < most_regions) {
                regions[handover.memory_count++] = (struct memory_region){
                    .base = entry->base, .length = entry->length, .free = entry->type == 0};
            }
        }
    }
    core_start(&handover);
}
