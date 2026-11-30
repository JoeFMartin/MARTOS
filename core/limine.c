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
static volatile struct request tables = REQUEST(0xc5e77b6b397e7b43, 0x27637845accdcf3c);
static volatile struct request files = REQUEST(0x3e7e279702be32af, 0xca1c4f3bd1280cee);
static volatile struct request others = REQUEST(0x95a67b819a1b857e, 0xa0b61b723b6a73e0);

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
// What each of Limine's types of region is to the core.
static const enum memory_kind kinds[] = {
    [0] = memory_free,     // usable
    [2] = memory_firmware, // firmware tables that could be reclaimed
    [3] = memory_firmware, // firmware tables that must stay
    [5] = memory_used,     // the boot loader's own
    [6] = memory_used,     // the core and the bundle
    [8] = memory_firmware, // reserved, but mapped because firmware tables are in it
};

struct limine_file {
    uint64_t revision;
    const uint8_t *address;
    uint64_t size;
    const char *path;
    const char *string; // what the loader's configuration says of the file
};

struct limine_tables {
    uint64_t revision;
    uint64_t address; // in the direct map
};

struct limine_direct_map {
    uint64_t revision;
    uint64_t offset;
};

// A processor, as Limine lists it. Writing where to go starts it there, with this
// very structure as its argument.
struct limine_processor {
    uint32_t number;
    uint32_t controller;
    uint64_t reserved;
    void (*volatile go)(struct limine_processor *); // the loader watches for this to be written
    uint64_t extra;
};
struct limine_processors {
    uint64_t revision;
    uint32_t flags;
    uint32_t first_controller; // the controller of the processor that is running now
    uint64_t count;
    struct limine_processor **items;
};
static void (*processor_entries[most_processors])(uint64_t);

// Where another processor begins: it finds its number and goes to the core's entry.
static void processor_begin(struct limine_processor *processor) {
    void (*entry)(uint64_t) = processor_entries[processor->extra];
    entry(processor->extra);
}

// Starts the processor the core numbers so: the which-th other than this one.
static void processor_start(uint64_t which, void (*entry)(uint64_t)) {
    const struct limine_processors *listed = others.response;
    uint64_t found = 0;
    for (uint64_t item = 0; listed != nullptr && item < listed->count; item++) {
        struct limine_processor *processor = listed->items[item];
        if (processor->controller != listed->first_controller && ++found == which &&
            which < most_processors) {
            processor_entries[which] = entry;
            processor->extra = which;
            processor->go = processor_begin;
        }
    }
}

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
    const struct limine_tables *firmware = tables.response;
    const struct limine_processors *listed = others.response;
    struct handover handover = {
        .memory = regions,
        .direct_map = map->offset,
        .firmware_tables = firmware == nullptr ? 0 : firmware->address - map->offset,
        .processors = listed == nullptr ? 1 : listed->count,
        .processor_start = processor_start,
    };
    for (uint64_t item = 0; item < loaded->count; item++) {
        const struct limine_file *file = loaded->items[item];
        bundle_choose(&handover, file->address, file->size);
        // The menu's recovery entry marks a file with the word "recovery".
        handover.recovery =
            handover.recovery || (file->string != nullptr && file->string[0] == 'r');
    }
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
        enum memory_kind kind =
            entry->type < sizeof kinds / sizeof *kinds ? kinds[entry->type] : memory_none;
        if (kind != memory_none && handover.memory_count < most_regions) {
            regions[handover.memory_count++] =
                (struct memory_region){.base = entry->base, .length = entry->length, .kind = kind};
        }
    }
    core_start(&handover);
}
