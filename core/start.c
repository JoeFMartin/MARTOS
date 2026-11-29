// The core's start, in the order of spec section 8.
#include "arch.h"
#include "copy.h"
#include "handover.h"
#include "memory.h"

// The eight letters of "MartinOS" as 8x8 pictures: top row first, leftmost pixel in
// the highest bit. A stand-in until the text-only display module owns the screen.
constexpr uint64_t letters = 8;
constexpr uint64_t letter_size = 8;
static const uint8_t banner[letters][letter_size] = {
    {0b11000110, 0b11101110, 0b11111110, 0b11010110, 0b11000110, 0b11000110, 0b11000110, 0},
    {0b00000000, 0b00000000, 0b01111000, 0b00001100, 0b01111100, 0b11001100, 0b01110110, 0},
    {0b00000000, 0b00000000, 0b11011100, 0b01110110, 0b01100000, 0b01100000, 0b11110000, 0},
    {0b00010000, 0b00110000, 0b01111100, 0b00110000, 0b00110000, 0b00110100, 0b00011000, 0},
    {0b00110000, 0b00000000, 0b01110000, 0b00110000, 0b00110000, 0b00110000, 0b01111000, 0},
    {0b00000000, 0b00000000, 0b11111000, 0b11001100, 0b11001100, 0b11001100, 0b11001100, 0},
    {0b01111100, 0b11000110, 0b11000110, 0b11000110, 0b11000110, 0b11000110, 0b01111100, 0},
    {0b01111000, 0b11001100, 0b11100000, 0b01110000, 0b00011100, 0b11001100, 0b01111000, 0},
};
constexpr uint64_t scale = 4;   // display pixels per picture pixel
constexpr uint64_t margin = 32; // display pixels left clear above and to the left

// Draws the banner in white at the top left of the display.
static void show_banner(const struct display *display) {
    constexpr uint64_t size = letter_size * scale;
    if (display->pixels == nullptr || display->width < margin + letters * size ||
        display->height < margin + size) {
        return;
    }
    for (uint64_t letter = 0; letter < letters; letter++) {
        for (uint64_t y = 0; y < size; y++) {
            for (uint64_t x = 0; x < size; x++) {
                if ((banner[letter][y / scale] & (0x80u >> (x / scale))) == 0) {
                    continue;
                }
                uint8_t *pixel = display->pixels + (margin + y) * display->row_bytes +
                                 (margin + letter * size + x) * display->pixel_bytes;
                for (uint64_t byte = 0; byte < display->pixel_bytes; byte++) {
                    pixel[byte] = 0xff; // every colour channel full is white
                }
            }
        }
    }
}

[[noreturn]] void core_start(const struct handover *handover) {
    arch_start();
    memory_start(handover);
    show_banner(&handover->display);
    copies_start(handover);
}
