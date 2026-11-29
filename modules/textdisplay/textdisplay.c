#include "abi.h"
#include "declared.h"

// The display area, which the core put at device_base.
static uint8_t *const pixels = (uint8_t *)device_base;
static uint64_t width, height, row_bytes, pixel_bytes;
static uint64_t line; // the text line the next SHOW writes

constexpr uint64_t scale = 2;  // display pixels per font pixel
constexpr uint64_t margin = 8; // display pixels left clear around the text

// The font record: glyph width and height, then each character's code point as four
// bytes and its rows, a byte per row.
constexpr uint64_t font_heading = 2;
constexpr uint64_t code_bytes = 4;
constexpr uint32_t missing = 0xfffd;

// Returns the rows of a character's picture, or of the font's mark for a missing one.
static const uint8_t *glyph(uint32_t character) {
    uint64_t glyph_bytes = code_bytes + fonts_plain8.bytes[1];
    const uint8_t *found = nullptr;
    for (uint64_t at = font_heading; at + glyph_bytes <= fonts_plain8.length; at += glyph_bytes) {
        uint32_t code = 0;
        memcpy(&code, fonts_plain8.bytes + at, code_bytes);
        if (code == character || (code == missing && found == nullptr)) {
            found = fonts_plain8.bytes + at + code_bytes;
        }
    }
    return found;
}

// Takes the next character off UTF-8 text.
static uint32_t next_character(struct text *text) {
    uint8_t first = *text->bytes;
    // Bytes from 0xf8 up begin no character; among them are the three record marks.
    uint64_t more = first >= 0xf8   ? 0
                    : first >= 0xf0 ? 3
                    : first >= 0xe0 ? 2
                    : first >= 0xc0 ? 1
                                    : 0;
    uint32_t character = more == 0 ? first : first & (0x3f >> more);
    text->bytes++;
    text->length--;
    for (; more > 0 && text->length > 0; more--, text->bytes++, text->length--) {
        character = character << 6 | (*text->bytes & 0x3f);
    }
    return character;
}

// DRIVE: takes charge of the display. The record sent with it is the device's, and
// its field 5 holds width, height, row bytes and pixel bytes. Clears the display.
// The display's memory is the first this module is granted, so it is at device_base.
void do_drive(const struct request *request, struct builder *reply) {
    struct text records = request->records;
    struct text device = {};
    set_next(&records, &device);
    width = text_number(record_part(device, 5, 1, 0));
    height = text_number(record_part(device, 5, 2, 0));
    row_bytes = text_number(record_part(device, 5, 3, 0));
    pixel_bytes = text_number(record_part(device, 5, 4, 0));
    if (width == 0 || height == 0) {
        reply_error(reply, TEXT("The device record describes no display."));
        return;
    }
    memset(pixels, 0, height * row_bytes);
    line = 0;
}

// SHOW: writes field 1 of the request as the next line of text.
void do_show(const struct request *request, struct builder *reply) {
    (void)reply;
    uint64_t glyph_width = fonts_plain8.bytes[0];
    uint64_t glyph_height = fonts_plain8.bytes[1];
    uint64_t top = margin + line * glyph_height * scale;
    if (top + glyph_height * scale > height) {
        return;
    }
    line++;
    struct text text = record_part(request->record, 1, 0, 0);
    for (uint64_t left = margin; text.length > 0 && left + glyph_width * scale <= width;
         left += glyph_width * scale) {
        const uint8_t *rows = glyph(next_character(&text));
        for (uint64_t y = 0; rows != nullptr && y < glyph_height * scale; y++) {
            for (uint64_t x = 0; x < glyph_width * scale; x++) {
                if ((rows[y / scale] & (0x80u >> (x / scale))) != 0) {
                    // Every byte of a pixel full is white, whatever the colour layout.
                    memset(pixels + (top + y) * row_bytes + (left + x) * pixel_bytes, 0xff,
                           pixel_bytes);
                }
            }
        }
    }
}
