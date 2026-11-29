// Entry from the Limine boot loader. This is the only file that knows which loader
// started the core: it turns Limine's boot protocol into the handover.
// Protocol: https://github.com/Limine-Bootloader/limine-protocol/blob/trunk/PROTOCOL.md
#include "arch.h"
#include "handover.h"
#include <stdint.h>

// Only the leading fields the core reads; the protocol defines more after them.
struct limine_framebuffer {
    uint8_t *address;
    uint64_t width;
    uint64_t height;
    uint64_t pitch;
    uint16_t bits_per_pixel;
    uint8_t colour_layout[14];
};

struct limine_framebuffer_response {
    uint64_t revision;
    uint64_t framebuffer_count;
    struct limine_framebuffer **framebuffers;
};

struct limine_framebuffer_request {
    uint64_t id[4];
    uint64_t revision;
    struct limine_framebuffer_response *response;
};

// Limine finds these two by their magic numbers in the loaded core and fills them in
// before entry. They are volatile so the compiler reads what the loader wrote.
static volatile uint64_t base_revision[3] = {0xf9562b2d5c95a6c8, 0x6a7b384944536bdc, 6};
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = {0xc7b1dd30df4c8b88, 0x0a82e883a194f07b, 0x9d5827dcd881dd75, 0xa3148604f6fab11b},
};

// Where Limine starts the core: 64-bit mode, interrupts off, on a stack Limine supplies.
[[noreturn]] void loader_entry(void);

[[noreturn]] void loader_entry(void) {
    // Limine zeroes the third value when it supports the base revision asked for.
    if (base_revision[2] != 0) {
        arch_serial_write("MartinOS: the boot loader is too old for the core\n");
        arch_halt();
    }
    struct handover handover = {};
    const struct limine_framebuffer_response *response = framebuffer_request.response;
    if (response != nullptr && response->framebuffer_count > 0) {
        const struct limine_framebuffer *framebuffer = response->framebuffers[0];
        handover.display = (struct display){
            .pixels = framebuffer->address,
            .width = framebuffer->width,
            .height = framebuffer->height,
            .row_bytes = framebuffer->pitch,
            .pixel_bytes = framebuffer->bits_per_pixel / 8,
        };
    }
    core_start(&handover);
}
