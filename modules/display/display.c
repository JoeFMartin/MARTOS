// The display module (spec sections 7 and 12). It alone touches the screen. A program
// opens a window and sends, in one message, everything the window shows, as drawing
// instructions. The module draws them once, into a picture it keeps for that window,
// and puts the screen together from the windows' pictures: only the part of it that
// a change touches. The terminal's window is the whole screen, and the strip at its
// bottom that holds the input line is never covered.
#include "abi.h"
#include "declared.h"

// The screen, which the core put at device_base, and the picture put together for it.
// A pixel is 32 bits: red, green and blue in its low three bytes. Where a colour is
// drawn with, its top byte says how far what is under it shows through: 0, not at all.
static uint32_t *const screen = (uint32_t *)device_base;
static uint32_t *picture;
static uint32_t *fresh; // where a window's frame is drawn, before its picture is brought up to date
static int64_t width, height, row_pixels;

// How things look (spec section 7, "Appearance"). The colours are parameters, each
// six hexadecimal digits: red, green, blue. They are read into these when they change,
// and so are the screen pixels to one pixel of the font, and the height of a window's
// strip, which is 0 for windows without one.
static uint32_t background, text_colour, highlight, alert, dimmed, quiet, good, note;
static int64_t scale = 2;
// What windows look like and how they are taken hold of: each is a parameter (the
// declaration says its least, its most and what it starts as), taken here when the
// settings are read.
static int64_t strip;       // the height of a window's strip (STRIP)
static int64_t close_mark;  // how wide each of the three marks at a strip's end is (MARKS)
static int64_t strip_round; // how round the top corners of a strip are (ROUNDING)
static int64_t shadow;      // how far a window's shadow reaches (SHADOW)
static int64_t edge;        // how near a window's edge the pointer takes hold of it (EDGE)
static int64_t mark_size;   // how big the pointer's mark is (POINTER)

static uint32_t shade(struct text digits) {
    uint32_t colour = 0;
    for (uint64_t at = 0; at < digits.length; at++) {
        uint8_t digit = digits.bytes[at];
        colour = colour << 4 | (digit <= '9' ? digit - '0' : (digit | 0x20) - 'a' + 10) % 16;
    }
    return colour;
}

static void take_colours(void) {
    scale = (int64_t)parameter_scale;
    strip = (int64_t)parameter_strip;
    close_mark = (int64_t)parameter_marks;
    strip_round = (int64_t)parameter_rounding;
    shadow = (int64_t)parameter_shadow;
    edge = (int64_t)parameter_edge;
    mark_size = (int64_t)parameter_pointer;
    background = shade(parameter_background);
    text_colour = shade(parameter_text);
    highlight = shade(parameter_highlight);
    alert = shade(parameter_alert);
    dimmed = shade(parameter_dim);
    quiet = shade(parameter_quiet);
    good = shade(parameter_good);
    note = shade(parameter_note);
}

// The font (spec section 7, "Appearance", and section 12, "Scalable fonts"): the
// record of FONTS that the parameter FONT names. If that is an outline font, the font
// engine draws its characters at the size the parameter SIZE gives, in pixels, and the
// pictures it makes of them are kept here. Else, or if the engine cannot be reached,
// the font is one of small ready-made pictures: glyph width and height, then for each
// character its code point as four bytes and its rows, a byte each (see
// system/SYSTEM/FONTS), each pixel of which is SCALE screen pixels wide and high.
static uint8_t font_bytes[1 << 16];
static struct text font;             // the font of ready-made pictures, if one is in use
static bool font_sought;             // the font has been looked for
static bool outlined;                // an outline font is in use
static bool fixed_width;             // and each of its characters moves the pen as far
static int64_t cell_wide, cell_high; // the room a character is given: 0 while there is no font

// A face is an outline font at a size. The first is the one the parameters FONT and
// SIZE give, which text is in unless an instruction says otherwise; the others are
// those instructions have asked for, each measured once.
constexpr uint64_t most_faces = 8;
static struct face {
    uint8_t name[16];
    uint64_t name_length;
    int64_t size;
    int64_t above; // from a line's top to where its letters stand
} faces[most_faces];
static uint64_t face_count;

// The pictures the font engine has made of characters: for each pixel, how much of it
// the character covers. Each is asked for once, and kept until the font changes.
constexpr uint64_t most_glyphs = 1024;
static struct glyph {
    bool kept;
    uint64_t face;
    uint32_t character;
    int64_t advance, left, top, wide, high;
    uint64_t at; // where in covers its picture is
} glyphs[most_glyphs];
static uint8_t covers[1 << 20];
static uint64_t glyph_used;

constexpr uint64_t most_windows = 16;
constexpr uint64_t frame_room = 1 << 18;
// Where a window is and how big.
struct place {
    int64_t x, y, wide, high;
};

struct window {
    uint64_t number; // 0 when this place is free
    uint8_t owner[32];
    uint64_t owner_length;
    uint8_t account[32]; // the account its owner opened it for
    uint64_t account_length;
    uint8_t title[64];
    uint64_t title_length;
    int64_t x, y, wide, high; // where its contents are on the screen
    uint64_t raised;          // the window raised last is in front
    uint32_t *pixels;         // its picture: what its last frame draws, a row after a row
    uint64_t room;            // how many pixels the memory at pixels can hold
    bool redo;      // the picture is of another size, or other colours: all of it is to be drawn
    bool small;     // made smallest: out of sight until it is asked for again
    unsigned large; // how it fills the work area, if it does (see fills_all),
    struct place before; // and this is where it was, and how big, before that
    uint64_t frame_length;
    uint8_t frame[frame_room]; // its last frame: a set of drawing instructions
};
static struct window windows[most_windows];
// How a window may fill the work area: all of it, or its left or its right half.
constexpr unsigned fills_all = 1;
constexpr unsigned fills_left = 2;
constexpr unsigned fills_right = 3;
static struct window *terminal; // the window that is the whole screen
static struct window *focus;    // the window that has the keyboard
// The window that is the whole screen is the ground's: the module the parameter GROUND
// names, the terminal or the desktop. It may keep some of the screen's edges for what
// it always shows there; the rest is the work area, which windows stay within.
static int64_t kept_top;    // the height at the top that windows never cover,
static int64_t kept_left;   // and the width at the left;
static int64_t kept_clear;  // the height at the bottom that windows never cover:
static int64_t kept_rows;   // so many lines of text, as the terminal asked,
static int64_t kept_margin; // and the margin under them
static uint64_t numbers;
static uint64_t raises;
// The overview (spec section 14): while it is shown, the work area holds every window
// at once, each made small enough for all to be in sight, for one to be picked.
static bool overview;

// Critical alerts not yet acknowledged, oldest first (spec section 7, "Critical
// alerts"). The same alert arriving again is counted, not added.
constexpr uint64_t most_alerts = 16;
static struct {
    uint64_t event;
    uint64_t times;
    uint8_t text[150];
    uint64_t length;
    uint8_t account[32]; // whose event it is
    uint64_t account_length;
} alerts[most_alerts];
static uint64_t alert_count;
// The account the user is working in: the one the terminal last drew for.
static uint8_t working[32];
static uint64_t working_length;

// The pointer (spec section 7, "Keyboard and mouse input"): where it is, whether its
// button is held, and the window it has taken hold of, by the strip to move it or by
// the edges named to resize it.
static int64_t pointer_x, pointer_y;
static bool pointer_seen; // there is a pointer to show
static bool pointer_held;
static struct window *taken;
static bool taken_moved;         // the window taken hold of has been moved since
static bool spent;               // the press held now has been acted on: its end is nobody's
static unsigned taken_edges;     // 1 left, 2 right, 4 top, 8 bottom; none to move
static int64_t taken_x, taken_y; // from the window's corner to where it was taken hold of

// Pictures (spec section 7, "How programs draw"). A program sends a picture once, by
// the operation IMAGE, and gives it a name; after that its frames draw it by name.
// A picture belongs to one window and goes when the window does.
constexpr uint64_t most_pictures = 32;
static struct {
    uint64_t window; // 0 when this place is free
    uint8_t name[16];
    uint64_t name_length;
    int64_t wide, high;
    const uint32_t *pixels;
    uint64_t room; // how many pixels the memory at pixels can hold
} pictures[most_pictures];

// What is being drawn on just now: a picture, whose rows are so many pixels wide, and
// the part of it that may be drawn on.
static struct {
    uint32_t *pixels;
    int64_t wide;
    int64_t left, top, right, bottom;
} clip;

static void draw_on(uint32_t *pixels, int64_t wide, int64_t left, int64_t top, int64_t right,
                    int64_t bottom) {
    clip.pixels = pixels;
    clip.wide = wide;
    clip.left = left;
    clip.top = top;
    clip.right = right;
    clip.bottom = bottom;
}

// Mixes a colour into what is under it (spec section 12, "Window pictures"): the one
// routine by which anything is seen through anything.
static uint32_t blend(uint32_t under, uint32_t colour) {
    uint32_t through = colour >> 24;
    uint32_t mixed = 0;
    for (uint32_t shift = 0; shift < 24; shift += 8) {
        mixed |= (((colour >> shift & 0xff) * (255 - through) + (under >> shift & 0xff) * through +
                   127) /
                  255)
                 << shift;
    }
    return mixed;
}

static void fill(int64_t x, int64_t y, int64_t wide, int64_t high, uint32_t colour) {
    int64_t left = x < clip.left ? clip.left : x;
    int64_t top = y < clip.top ? clip.top : y;
    int64_t right = x + wide > clip.right ? clip.right : x + wide;
    int64_t bottom = y + high > clip.bottom ? clip.bottom : y + high;
    for (int64_t row = top; row < bottom; row++) {
        uint32_t *pixels = clip.pixels + row * clip.wide;
        if (colour >> 24 == 0) {
            // Wholly solid: the pixels are simply the colour.
            for (int64_t column = left; column < right; column++) {
                pixels[column] = colour;
            }
            continue;
        }
        for (int64_t column = left; column < right; column++) {
            pixels[column] = blend(pixels[column], colour);
        }
    }
}

static int64_t magnitude(int64_t value) { return value < 0 ? -value : value; }

static void line(int64_t x, int64_t y, int64_t to_x, int64_t to_y, uint32_t colour) {
    int64_t across = magnitude(to_x - x);
    int64_t down = magnitude(to_y - y);
    int64_t steps = across > down ? across : down;
    for (int64_t step = 0; step <= steps; step++) {
        fill(x + (steps == 0 ? 0 : (to_x - x) * step / steps),
             y + (steps == 0 ? 0 : (to_y - y) * step / steps), 1, 1, colour);
    }
}

// Returns the rows of a character's picture, or of the font's mark for a missing one.
static const uint8_t *glyph(uint32_t character) {
    constexpr uint64_t code_bytes = 4;
    uint64_t glyph_bytes = code_bytes + font.bytes[1];
    const uint8_t *found = nullptr;
    for (uint64_t at = 2; at + glyph_bytes <= font.length; at += glyph_bytes) {
        uint32_t code = 0;
        memcpy(&code, font.bytes + at, code_bytes);
        if (code == character || (code == 0xfffd && found == nullptr)) {
            found = font.bytes + at + code_bytes;
        }
    }
    return found;
}

static int64_t number(struct text record, uint64_t field);

// Returns the picture of a character of the outline font, from the font engine if it
// has not been asked for before; null if the engine has none to give.
// Returns the face of a font at a size: the first, if no font is named, the font
// engine has no such font, or no more faces can be kept.
static uint64_t face_of(struct text name, int64_t size) {
    uint8_t bytes[96];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    struct text record = {};
    // INTERFACE is the font the parameter of that name names, the one strips, bars and
    // programs' parts are written in, at the parameter INTERFACESIZE if no size is given.
    if (text_same(name, TEXT("INTERFACE"))) {
        name = parameter_interface;
        size = size > 0 ? size : (int64_t)parameter_interfacesize;
    }
    size = size > 0 ? size : (int64_t)parameter_size;
    if (name.length == 0 || name.length > sizeof faces[0].name || !outlined) {
        return 0;
    }
    for (uint64_t index = 0; index < face_count; index++) {
        if (faces[index].size == size &&
            text_same(name, (struct text){faces[index].name, faces[index].name_length})) {
            return index;
        }
    }
    build_record(&ask, TEXT("METRICS"));
    build_field(&ask, name);
    build_number(&ask, field_mark, (uint64_t)size);
    struct text answer = module_call(TEXT("FONT"), built(&ask));
    if (face_count == most_faces || reply_failed(&answer, &why) || !set_next(&answer, &record)) {
        return 0;
    }
    memcpy(faces[face_count].name, name.bytes, name.length);
    faces[face_count].name_length = name.length;
    faces[face_count].size = size;
    faces[face_count].above = number(record, 1);
    return face_count++;
}

static const struct glyph *glyph_of(uint64_t face, uint32_t character) {
    uint8_t bytes[96];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    struct text measures = {};
    struct text pixels = {};
    uint64_t place = (character + 257 * face) % most_glyphs;
    uint64_t tried = 0;
    for (; tried < most_glyphs && glyphs[place].kept; tried++, place = (place + 1) % most_glyphs) {
        if (glyphs[place].character == character && glyphs[place].face == face) {
            return &glyphs[place];
        }
    }
    build_record(&ask, TEXT("GLYPH"));
    build_field(&ask, (struct text){faces[face].name, faces[face].name_length});
    build_number(&ask, field_mark, (uint64_t)faces[face].size);
    build_number(&ask, field_mark, character);
    struct text answer = module_call(TEXT("FONT"), built(&ask));
    if (reply_failed(&answer, &why) || !set_next(&answer, &measures) ||
        !set_next(&answer, &pixels)) {
        return nullptr;
    }
    pixels = record_raw(pixels);
    if (tried == most_glyphs || glyph_used + pixels.length > sizeof covers) {
        memset(glyphs, 0, sizeof glyphs); // no more room: all are forgotten, to be asked for again
        glyph_used = 0;
        place = (character + 257 * face) % most_glyphs;
    }
    struct glyph *glyph = &glyphs[place];
    glyph->kept = true;
    glyph->face = face;
    glyph->character = character;
    glyph->advance = number(measures, 1);
    glyph->left = number(measures, 2);
    glyph->top = number(measures, 3);
    glyph->wide = number(measures, 4);
    glyph->high = number(measures, 5);
    glyph->at = glyph_used;
    if (pixels.length != (uint64_t)(glyph->wide * glyph->high) || pixels.length > sizeof covers) {
        glyph->wide = glyph->high = 0;
        return glyph;
    }
    memcpy(covers + glyph_used, pixels.bytes, pixels.length);
    glyph_used += pixels.length;
    return glyph;
}

// How wide text is in a face, in pixels.
static int64_t measure(uint64_t face, struct text text) {
    int64_t wide = 0;
    while (text.length > 0) {
        const struct glyph *glyph = outlined ? glyph_of(face, text_character(&text)) : nullptr;
        if (!outlined) {
            text_character(&text);
        }
        wide += !outlined || glyph == nullptr || (face == 0 && fixed_width) ? cell_wide
                                                                            : glyph->advance;
    }
    return wide;
}

// Writes text in a face, its first character's room beginning at a place. A character
// of an outline font is mixed in by how much of each pixel it covers.
static void write_in(uint64_t face, int64_t x, int64_t y, uint32_t colour, struct text text) {
    while (outlined && text.length > 0) {
        const struct glyph *glyph = glyph_of(face, text_character(&text));
        int64_t left = x + (glyph == nullptr ? 0 : glyph->left);
        int64_t top = y + faces[face].above - (glyph == nullptr ? 0 : glyph->top);
        for (int64_t row = 0; glyph != nullptr && row < glyph->high; row++) {
            if (top + row < clip.top || top + row >= clip.bottom) {
                continue;
            }
            const uint8_t *covered = covers + glyph->at + row * glyph->wide;
            uint32_t *pixels = clip.pixels + (top + row) * clip.wide;
            for (int64_t column = 0; column < glyph->wide; column++) {
                uint32_t solid = covered[column] * (255 - (colour >> 24)) / 255;
                if (solid != 0 && left + column >= clip.left && left + column < clip.right) {
                    pixels[left + column] = solid == 255
                                                ? colour
                                                : blend(pixels[left + column],
                                                        (colour & 0xffffff) | (255 - solid) << 24);
                }
            }
        }
        x += (face == 0 && fixed_width) || glyph == nullptr ? cell_wide : glyph->advance;
    }
    if (outlined || font.length < 2) {
        return;
    }
    int64_t glyph_wide = font.bytes[0];
    int64_t glyph_high = font.bytes[1];
    for (; text.length > 0; x += glyph_wide * scale) {
        const uint8_t *rows = glyph(text_character(&text));
        for (int64_t row = 0; rows != nullptr && row < glyph_high; row++) {
            for (int64_t column = 0; column < glyph_wide; column++) {
                if ((rows[row] & (0x80 >> column)) != 0) {
                    fill(x + column * scale, y + row * scale, scale, scale, colour);
                }
            }
        }
    }
}

static void write(int64_t x, int64_t y, uint32_t colour, struct text text) {
    write_in(0, x, y, colour, text);
}

// A colour in an instruction is one of the appearance's names, or six hexadecimal
// digits: red, green, blue. Two more digits say how solid it is: FF wholly, 00 not at
// all, so that what is under it shows through.
static uint32_t colour_of(struct text text) {
    if (text_same(text, TEXT("BACKGROUND"))) {
        return background;
    }
    if (text_same(text, TEXT("HIGHLIGHT"))) {
        return highlight;
    }
    if (text_same(text, TEXT("ALERT"))) {
        return alert;
    }
    if (text_same(text, TEXT("DIM"))) {
        return dimmed;
    }
    if (text_same(text, TEXT("QUIET"))) {
        return quiet;
    }
    if (text_same(text, TEXT("GOOD"))) {
        return good;
    }
    if (text_same(text, TEXT("NOTE"))) {
        return note;
    }
    if (text.length == 8) {
        return shade((struct text){text.bytes, 6}) | (255 - shade((struct text){text.bytes + 6, 2}))
                                                         << 24;
    }
    return text.length == 6 ? shade(text) : text_colour;
}

static int64_t number(struct text record, uint64_t field) {
    struct text text = record_part(record, field, 0, 0);
    bool negative = text.length > 0 && text.bytes[0] == '-';
    int64_t value =
        (int64_t)text_number(negative ? (struct text){text.bytes + 1, text.length - 1} : text);
    return negative ? -value : value;
}

// Draws a window's frame on what is being drawn on. The instructions, each a record
// (spec section 7, "How programs draw"), with positions measured from the window's top
// left corner:
//     RECT   x, y, width, height, colour
//     LINE   x, y, to x, to y, colour
//     TEXT   x, y, colour, the text; then, if wanted, a font's name and a size, and
//            CENTRE or RIGHT if x is the text's middle or its end
//     ROUND  x, y, width, height, the radius of its rounded corners, colour
//     CLIP   x, y, width, height: what follows is drawn only within that box; with
//            no box, anywhere in the window again
//     IMAGE  x, y, the name of a picture sent before
static void round(int64_t x, int64_t y, int64_t wide, int64_t high, int64_t radius, uint32_t colour,
                  uint32_t corners);

static void draw(const struct window *window) {
    struct text frame = {window->frame, window->frame_length};
    struct text record = {};
    while (set_next(&frame, &record)) {
        struct text kind = record_part(record, 0, 0, 0);
        int64_t x = number(record, 1);
        int64_t y = number(record, 2);
        if (text_same(kind, TEXT("RECT"))) {
            fill(x, y, number(record, 3), number(record, 4),
                 colour_of(record_part(record, 5, 0, 0)));
        } else if (text_same(kind, TEXT("LINE"))) {
            line(x, y, number(record, 3), number(record, 4),
                 colour_of(record_part(record, 5, 0, 0)));
        } else if (text_same(kind, TEXT("TEXT"))) {
            // Fields 5 and 6 may name a font and a size, and field 7 say that the place
            // given is the text's middle (CENTRE) or its end (RIGHT).
            uint64_t face = face_of(record_part(record, 5, 0, 0), number(record, 6));
            struct text words = record_part(record, 4, 0, 0);
            struct text where = record_part(record, 7, 0, 0);
            int64_t back = text_same(where, TEXT("CENTRE"))  ? measure(face, words) / 2
                           : text_same(where, TEXT("RIGHT")) ? measure(face, words)
                                                             : 0;
            write_in(face, x - back, y, colour_of(record_part(record, 3, 0, 0)), words);
        } else if (text_same(kind, TEXT("CLIP"))) {
            bool all = record_part(record, 3, 0, 0).length == 0;
            int64_t right = x + number(record, 3);
            int64_t bottom = y + number(record, 4);
            clip.left = all || x < 0 ? 0 : x;
            clip.top = all || y < 0 ? 0 : y;
            clip.right = all || right > window->wide ? window->wide : right;
            clip.bottom = all || bottom > window->high ? window->high : bottom;
        } else if (text_same(kind, TEXT("ROUND"))) {
            round(x, y, number(record, 3), number(record, 4), number(record, 5),
                  colour_of(record_part(record, 6, 0, 0)), 15);
        } else if (text_same(kind, TEXT("IMAGE"))) {
            for (uint64_t index = 0; index < most_pictures; index++) {
                if (pictures[index].window != window->number ||
                    !text_same(record_part(record, 3, 0, 0),
                               (struct text){pictures[index].name, pictures[index].name_length})) {
                    continue;
                }
                for (int64_t row = 0; row < pictures[index].high; row++) {
                    for (int64_t column = 0; column < pictures[index].wide; column++) {
                        fill(x + column, y + row, 1, 1,
                             pictures[index].pixels[row * pictures[index].wide + column]);
                    }
                }
            }
        }
    }
}

// Draws the pointer's mark straight onto the screen, over the picture; or puts back
// the picture where the mark is.

static void pointer_show(bool gone) {
    for (int64_t row = 0; pointer_seen && row < mark_size; row++) {
        for (int64_t column = 0; column <= row; column++) {
            int64_t x = pointer_x + column;
            int64_t y = pointer_y + row;
            bool rim = column == 0 || column == row || row == mark_size - 1;
            if (x < width && y < height) {
                screen[y * row_pixels + x] = gone  ? picture[y * width + x]
                                             : rim ? background
                                                   : text_colour;
            }
        }
    }
}

// The part of the screen that must be put together again, gathered as things change
// (spec section 12, "Window pictures"). It is empty while its right is not past its left.
static struct {
    int64_t left, top, right, bottom;
} spoiled;

static void spoil(int64_t left, int64_t top, int64_t right, int64_t bottom) {
    bool none = spoiled.right <= spoiled.left;
    spoiled.left = none || left < spoiled.left ? left : spoiled.left;
    spoiled.top = none || top < spoiled.top ? top : spoiled.top;
    spoiled.right = none || right > spoiled.right ? right : spoiled.right;
    spoiled.bottom = none || bottom > spoiled.bottom ? bottom : spoiled.bottom;
}

static void spoil_all(void) { spoil(0, 0, width, height); }

// Where a window is, its strip and its rim with it, has changed. For the terminal,
// whose window is the whole screen, nothing has: it has neither.
static void spoil_window(const struct window *window) {
    if (window != nullptr && window != terminal) {
        spoil(window->x - 1 - shadow, window->y - strip - 1 - shadow,
              window->x + window->wide + 1 + shadow, window->y + window->high + 3 + shadow);
    }
}

// Draws a window's frame afresh, brings the window's picture up to date with it, and
// counts the rows of the picture that are different now as changed on the screen.
static void redraw(struct window *window) {
    if (fresh == nullptr || window->pixels == nullptr) {
        return;
    }
    draw_on(fresh, window->wide, 0, 0, window->wide, window->high);
    fill(0, 0, window->wide, window->high, background);
    draw(window);
    for (int64_t row = 0; row < window->high; row++) {
        const uint32_t *now = fresh + row * window->wide;
        uint32_t *was = window->pixels + row * window->wide;
        bool same = !window->redo;
        for (int64_t column = 0; same && column < window->wide; column++) {
            same = now[column] == was[column];
        }
        if (!same) {
            memcpy(was, now, (uint64_t)window->wide * sizeof *was);
            spoil(window->x, window->y + row, window->x + window->wide, window->y + row + 1);
        }
    }
    window->redo = false;
}

// Copies onto what is being drawn on the part of a window's picture that belongs there.
// Fills a rectangle whose corners are rounded, each a quarter of a circle of the
// radius given; corners says which: 1 the top left, 2 the top right, 4 the bottom
// left, 8 the bottom right. How much of a pixel at a corner's edge is inside is found
// at sixteen places in the pixel, and the colour mixed in by that much.
static void round(int64_t x, int64_t y, int64_t wide, int64_t high, int64_t radius, uint32_t colour,
                  uint32_t corners) {
    radius = radius > wide / 2 ? wide / 2 : radius;
    radius = radius > high / 2 ? high / 2 : radius;
    fill(x + radius, y, wide - 2 * radius, high, colour);
    fill(x, y + radius, radius, high - 2 * radius, colour);
    fill(x + wide - radius, y + radius, radius, high - 2 * radius, colour);
    for (uint32_t corner = 0; corner < 4; corner++) {
        bool right = (corner & 1) != 0;
        bool low = (corner & 2) != 0;
        int64_t from_x = right ? x + wide - radius : x;
        int64_t from_y = low ? y + high - radius : y;
        if ((corners >> corner & 1) == 0) {
            fill(from_x, from_y, radius, radius, colour);
            continue;
        }
        for (int64_t row = 0; row < radius; row++) {
            for (int64_t column = 0; column < radius; column++) {
                // How far the pixel's sixteen places are from the circle's middle,
                // in quarters of a pixel, measured from the corner's inner point.
                int64_t across = right ? column : radius - 1 - column;
                int64_t down = low ? row : radius - 1 - row;
                uint32_t inside = 0;
                for (int64_t part = 0; part < 16; part++) {
                    int64_t far_x = 4 * across + part % 4;
                    int64_t far_y = 4 * down + part / 4;
                    inside +=
                        2 * (far_x * far_x + far_y * far_y) < 2 * 16 * radius * radius ? 1 : 0;
                }
                uint32_t through = 255 - (255 - (colour >> 24)) * inside / 16;
                if (inside > 0) {
                    fill(from_x + column, from_y + row, 1, 1, (colour & 0xffffff) | through << 24);
                }
            }
        }
    }
}

static void place(const struct window *window) {
    int64_t left = clip.left > window->x ? clip.left : window->x;
    int64_t right = clip.right < window->x + window->wide ? clip.right : window->x + window->wide;
    int64_t top = clip.top > window->y ? clip.top : window->y;
    int64_t bottom =
        clip.bottom < window->y + window->high ? clip.bottom : window->y + window->high;
    for (int64_t row = top; window->pixels != nullptr && left < right && row < bottom; row++) {
        memcpy(clip.pixels + row * clip.wide + left,
               window->pixels + (row - window->y) * window->wide + left - window->x,
               (uint64_t)(right - left) * sizeof *clip.pixels);
    }
}

// Where a window's small picture is in the overview: the windows share the work area
// as a grid, in the order of their places here, and each is as big as fits its share,
// in its own shape, and no bigger than it is. False for the ground's window and for none.
static bool glance(const struct window *window, struct place *at) {
    // The room round each, its title's under it included: two lines of the interface's words.
    int64_t around = 2 * (int64_t)parameter_interfacesize;
    int64_t count = 0;
    int64_t order = 0;
    int64_t across = 1;
    for (const struct window *other = windows; other < windows + most_windows; other++) {
        if (other->number != 0 && other != terminal) {
            order = other == window ? count : order;
            count++;
        }
    }
    if (window->number == 0 || window == terminal) {
        return false;
    }
    while (across * across < count) {
        across++;
    }
    int64_t each_wide = (width - kept_left) / across;
    int64_t each_high = (height - kept_clear - kept_top) / ((count + across - 1) / across);
    int64_t room_wide = each_wide - 2 * around;
    int64_t room_high = each_high - 2 * around;
    if (room_wide < 16 || room_high < 16) {
        return false;
    }
    at->wide = window->wide;
    at->high = window->high;
    if (at->wide > room_wide) {
        at->high = at->high * room_wide / at->wide;
        at->wide = room_wide;
    }
    if (at->high > room_high) {
        at->wide = at->wide * room_high / at->high;
        at->high = room_high;
    }
    at->wide = at->wide < 1 ? 1 : at->wide;
    at->high = at->high < 1 ? 1 : at->high;
    at->x = kept_left + each_wide * (order % across) + (each_wide - at->wide) / 2;
    at->y = kept_top + each_high * (order / across) + (each_high - at->high) / 2;
    return true;
}

// Draws a window's picture made smaller, at the place given: each pixel is the mean of
// those of the picture that it stands for.
static void shrunk(const struct window *window, const struct place *at) {
    for (int64_t row = 0; row < at->high; row++) {
        int64_t top = row * window->high / at->high;
        int64_t bottom = (row + 1) * window->high / at->high;
        if (at->y + row < clip.top || at->y + row >= clip.bottom) {
            continue;
        }
        for (int64_t column = 0; column < at->wide; column++) {
            int64_t left = column * window->wide / at->wide;
            int64_t right = (column + 1) * window->wide / at->wide;
            uint32_t sums[3] = {};
            uint32_t count = 0;
            for (int64_t y = top; y < bottom; y++) {
                const uint32_t *pixels = window->pixels + y * window->wide;
                for (int64_t x = left; x < right; x++, count++) {
                    sums[0] += pixels[x] & 0xff;
                    sums[1] += pixels[x] >> 8 & 0xff;
                    sums[2] += pixels[x] >> 16 & 0xff;
                }
            }
            if (count > 0) {
                fill(at->x + column, at->y + row, 1, 1,
                     sums[0] / count | sums[1] / count << 8 | sums[2] / count << 16);
            }
        }
    }
}

// Shows the overview: the work area dimmed, and on it each window's small picture, the
// one with the keyboard marked, with its title under it.
static void look(void) {
    // The work area is covered with the background's colour, as far as the parameter
    // OVERVIEWDARK says, so that the titles, in the text's colour, read on it.
    uint64_t face = face_of(TEXT("INTERFACE"), 0);
    fill(kept_left, kept_top, width - kept_left, height - kept_clear - kept_top,
         (background & 0xffffff) | (uint32_t)(255 - parameter_overviewdark) << 24);
    for (const struct window *window = windows; window < windows + most_windows; window++) {
        struct place at = {};
        struct text title = {window->title, window->title_length};
        if (!glance(window, &at)) {
            continue;
        }
        round(at.x - 4, at.y - 4, at.wide + 8, at.high + 8, 8, window == focus ? highlight : dimmed,
              15);
        if (window->pixels != nullptr) {
            shrunk(window, &at);
        }
        if (face != 0) {
            write_in(face, at.x + (at.wide - measure(face, title)) / 2, at.y + at.high + 8,
                     text_colour, title);
        } else {
            write(at.x, at.y + at.high + 6, text_colour, title);
        }
    }
}

// Puts together again the part of the screen that has changed, and shows it: the
// terminal's picture, then the other windows' from the back to the front, each with its
// strip, none reaching into the part kept clear; then the newest alert; then the pointer.
static bool mend_due; // the screen is to be mended when the core's timer says (see POINTER)

static void mend(void) {
    if (overview && spoiled.right > spoiled.left) {
        spoil_all(); // where the small pictures are depends on every window
    }
    int64_t left = spoiled.left < 0 ? 0 : spoiled.left;
    int64_t top = spoiled.top < 0 ? 0 : spoiled.top;
    int64_t right = spoiled.right > width ? width : spoiled.right;
    int64_t bottom = spoiled.bottom > height ? height : spoiled.bottom;
    int64_t above = bottom < height - kept_clear ? bottom : height - kept_clear;
    int64_t within_left = left > kept_left ? left : kept_left;
    int64_t within_top = top > kept_top ? top : kept_top;
    spoiled.right = spoiled.left = 0;
    if (picture == nullptr || left >= right || top >= bottom) {
        pointer_show(false);
        return;
    }
    draw_on(picture, width, left, top, right, bottom);
    if (terminal != nullptr && terminal->pixels != nullptr) {
        place(terminal);
    } else {
        fill(0, 0, width, height, background);
    }
    if (overview) {
        draw_on(picture, width, within_left, within_top, right, above);
        look();
    }
    for (uint64_t drawn = 0, after = 0; !overview && drawn < most_windows; drawn++) {
        const struct window *next = nullptr;
        for (const struct window *window = windows; window < windows + most_windows; window++) {
            if (window->number != 0 && window != terminal && !window->small &&
                window->raised > after && (next == nullptr || window->raised < next->raised)) {
                next = window;
            }
        }
        if (next == nullptr) {
            break;
        }
        after = next->raised;
        draw_on(picture, width, within_left, within_top, right, above);
        // A soft shadow lies round a window that does not fill the work area: darker
        // the nearer the window, and a little further down than up.
        for (int64_t ring = shadow; ring > 0 && next->large == 0; ring--) {
            uint32_t through = (uint32_t)(255 - 36 / shadow * (shadow + 1 - ring));
            round(next->x - ring, next->y - strip - ring + 2, next->wide + 2 * ring,
                  next->high + strip + 2 * ring, ring + strip_round, through << 24, 15);
        }
        round(next->x - 1, next->y - strip - 1, next->wide + 2, strip + strip_round, strip_round,
              dimmed, 3);
        fill(next->x - 1, next->y, next->wide + 2, next->high + 1, dimmed);
        round(next->x, next->y - strip, next->wide, strip, strip_round,
              next == focus ? highlight : dimmed, 3);
        // The strip's marks, from its end: close, make largest, make smallest.
        int64_t marks = next->x + next->wide - 3 * close_mark;
        int64_t middle = next->y - strip / 2;
        // The title is in the interface's font, at its size or as big as the strip has
        // the height for.
        int64_t title_size = (int64_t)parameter_interfacesize < strip - 6
                                 ? (int64_t)parameter_interfacesize
                                 : strip - 6;
        uint64_t title_face = title_size >= 6 ? face_of(TEXT("INTERFACE"), title_size) : 0;
        struct text title = {next->title, next->title_length};
        clip.right = right < marks ? right : marks;
        if (title_face != 0) {
            // In the interface's font, in the strip's middle.
            write_in(title_face, next->x + (next->wide - measure(title_face, title)) / 2,
                     next->y - strip + (strip - faces[title_face].size) / 2 - 1, text_colour,
                     title);
        } else {
            write(next->x + 6, next->y - strip + 3, text_colour, title);
        }
        clip.right = right < next->x + next->wide ? right : next->x + next->wide;
        for (int64_t which = 0; which < 3; which++) {
            // Each is on a disc a little lighter than the strip, if the strip has the
            // height for one: a line low down, a square, a cross.
            int64_t centre = marks + which * close_mark + close_mark / 2;
            int64_t disc = (close_mark < strip ? close_mark : strip) / 2 - 2;
            if (disc >= 8) {
                round(centre - disc, middle - disc, 2 * disc, 2 * disc, disc,
                      (text_colour & 0xffffff) | 0xd8000000, 15);
            }
            if (which == 0) {
                fill(centre - 4, middle + 2, 8, 2, text_colour);
            } else if (which == 1) {
                fill(centre - 4, middle - 4, 8, 1, text_colour);
                fill(centre - 4, middle + 3, 8, 1, text_colour);
                fill(centre - 4, middle - 4, 1, 8, text_colour);
                fill(centre + 3, middle - 4, 1, 8, text_colour);
            } else {
                for (int64_t thick = 0; thick < 2; thick++) {
                    line(centre - 4 + thick, middle - 4, centre + 3 + thick, middle + 3,
                         text_colour);
                    line(centre - 4 + thick, middle + 3, centre + 3 + thick, middle - 4,
                         text_colour);
                }
            }
        }
        place(next);
    }
    // Whose alerts are shown: the system account's and those of the account the user
    // is working in; or, if the parameter ALERTS says ALL, everyone's.
    uint64_t shown = 0;
    uint64_t newest = 0;
    for (uint64_t index = 0; index < alert_count; index++) {
        struct text whose = {alerts[index].account, alerts[index].account_length};
        if (text_same(parameter_alerts, TEXT("ALL")) || text_same(whose, TEXT("SYSTEM")) ||
            text_same(whose, (struct text){working, working_length})) {
            shown++;
            newest = index;
        }
    }
    if (shown > 0 && cell_high > 0) {
        // The newest alert, on the line above the input line, in front of everything.
        uint8_t bytes[200];
        struct builder line = {.bytes = bytes, .capacity = sizeof bytes};
        int64_t at =
            terminal != nullptr && kept_clear > 0 ? height - kept_clear : height - cell_high;
        build_record(&line, (struct text){alerts[newest].text, alerts[newest].length});
        if (alerts[newest].times > 1) {
            build_text(&line, TEXT(" (x"));
            build_number(&line, 0, alerts[newest].times);
            build_text(&line, TEXT(")"));
        }
        if (shown > 1) {
            build_text(&line, TEXT(" (+"));
            build_number(&line, 0, shown - 1);
            build_text(&line, TEXT(" more)"));
        }
        draw_on(picture, width, left, top, right, bottom);
        fill(0, at, width, cell_high, background);
        write(8, at, alert, (struct text){line.bytes + 4, line.length - 4});
    }
    for (int64_t row = top; row < bottom; row++) {
        memcpy(screen + row * row_pixels + left, picture + row * width + left,
               (uint64_t)(right - left) * sizeof *picture);
    }
    pointer_show(false);
}

// Asks the core for memory for so many pixels. Returns null if there is none to be had.
static uint32_t *pixels_new(uint64_t count) {
    uint8_t bytes[96];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    build_record(&ask, TEXT("MEMORY"));
    build_number(&ask, field_mark, count * sizeof(uint32_t));
    struct text answer = module_call(TEXT("CORE"), built(&ask));
    if (reply_failed(&answer, &why)) {
        return nullptr;
    }
    uint64_t at = text_number(record_part(set_find(answer, TEXT("AT")), 1, 0, 0));
    return (uint32_t *)at;
}

// Memory for the windows' pictures (spec section 12, "Window pictures"). The core
// gives memory and does not take it back, so a picture's memory is kept when its
// window closes or changes its size, for the next picture it suits. A piece holds a
// number of pixels that is a power of two, so that there are few sizes of piece and a
// window being resized seldom needs another.
constexpr uint64_t most_pieces = 64;
static struct {
    uint32_t *pixels;
    uint64_t room;
    bool taken;
} pieces[most_pieces];

static uint64_t room_for(int64_t wide, int64_t high) {
    uint64_t room = 4096;
    while (room < (uint64_t)(wide * high)) {
        room *= 2;
    }
    return room;
}

static uint32_t *pixels_take(uint64_t room) {
    uint64_t place = most_pieces;
    for (uint64_t index = 0; index < most_pieces; index++) {
        if (pieces[index].pixels != nullptr && !pieces[index].taken && pieces[index].room == room) {
            pieces[index].taken = true;
            return pieces[index].pixels;
        }
        place = pieces[index].pixels == nullptr && place == most_pieces ? index : place;
    }
    if (place == most_pieces) {
        return nullptr;
    }
    pieces[place].pixels = pixels_new(room);
    pieces[place].room = room;
    pieces[place].taken = pieces[place].pixels != nullptr;
    return pieces[place].pixels;
}

static void pixels_give(const uint32_t *pixels) {
    for (uint64_t index = 0; pixels != nullptr && index < most_pieces; index++) {
        pieces[index].taken = pieces[index].taken && pieces[index].pixels != pixels;
    }
}

// Sees that a window has memory for a picture of the size the window is now. The
// pictures of one account's windows may take so much memory and no more (the parameter
// PICTURES, in megabytes); the terminal's window and the system account's are not
// counted. Returns why the window could not be given what it needs, or nothing.
static struct text suit(struct window *window) {
    uint64_t room = room_for(window->wide, window->high);
    uint64_t held = room;
    struct text whose = {window->account, window->account_length};
    if (window->pixels != nullptr && window->room == room) {
        return (struct text){};
    }
    for (const struct window *other = windows; other < windows + most_windows; other++) {
        if (other->number != 0 && other != window && other != terminal &&
            text_same(whose, (struct text){other->account, other->account_length})) {
            held += other->room;
        }
    }
    if (window != terminal && !text_same(whose, TEXT("SYSTEM")) &&
        held * sizeof(uint32_t) > parameter_pictures << 20) {
        return TEXT("That account's windows may not take more memory: close one first.");
    }
    uint32_t *pixels = pixels_take(room);
    if (pixels == nullptr) {
        return TEXT("There is no memory for the window's picture.");
    }
    pixels_give(window->pixels);
    window->pixels = pixels;
    window->room = room;
    window->redo = true;
    return (struct text){};
}

// Tells a window's owner what has happened to the window: the request named, with
// the window's number, its width and height, and the width and height of a character.
static void tell(const struct window *window, struct text what) {
    uint8_t bytes[128];
    struct builder told = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&told, what);
    build_number(&told, field_mark, window->number);
    build_number(&told, field_mark, (uint64_t)window->wide);
    build_number(&told, field_mark, (uint64_t)window->high);
    build_number(&told, field_mark, (uint64_t)cell_wide);
    build_number(&told, field_mark, (uint64_t)cell_high);
    build_number(&told, field_mark, parameter_interfacesize);
    module_post((struct text){window->owner, window->owner_length}, built(&told));
}

// Closes a window, and tells its owner: the request CLOSED.
static struct window *front(void);

static void shut(struct window *window) {
    tell(window, TEXT("CLOSED"));
    spoil_window(window);
    pixels_give(window->pixels);
    window->pixels = nullptr;
    window->room = 0;
    for (uint64_t index = 0; index < most_pictures; index++) {
        pictures[index].window =
            pictures[index].window == window->number ? 0 : pictures[index].window;
    }
    window->number = 0;
    bool desk =
        terminal != nullptr &&
        !text_same((struct text){terminal->owner, terminal->owner_length}, TEXT("TERMINAL"));
    focus = focus != window ? focus : desk ? front() : terminal;
    spoil_window(focus);
    taken = taken == window ? nullptr : taken;
}

static struct window *window_of(const struct request *request, bool owned) {
    uint64_t wanted = text_number(record_part(request->record, 1, 0, 0));
    for (struct window *window = windows; window < windows + most_windows; window++) {
        if (window->number == wanted && wanted != 0 &&
            (!owned ||
             text_same((struct text){window->owner, window->owner_length}, request->module))) {
            return window;
        }
    }
    return nullptr;
}

// DRIVE: takes charge of the display. The record sent along is the device's; its field
// 5 holds width, height, row bytes and pixel bytes.
void do_drive(const struct request *request, struct builder *reply) {
    struct text records = request->records;
    struct text device = {};
    set_next(&records, &device);
    width = (int64_t)text_number(record_part(device, 5, 1, 0));
    height = (int64_t)text_number(record_part(device, 5, 2, 0));
    row_pixels = (int64_t)text_number(record_part(device, 5, 3, 0)) / 4;
    if (width == 0 || height == 0 || text_number(record_part(device, 5, 4, 0)) != 4) {
        reply_error(reply, TEXT("The display must have pixels of four bytes."));
        return;
    }
    picture = pixels_new((uint64_t)(width * height));
    fresh = pixels_new((uint64_t)(width * height));
    if (picture == nullptr || fresh == nullptr) {
        picture = nullptr;
        reply_error(reply, TEXT("There is no memory for the screen's picture."));
        return;
    }
    take_colours();
    spoil_all();
    mend();
}

// The font is found when it is first needed, by when the storage engine is running:
// the font engine is asked what the font the parameter names measures; if it has no
// such outline font, the record of that name is read as a font of ready-made
// pictures, and failing that the one such font the system always has.
static void load_font(void) {
    uint8_t bytes[96];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct text why = {};
    struct text record = {};
    if (font_sought) {
        return;
    }
    font_sought = true;
    font.length = 0;
    memset(glyphs, 0, sizeof glyphs);
    glyph_used = 0;
    build_record(&ask, TEXT("METRICS"));
    build_field(&ask, parameter_font);
    build_number(&ask, field_mark, parameter_size);
    struct text answer = module_call(TEXT("FONT"), built(&ask));
    outlined = !reply_failed(&answer, &why) && set_next(&answer, &record);
    face_count = 1;
    faces[0].name_length = parameter_font.length < sizeof faces[0].name ? parameter_font.length : 0;
    memcpy(faces[0].name, parameter_font.bytes, faces[0].name_length);
    faces[0].size = (int64_t)parameter_size;
    faces[0].above = outlined ? number(record, 1) : 0;
    if (outlined) {
        cell_high = number(record, 3);
        cell_wide = number(record, 4);
        fixed_width = text_same(record_part(record, 5, 0, 0), TEXT("FIXED"));
        return;
    }
    for (int tries = 0; tries < 2 && font.length == 0; tries++) {
        ask.length = 0;
        build_record(&ask, TEXT("READ"));
        build_field(&ask, TEXT("FONTS"));
        build_part(&ask, value_mark, TEXT("SYSTEM"));
        build_field(&ask, tries == 0 ? parameter_font : TEXT("PLAIN8"));
        answer = module_call(TEXT("STORAGE"), built(&ask));
        if (!reply_failed(&answer, &why) && set_next(&answer, &record) &&
            record_raw(record).length >= 2 && record_raw(record).length <= sizeof font_bytes) {
            record = record_raw(record);
            memcpy(font_bytes, record.bytes, record.length);
            font = (struct text){font_bytes, record.length};
        }
    }
    cell_wide = font.length < 2 ? 0 : font.bytes[0] * scale;
    cell_high = font.length < 2 ? 0 : font.bytes[1] * scale;
}

static void confine(struct window *window);

// A window may be of another size than it was: then its picture is too, and its frame
// is drawn again. A window that cannot have the memory for that stays as it was.
// Returns whether the size changed.
static bool resized(struct window *window, const struct place *was) {
    if (window->wide == was->wide && window->high == was->high) {
        return false;
    }
    if (suit(window).length > 0) {
        window->x = was->x;
        window->y = was->y;
        window->wide = was->wide;
        window->high = was->high;
        return false;
    }
    window->redo = true;
    redraw(window);
    return true;
}

// The window in front of those in sight, to have the keyboard when another loses it;
// the ground's, if there is none.
static struct window *front(void) {
    struct window *found = terminal;
    for (struct window *window = windows; window < windows + most_windows; window++) {
        if (window->number != 0 && window != terminal && !window->small &&
            (found == terminal || window->raised > found->raised)) {
            found = window;
        }
    }
    return found;
}

// Shows the overview, or ends it.
static void look_over(bool on) {
    if (overview != on) {
        overview = on;
        spoil_all();
    }
}

// Puts a window out of sight, or brings it back, in front and with the keyboard: and
// then the overview, if it was shown, has done what it is for.
static void show(struct window *window, bool shown) {
    look_over(overview && !shown);
    spoil_window(window);
    spoil_window(focus);
    window->small = !shown;
    window->raised = shown ? ++raises : window->raised;
    focus = shown ? window : front();
    spoil_window(focus);
}

// Makes a window fill the work area, all of it or a half of it as how says, or, if how
// is 0, gives it back the place and size it had.
static void enlarge(struct window *window, unsigned how) {
    struct place was = {.x = window->x, .y = window->y, .wide = window->wide, .high = window->high};
    unsigned had = window->large;
    int64_t room = width - kept_left;
    if (had == how) {
        return;
    }
    spoil_window(window);
    if (had == 0) {
        window->before = was;
    }
    window->x = how == 0 ? window->before.x : kept_left + (how == fills_right ? room / 2 : 0);
    window->y = how == 0 ? window->before.y : kept_top + strip;
    window->wide = how == 0 ? window->before.wide : how == fills_all ? room : room / 2;
    window->high = how == 0 ? window->before.high : height - kept_clear - kept_top - strip;
    window->large = how;
    confine(window);
    struct place to = {.wide = window->wide, .high = window->high};
    if (resized(window, &was)) {
        tell(window, TEXT("RESIZED"));
    } else if (window->wide != to.wide || window->high != to.high) {
        window->large = had; // there was no memory for a picture of that size
    }
    spoil_window(window);
}

// OPEN: opens a window for the calling module. Field 1 is its title, fields 2 and 3
// the width and height it would like. The window of the module the parameter GROUND
// names is the whole screen, behind every other: its field 4 is how many lines of text
// at the bottom must always stay in view, with the margin under them that its field 5
// gives, in pixels, and its fields 6 and 7 how much of the top and of the left it
// keeps for itself. A module that would open the ground's window or none says GROUND
// in field 8, and is refused if the ground is another's. The reply's
// record WINDOW holds the window's number, its width and height, and the width and
// height of a character.
void do_open(const struct request *request, struct builder *reply) {
    struct window *window = windows;
    while (window < windows + most_windows && window->number != 0) {
        window++;
    }
    if (window == windows + most_windows) {
        reply_error(reply, TEXT("No more windows can be open."));
        return;
    }
    load_font();
    struct text title = record_part(request->record, 1, 0, 0);
    uint64_t open_already = 0;
    for (const struct window *other = windows; other < windows + most_windows; other++) {
        open_already += other->number != 0 && other != terminal ? 1 : 0;
    }
    bool terminals = text_same(request->module, parameter_ground) && terminal == nullptr;
    if (!terminals && text_same(record_part(request->record, 8, 0, 0), TEXT("GROUND"))) {
        reply_error(reply, TEXT("The whole screen is another module's: the display's parameter "
                                "GROUND says whose."));
        return;
    }
    window->number = ++numbers;
    window->owner_length =
        request->module.length < sizeof window->owner ? request->module.length : 0;
    memcpy(window->owner, request->module.bytes, window->owner_length);
    window->account_length =
        request->account.length < sizeof window->account ? request->account.length : 0;
    memcpy(window->account, request->account.bytes, window->account_length);
    window->title_length =
        title.length < sizeof window->title ? title.length : sizeof window->title;
    memcpy(window->title, title.bytes, window->title_length);
    window->frame_length = 0;
    window->raised = ++raises;
    window->x = window->y = 0;
    window->redo = true;
    window->small = false;
    window->large = 0;
    look_over(false);
    if (terminals) {
        terminal = window;
        window->wide = width;
        window->high = height;
        kept_rows = number(request->record, 4);
        kept_margin =
            record_part(request->record, 5, 0, 0).length > 0 ? number(request->record, 5) : 8;
        kept_clear = cell_high == 0 || kept_rows == 0 ? 0 : kept_rows * cell_high + kept_margin;
        kept_top = number(request->record, 6);
        kept_left = number(request->record, 7);
        // Windows open already come within the work area.
        for (struct window *other = windows; other < windows + most_windows; other++) {
            if (other->number != 0 && other != window) {
                confine(other);
            }
        }
        spoil_all();
    } else {
        // Where a window first appears is the parameter PLACEMENT: CENTRE, or else
        // each a little down and right of the one before.
        window->wide = number(request->record, 2) > 0 ? number(request->record, 2) : width / 2;
        window->high = number(request->record, 3) > 0 ? number(request->record, 3) : height / 2;
        window->x = kept_left + 48 + 32 * (int64_t)(open_already % 8);
        window->y = kept_top + 48 + strip + 32 * (int64_t)(open_already % 8);
        if (text_same(parameter_placement, TEXT("CENTRE"))) {
            window->x = kept_left + (width - kept_left - window->wide) / 2;
            window->y = kept_top + (height - kept_clear - kept_top - window->high + strip) / 2;
        }
    }
    confine(window);
    struct text why = suit(window);
    if (why.length > 0) {
        terminal = terminal == window ? nullptr : terminal;
        window->number = 0;
        reply_error(reply, why);
        return;
    }
    spoil_window(focus);
    focus = window; // a new program gets the keyboard at once
    redraw(window);
    spoil_window(window);
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("WINDOW"));
    build_number(reply, field_mark, window->number);
    build_number(reply, field_mark, (uint64_t)window->wide);
    build_number(reply, field_mark, (uint64_t)window->high);
    build_number(reply, field_mark, (uint64_t)cell_wide);
    build_number(reply, field_mark, (uint64_t)cell_high);
    build_number(reply, field_mark, parameter_interfacesize);
    mend();
}

// FRAME: everything a window shows, in one message. Field 1 is the window's number
// and the records sent along are drawing instructions.
void do_frame(const struct request *request, struct builder *reply) {
    struct window *window = window_of(request, true);
    if (window == nullptr || request->records.length > frame_room) {
        reply_error(reply, window == nullptr ? TEXT("That is not a window of yours.")
                                             : TEXT("That is more than a window can show."));
        return;
    }
    memcpy(window->frame, request->records.bytes, request->records.length);
    window->frame_length = request->records.length;
    if (window == terminal && request->account.length <= sizeof working &&
        !text_same(request->account, (struct text){working, working_length})) {
        memcpy(working, request->account.bytes, request->account.length);
        working_length = request->account.length;
        spoil_all(); // whose alerts are shown may be others now
    }
    redraw(window);
    mend();
}

// CLOSE: closes the window whose number is field 1. The keyboard goes back to the terminal.
void do_close(const struct request *request, struct builder *reply) {
    struct window *window = window_of(request, false);
    if (window == nullptr || window == terminal) {
        reply_error(reply, TEXT("There is no such window to close."));
        return;
    }
    shut(window);
    mend();
}

// KEY: what a keyboard driver posts for each key (field 1 DOWN or UP, field 2 the
// key's name, field 3 the character it makes). It goes on to the module whose window
// has the keyboard, with the window's number added as field 4 and the keys held with
// it (CONTROL, SHIFT, ALT) as field 5. The reserved key never
// goes on: it gives the keyboard back to the terminal.
void do_key(const struct request *request, struct builder *reply) {
    uint8_t bytes[128];
    struct builder key = {.bytes = bytes, .capacity = sizeof bytes};
    struct text name = record_part(request->record, 2, 0, 0);
    bool down = text_same(record_part(request->record, 1, 0, 0), TEXT("DOWN"));
    (void)reply;
    if (text_same(name, parameter_reservedkey) && terminal != nullptr &&
        text_same((struct text){terminal->owner, terminal->owner_length}, TEXT("TERMINAL"))) {
        // The reserved key gives the keyboard back to the terminal, where the terminal
        // is the ground; under a desktop the key is the program's, like any other.
        look_over(false);
        spoil_window(focus);
        focus = terminal;
        mend();
    } else if (text_same(name, TEXT("SUPER"))) {
        // The key between Control and Alt shows the overview, and ends it.
        if (down) {
            look_over(!overview);
            mend();
        }
    } else if (text_same(name, TEXT("TAB")) &&
               field_has(record_part(request->record, 4, 0, 0), TEXT("ALT"))) {
        // Alt with Tab goes from window to window: the one that has waited longest
        // comes to the front and has the keyboard.
        struct window *next = nullptr;
        for (struct window *window = windows; window < windows + most_windows; window++) {
            if (window->number != 0 && window != terminal &&
                (next == nullptr || window->raised < next->raised)) {
                next = window;
            }
        }
        if (down && next != nullptr) {
            show(next, true);
            mend();
        }
    } else if (overview) {
        // No window has the keyboard while the overview is shown: Escape ends it.
        if (down && text_same(name, TEXT("ESCAPE"))) {
            look_over(false);
            mend();
        }
    } else if (focus != nullptr) {
        build_record(&key, TEXT("KEY"));
        build_field(&key, record_part(request->record, 1, 0, 0));
        build_field(&key, record_part(request->record, 2, 0, 0));
        build_field(&key, record_part(request->record, 3, 0, 0));
        build_number(&key, field_mark, focus->number);
        build_field(&key, record_part(request->record, 4, 0, 0));
        module_post((struct text){focus->owner, focus->owner_length}, built(&key));
    }
}

// What was last copied, for pasting: text, with a field mark between its lines. Only
// the module whose window has the keyboard may copy or paste, so that a program in the
// background cannot read what the user copies (spec section 7, "Programs cannot
// eavesdrop").
static uint8_t copied[1 << 16];
static uint64_t copied_length;

static bool has_keyboard(const struct request *request) {
    return focus != nullptr &&
           text_same(request->module, (struct text){focus->owner, focus->owner_length});
}

// COPY: keeps the text in the raw record sent along. PASTE: the reply's raw record
// TEXT is what was last kept.
void do_copy(const struct request *request, struct builder *reply) {
    struct text records = request->records;
    struct text record = {};
    set_next(&records, &record);
    record = record_raw(record);
    if (!has_keyboard(request) || record.length > sizeof copied) {
        reply_error(reply,
                    TEXT("Only the window with the keyboard copies, and 64 kilobytes at most."));
        return;
    }
    memcpy(copied, record.bytes, record.length);
    copied_length = record.length;
}

void do_paste(const struct request *request, struct builder *reply) {
    static uint8_t reply_bytes[sizeof copied + 64];
    if (!has_keyboard(request)) {
        reply_error(reply, TEXT("Only the window with the keyboard pastes."));
        return;
    }
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("TEXT"));
    build_field(reply, (struct text){copied, copied_length});
}

// SETTINGS: a parameter has changed, so the screen is put together again. The font may
// be another, or its characters another size: every window's owner is told the size of
// a character now, as if its window had been resized.
void do_settings(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    take_colours();
    font_sought = false;
    load_font();
    kept_clear = kept_rows > 0 && cell_high > 0 ? kept_rows * cell_high + kept_margin : kept_clear;
    for (struct window *window = windows; window < windows + most_windows; window++) {
        if (window->number != 0) {
            window->redo = true;
            redraw(window);
            tell(window, TEXT("RESIZED"));
        }
    }
    spoil_all();
    mend();
}

// ALERT: from the events module. Field 1 is an event's number. With text in field 2,
// the event is critical and its text is shown until it is acknowledged; with none, it
// has been acknowledged.
void do_alert(const struct request *request, struct builder *reply) {
    uint64_t event = text_number(record_part(request->record, 1, 0, 0));
    struct text text = record_part(request->record, 2, 0, 0);
    if (!text_same(request->module, TEXT("EVENTS"))) {
        reply_error(reply, TEXT("Only the events module raises alerts."));
        return;
    }
    load_font();
    struct text whose = record_part(request->record, 3, 0, 0);
    text.length = text.length < sizeof alerts[0].text ? text.length : sizeof alerts[0].text;
    whose.length = whose.length <= sizeof alerts[0].account ? whose.length : 0;
    for (uint64_t index = 0; text.length == 0 && index < alert_count; index++) {
        if (alerts[index].event == event) {
            for (uint64_t later = index + 1; later < alert_count; later++) {
                alerts[later - 1] = alerts[later];
            }
            alert_count--;
            index--;
        }
    }
    if (text.length > 0 && alert_count > 0 &&
        text_same(text,
                  (struct text){alerts[alert_count - 1].text, alerts[alert_count - 1].length})) {
        alerts[alert_count - 1].times++;
        alerts[alert_count - 1].event = event;
    } else if (text.length > 0) {
        if (alert_count == most_alerts) {
            for (uint64_t later = 1; later < most_alerts; later++) {
                alerts[later - 1] = alerts[later];
            }
            alert_count--;
        }
        alerts[alert_count].event = event;
        alerts[alert_count].times = 1;
        alerts[alert_count].length = text.length;
        alerts[alert_count].account_length = whose.length;
        memcpy(alerts[alert_count].account, whose.bytes, whose.length);
        memcpy(alerts[alert_count++].text, text.bytes, text.length);
    }
    spoil_all();
    mend();
}

// GIVE and TAKE: the display's state, handed from one version of the module to the
// next when it is replaced (spec section 4, "Replacing a module while running"). Only
// the manager may ask. The state is these records:
//     SCREEN  the height kept clear, the last window number, the last raise, and the
//             numbers of the window with the keyboard and of the terminal's window
//     WINDOW  its number, owner, title, place (x, y, width, height), when raised and
//             account; then, if there was room, FRAME, a raw record: its last frame
//     ALERT   an alert not yet acknowledged: its event, how often, its text and account
void do_give(const struct request *request, struct builder *reply) {
    static uint8_t bytes[1 << 20];
    const uint64_t screen_numbers[] = {(uint64_t)kept_clear,
                                       numbers,
                                       raises,
                                       focus == nullptr ? 0 : focus->number,
                                       terminal == nullptr ? 0 : terminal->number,
                                       (uint64_t)kept_top,
                                       (uint64_t)kept_left};
    if (!text_same(request->module, TEXT("MANAGER"))) {
        reply_error(reply, TEXT("Only the manager may ask that."));
        return;
    }
    *reply = (struct builder){.bytes = bytes, .capacity = sizeof bytes};
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("SCREEN"));
    for (uint64_t index = 0; index < sizeof screen_numbers / sizeof *screen_numbers; index++) {
        build_number(reply, field_mark, screen_numbers[index]);
    }
    for (const struct window *window = windows; window < windows + most_windows; window++) {
        const int64_t place[] = {window->x, window->y, window->wide, window->high};
        if (window->number == 0) {
            continue;
        }
        build_record(reply, TEXT("WINDOW"));
        build_number(reply, field_mark, window->number);
        build_field(reply, (struct text){window->owner, window->owner_length});
        build_field(reply, (struct text){window->title, window->title_length});
        for (uint64_t index = 0; index < sizeof place / sizeof *place; index++) {
            build_field(reply, place[index] < 0 ? TEXT("-") : (struct text){});
            build_number(reply, 0, (uint64_t)(place[index] < 0 ? -place[index] : place[index]));
        }
        build_number(reply, field_mark, window->raised);
        build_field(reply, (struct text){window->account, window->account_length});
        if (reply->length + window->frame_length + 64 < reply->capacity) {
            build_record(reply, TEXT("FRAME"));
            build_field(reply, (struct text){window->frame, window->frame_length});
        }
    }
    for (uint64_t index = 0; index < alert_count; index++) {
        build_record(reply, TEXT("ALERT"));
        build_number(reply, field_mark, alerts[index].event);
        build_number(reply, field_mark, alerts[index].times);
        build_field(reply, (struct text){alerts[index].text, alerts[index].length});
        build_field(reply, (struct text){alerts[index].account, alerts[index].account_length});
    }
}

void do_take(const struct request *request, struct builder *reply) {
    struct window *window = nullptr; // the window the records now being read describe
    struct text record = {};
    uint64_t with_keyboard = 0;
    uint64_t whole_screen = 0;
    if (!text_same(request->module, TEXT("MANAGER"))) {
        reply_error(reply, TEXT("Only the manager may ask that."));
        return;
    }
    for (struct text rest = request->records; set_next(&rest, &record);) {
        struct text kind = record_part(record, 0, 0, 0);
        if (text_same(kind, TEXT("SCREEN"))) {
            kept_clear = number(record, 1);
            numbers = (uint64_t)number(record, 2);
            raises = (uint64_t)number(record, 3);
            with_keyboard = (uint64_t)number(record, 4);
            whole_screen = (uint64_t)number(record, 5);
            kept_top = number(record, 6);
            kept_left = number(record, 7);
        } else if (text_same(kind, TEXT("WINDOW")) &&
                   (window == nullptr || window + 1 < windows + most_windows)) {
            struct text owner = record_part(record, 2, 0, 0);
            struct text title = record_part(record, 3, 0, 0);
            window = window == nullptr ? windows : window + 1;
            window->number = (uint64_t)number(record, 1);
            window->owner_length = owner.length <= sizeof window->owner ? owner.length : 0;
            memcpy(window->owner, owner.bytes, window->owner_length);
            window->title_length = title.length <= sizeof window->title ? title.length : 0;
            memcpy(window->title, title.bytes, window->title_length);
            window->x = number(record, 4);
            window->y = number(record, 5);
            window->wide = number(record, 6);
            window->high = number(record, 7);
            window->raised = (uint64_t)number(record, 8);
            window->account_length = record_part(record, 9, 0, 0).length <= sizeof window->account
                                         ? record_part(record, 9, 0, 0).length
                                         : 0;
            memcpy(window->account, record_part(record, 9, 0, 0).bytes, window->account_length);
            window->frame_length = 0;
            focus = window->number == with_keyboard ? window : focus;
            terminal = window->number == whole_screen ? window : terminal;
        } else if (text_same(kind, TEXT("FRAME")) && window != nullptr &&
                   record_raw(record).length <= frame_room) {
            window->frame_length = record_raw(record).length;
            memcpy(window->frame, record_raw(record).bytes, window->frame_length);
        } else if (text_same(kind, TEXT("ALERT")) && alert_count < most_alerts) {
            struct text text = record_part(record, 3, 0, 0);
            alerts[alert_count].event = (uint64_t)number(record, 1);
            alerts[alert_count].times = (uint64_t)number(record, 2);
            struct text whose = record_part(record, 4, 0, 0);
            alerts[alert_count].length = text.length <= sizeof alerts[0].text ? text.length : 0;
            memcpy(alerts[alert_count].text, text.bytes, alerts[alert_count].length);
            alerts[alert_count].account_length =
                whose.length <= sizeof alerts[0].account ? whose.length : 0;
            memcpy(alerts[alert_count].account, whose.bytes, alerts[alert_count].account_length);
            alert_count++;
        }
    }
    load_font();
    // The windows' pictures are drawn again from their frames. The pictures programs
    // sent did not come across: every owner is told, as if its window had been
    // resized, and sends its pictures again.
    for (struct window *told = windows; told < windows + most_windows; told++) {
        if (told->number != 0) {
            suit(told);
            redraw(told);
            tell(told, TEXT("RESIZED"));
        }
    }
    spoil_all();
    mend();
}

// Keeps a window where the pointer can still reach its strip, no smaller than can be
// taken hold of, and no bigger than the screen, which is as big as its picture can be.
static void confine(struct window *window) {
    int64_t least = (int64_t)parameter_least;
    if (window == terminal) {
        return;
    }
    int64_t room_wide = width - kept_left;
    int64_t room_high = height - kept_clear - kept_top - strip;
    window->wide = window->wide < least       ? least
                   : window->wide > room_wide ? room_wide
                                              : window->wide;
    window->high = window->high < least       ? least
                   : window->high > room_high ? room_high
                                              : window->high;
    window->x = window->x > width - least ? width - least : window->x;
    // A window may hang off the screen's left edge, but not under what the ground
    // keeps there.
    int64_t leftmost = kept_left > 0 ? kept_left : least - window->wide;
    window->x = window->x < leftmost ? leftmost : window->x;
    window->y = window->y > height - kept_clear - least ? height - kept_clear - least : window->y;
    window->y = window->y < kept_top + strip ? kept_top + strip : window->y;
}

// Posts a window's owner what the pointer does over the window's contents: POINTER,
// then the window's number, DOWN, UP or MOVE, and where, from the window's corner.
static void pass_pointer(const struct window *window, struct text what, int64_t turned) {
    uint8_t bytes[96];
    struct builder told = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&told, TEXT("POINTER"));
    build_number(&told, field_mark, window->number);
    build_field(&told, what);
    build_number(&told, field_mark, (uint64_t)(pointer_x - window->x));
    build_number(&told, field_mark, (uint64_t)(pointer_y - window->y));
    if (turned != 0) {
        build_field(&told, turned < 0 ? TEXT("-") : (struct text){});
        build_number(&told, 0, (uint64_t)(turned < 0 ? -turned : turned));
    }
    module_post((struct text){window->owner, window->owner_length}, built(&told));
}

// POINTER: what a pointer's driver posts each time the pointer moves or its button
// changes. Fields 1 and 2 are how far it moved, right and down, field 3 is 1 while
// its first button is held, and field 4 is how far its wheel turned: above 0 away from
// the user. Pressing on a window brings it to the front and gives it
// the keyboard; pressing on the terminal gives the keyboard back to it. The strip
// moves the window, its close mark closes it, an edge resizes it; anything else over
// a window's contents is passed to the window's owner (spec section 7).
// What every move of the pointer ends with. The pointer itself is shown where it is
// now at once. What its moving has spoiled of the screen is mended a moment on, once
// for every move made in that moment: a pointer says where it is far more often than
// the screen can be put together.
static void pointer_done(bool held) {
    pointer_held = held;
    pointer_show(false);
    if (spoiled.right > spoiled.left && !mend_due) {
        uint8_t bytes[32];
        struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
        build_record(&ask, TEXT("TIMER"));
        build_number(&ask, field_mark, 1);
        module_call(TEXT("CORE"), built(&ask));
        mend_due = true;
    }
}

// Whether a press on a window's strip is the second of two together: within half
// a second of the one before, on the same window, and where that one was.
static bool twice(const struct window *window) {
    static uint64_t last_window, last_time;
    static int64_t last_x, last_y;
    uint8_t bytes[16];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&ask, TEXT("TIME"));
    struct text answer = module_call(TEXT("CORE"), built(&ask));
    uint64_t now = text_number(record_part(set_find(answer, TEXT("TIME")), 1, 0, 0));
    int64_t far_x = pointer_x - last_x;
    int64_t far_y = pointer_y - last_y;
    bool again = window->number == last_window && now - last_time <= parameter_doublepress &&
                 far_x * far_x + far_y * far_y <= 16;
    last_window = again ? 0 : window->number;
    last_time = now;
    last_x = pointer_x;
    last_y = pointer_y;
    return again;
}

void do_pointer(const struct request *request, struct builder *reply) {
    bool held = number(request->record, 3) % 2 != 0;
    struct window *over = nullptr;
    (void)reply;
    if (!text_same(request->module, TEXT("HID")) || picture == nullptr) {
        return;
    }
    pointer_show(true);
    pointer_seen = true;
    pointer_x += number(request->record, 1);
    pointer_y += number(request->record, 2);
    pointer_x = pointer_x < 0 ? 0 : pointer_x >= width ? width - 1 : pointer_x;
    pointer_y = pointer_y < 0 ? 0 : pointer_y >= height ? height - 1 : pointer_y;
    if (overview) {
        // A press on a window's small picture picks the window, and a press anywhere
        // in the work area ends the overview. What the ground keeps of the screen's
        // edges is the ground's still.
        bool kept = pointer_x < kept_left || pointer_y < kept_top;
        if (kept && held != pointer_held && terminal != nullptr) {
            pass_pointer(terminal, held ? TEXT("DOWN") : TEXT("UP"), 0);
        } else if (!kept && held && !pointer_held) {
            struct window *picked = nullptr;
            struct place at = {};
            for (struct window *window = windows; window < windows + most_windows; window++) {
                if (glance(window, &at) && pointer_x >= at.x && pointer_x < at.x + at.wide &&
                    pointer_y >= at.y && pointer_y < at.y + at.high) {
                    picked = window;
                }
            }
            look_over(false);
            if (picked != nullptr) {
                show(picked, true);
            }
            spent = true;
        }
        pointer_done(held);
        return;
    }
    // The window under the pointer: the one in front, with its strip and edges.
    for (struct window *window = windows; window < windows + most_windows; window++) {
        if (window->number != 0 && window != terminal && !window->small &&
            pointer_y < height - kept_clear && pointer_x >= kept_left && pointer_y >= kept_top &&
            pointer_x >= window->x - edge && pointer_x < window->x + window->wide + edge &&
            pointer_y >= window->y - strip - edge && pointer_y < window->y + window->high + edge &&
            (over == nullptr || window->raised > over->raised)) {
            over = window;
        }
    }
    bool inside = over != nullptr && pointer_x >= over->x && pointer_x < over->x + over->wide &&
                  pointer_y >= over->y && pointer_y < over->y + over->high;
    if (held && !pointer_held) {
        spoil_window(focus);
        spoil_window(over);
        // The keyboard goes to the window pressed on, or to the ground if none is; but
        // a press on what the ground keeps of the screen's edges leaves it where it is.
        if (over != nullptr || (pointer_x >= kept_left && pointer_y >= kept_top)) {
            focus = over == nullptr ? terminal : over;
        }
        bool on_marks = over != nullptr && pointer_y < over->y && pointer_y >= over->y - strip &&
                        pointer_x < over->x + over->wide;
        if (over == nullptr) {
            // Nothing to take hold of: the press is the ground's.
            if (terminal != nullptr) {
                pass_pointer(terminal, TEXT("DOWN"), 0);
            }
        } else if (on_marks && pointer_x >= over->x + over->wide - close_mark - edge) {
            shut(over);
        } else if (on_marks && pointer_x >= over->x + over->wide - 2 * close_mark) {
            enlarge(over, over->large != 0 ? 0 : fills_all);
        } else if (on_marks && pointer_x >= over->x + over->wide - 3 * close_mark) {
            show(over, false);
        } else {
            over->raised = ++raises;
            taken = inside ? nullptr : over;
            taken_x = pointer_x - over->x;
            taken_y = pointer_y - over->y;
            bool on_strip = pointer_y < over->y && pointer_y >= over->y - strip &&
                            pointer_x >= over->x && pointer_x < over->x + over->wide;
            taken_edges = on_strip ? 0
                                   : (pointer_x < over->x ? 1u : 0) |
                                         (pointer_x >= over->x + over->wide ? 2u : 0) |
                                         (pointer_y < over->y - strip ? 4u : 0) |
                                         (pointer_y >= over->y + over->high ? 8u : 0);
            taken = on_strip || taken_edges != 0 ? over : nullptr;
            taken_moved = false;
            if (taken_edges != 0) {
                over->large = 0; // resized by hand, it is of a size of its own again
            }
            if (inside) {
                pass_pointer(over, TEXT("DOWN"), 0);
            } else if (on_strip && twice(over)) {
                // Pressed twice together, a strip makes its window largest, or as it was.
                enlarge(over, over->large != 0 ? 0 : fills_all);
                taken = nullptr;
            }
        }
    } else if (held && taken != nullptr && taken_edges == 0 && taken->large != 0) {
        // A window that fills the work area, pulled away by its strip, is first as it
        // was before, with its strip's middle under the pointer.
        int64_t far_x = pointer_x - taken->x - taken_x;
        int64_t far_y = pointer_y - taken->y - taken_y;
        if (far_x * far_x + far_y * far_y >= 64) {
            enlarge(taken, 0);
            taken_x = taken->wide / 2;
        }
    } else if (held && taken != nullptr) {
        int64_t right = taken->x + taken->wide;
        int64_t bottom = taken->y + taken->high;
        struct place was = {.x = taken->x, .y = taken->y, .wide = taken->wide, .high = taken->high};
        taken_moved = true;
        spoil_window(taken);
        if (taken_edges == 0) {
            taken->x = pointer_x - taken_x;
            taken->y = pointer_y - taken_y;
        }
        if ((taken_edges & 1) != 0) {
            taken->x = pointer_x < right - 64 ? pointer_x : right - 64;
            taken->wide = right - taken->x;
        }
        if ((taken_edges & 2) != 0) {
            taken->wide = pointer_x - taken->x;
        }
        if ((taken_edges & 4) != 0) {
            taken->y = pointer_y + strip < bottom - 64 ? pointer_y + strip : bottom - 64;
            taken->high = bottom - taken->y;
        }
        if ((taken_edges & 8) != 0) {
            taken->high = pointer_y - taken->y;
        }
        confine(taken);
        resized(taken, &was);
        spoil_window(taken);
    } else if (!held && pointer_held) {
        if (spent) {
            spent = false;
        } else if (taken != nullptr && taken_edges != 0) {
            tell(taken, TEXT("RESIZED"));
        } else if (taken != nullptr && taken_moved) {
            // Let go at an edge of the work area, a window that was moved fills it: all
            // of it at the top, the half on that side at a side.
            unsigned how = pointer_y <= kept_top    ? fills_all
                           : pointer_x <= kept_left ? fills_left
                           : pointer_x >= width - 1 ? fills_right
                                                    : 0;
            if (how != 0) {
                enlarge(taken, how);
            }
        } else if (taken == nullptr && inside) {
            pass_pointer(over, TEXT("UP"), 0);
        } else if (taken == nullptr && over == nullptr && terminal != nullptr) {
            pass_pointer(terminal, TEXT("UP"), 0);
        }
        taken = nullptr;
    } else if (inside) {
        pass_pointer(over, TEXT("MOVE"), 0);
    }
    // The wheel turns for the window the pointer is over: the terminal, if no other.
    const struct window *under = inside ? over : over == nullptr ? terminal : nullptr;
    if (number(request->record, 4) != 0 && under != nullptr) {
        // A notch of the wheel is so many lines, as the parameter WHEEL says: what is
        // passed on is lines.
        pass_pointer(under, TEXT("WHEEL"), number(request->record, 4) * (int64_t)parameter_wheel);
    }
    pointer_done(held);
}

// OVERVIEW: the module whose window is the whole screen asks for the overview to be
// shown, or, if it is shown, for it to end.
void do_overview(const struct request *request, struct builder *reply) {
    if (terminal == nullptr ||
        !text_same(request->module, (struct text){terminal->owner, terminal->owner_length})) {
        reply_error(reply, TEXT("Only the module whose window is the whole screen shows the "
                                "overview."));
        return;
    }
    look_over(!overview);
    mend();
}

// TIMER: the moment is up: what pointer moves spoiled is mended.
void do_timer(const struct request *request, struct builder *reply) {
    (void)reply;
    if (text_same(request->module, TEXT("CORE"))) {
        mend_due = false;
        mend();
    }
}

// The display serves the system file WINDOWS (spec section 7, "What the screen
// shows"): a record for each window, which is its number, then its title, the module
// and the account that own it, where it is (x, y), its width and height, its place in
// the stack (the highest is in front), and YES if it has the keyboard. An account
// sees and changes its own windows, the system account all of them. Writing a record
// moves, resizes or raises its window, or gives it the keyboard; deleting it closes
// the window. The window that is the whole screen is reached by the module that owns
// it whatever account that module has moved to since; it stays as it is, but that it
// may be given the keyboard.
static bool reaches(const struct request *request, const struct window *window) {
    return window->number != 0 &&
           (text_same(request->account, TEXT("SYSTEM")) ||
            (window == terminal &&
             text_same(request->module, (struct text){window->owner, window->owner_length})) ||
            text_same(request->account, (struct text){window->account, window->account_length}));
}

static void serve(const struct request *request, struct builder *reply) {
    static uint8_t reply_bytes[1 << 14];
    struct text wanted = record_part(request->record, 2, 0, 0);
    struct text operation = record_part(request->record, 0, 0, 0);
    bool closing = text_same(operation, TEXT("DELETE"));
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    if (!text_same(record_part(request->record, 1, 1, 0), TEXT("WINDOWS"))) {
        reply_error(reply, TEXT("The display has no such file."));
        return;
    }
    for (struct window *window = windows; window < windows + most_windows; window++) {
        const int64_t place[] = {window->x, window->y, window->wide, window->high};
        bool asked = text_same(operation, TEXT("SCAN"));
        for (uint64_t index = 1; record_part(wanted, 0, index, 0).length > 0; index++) {
            asked = asked || text_number(record_part(wanted, 0, index, 0)) == window->number;
        }
        if (!asked || !reaches(request, window)) {
            continue;
        }
        if (closing) {
            if (window != terminal) {
                shut(window);
            }
            continue;
        }
        build_record(reply, (struct text){});
        build_number(reply, 0, window->number);
        build_field(reply, (struct text){window->title, window->title_length});
        build_field(reply, (struct text){window->owner, window->owner_length});
        build_field(reply, (struct text){window->account, window->account_length});
        for (uint64_t index = 0; index < sizeof place / sizeof *place; index++) {
            build_field(reply, place[index] < 0 ? TEXT("-") : (struct text){});
            build_number(reply, 0, (uint64_t)(place[index] < 0 ? -place[index] : place[index]));
        }
        build_number(reply, field_mark, window->raised);
        build_field(reply, window == focus ? TEXT("YES") : (struct text){});
        build_field(reply, window->small                 ? TEXT("SMALL")
                           : window->large == fills_all  ? TEXT("LARGE")
                           : window->large == fills_left ? TEXT("LEFT")
                           : window->large != 0          ? TEXT("RIGHT")
                                                         : (struct text){});
    }
    if (closing) {
        mend();
    }
}

void do_read(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_scan(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_delete(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_write(const struct request *request, struct builder *reply) {
    struct text record = {};
    for (struct text rest = request->records; set_next(&rest, &record);) {
        struct window *window = windows;
        while (window < windows + most_windows &&
               (window->number != text_number(record_part(record, 0, 0, 0)) ||
                !reaches(request, window))) {
            window++;
        }
        bool keys = text_same(record_part(record, 9, 0, 0), TEXT("YES"));
        if (window == windows + most_windows || (window == terminal && !keys)) {
            reply_error(reply, TEXT("There is no such window of yours to change."));
            return;
        }
        if (window == terminal) {
            spoil_window(focus);
            focus = terminal;
            continue;
        }
        int64_t *const place[] = {&window->x, &window->y, &window->wide, &window->high};
        struct place was = {
            .x = window->x, .y = window->y, .wide = window->wide, .high = window->high};
        spoil_window(window);
        for (uint64_t index = 0; index < sizeof place / sizeof *place; index++) {
            if (record_part(record, 4 + index, 0, 0).length > 0) {
                *place[index] = number(record, 4 + index);
            }
        }
        confine(window);
        if (number(record, 8) != (int64_t)window->raised && number(record, 8) > 0) {
            window->raised = (uint64_t)number(record, 8);
            raises = window->raised > raises ? window->raised : raises;
        }
        if (resized(window, &was)) {
            tell(window, TEXT("RESIZED"));
        }
        // Field 10 is how it is shown: SMALL, out of sight; LARGE, filling the work
        // area, or LEFT or RIGHT, that half of it; NORMAL, in sight and of the size
        // it had before it filled anything. Given the keyboard, a window comes into
        // sight and to the front.
        struct text shown = record_part(record, 10, 0, 0);
        unsigned how = text_same(shown, TEXT("LARGE"))   ? fills_all
                       : text_same(shown, TEXT("LEFT"))  ? fills_left
                       : text_same(shown, TEXT("RIGHT")) ? fills_right
                                                         : 0;
        bool sized = how != 0 || text_same(shown, TEXT("NORMAL"));
        if (sized) {
            enlarge(window, how);
        }
        if (text_same(shown, TEXT("SMALL"))) {
            show(window, false);
        } else if (text_same(record_part(record, 9, 0, 0), TEXT("YES")) ||
                   (sized && window->small)) {
            show(window, true);
        }
        spoil_window(window);
    }
    mend();
}

// IMAGE: sends a picture for a window's frames to draw by name. Field 1 is the
// window's number, field 2 the picture's name, fields 3 and 4 its width and height.
// The raw record sent along is its pixels, row by row, four bytes each: blue, green,
// red, and how far what is under the pixel shows through, 0 for not at all. Sending a
// name again replaces the picture, and the window's frame is drawn again with it. A program sends
// its pictures again when it is told its window is RESIZED.
void do_image(const struct request *request, struct builder *reply) {
    uint8_t bytes[48];
    struct builder ask = {.bytes = bytes, .capacity = sizeof bytes};
    struct window *window = window_of(request, true);
    struct text name = record_part(request->record, 2, 0, 0);
    struct text records = request->records;
    struct text pixels = {};
    struct text why = {};
    int64_t wide = number(request->record, 3);
    int64_t high = number(request->record, 4);
    uint64_t count = (uint64_t)(wide * high);
    set_next(&records, &pixels);
    pixels = record_raw(pixels);
    if (window == nullptr || wide <= 0 || high <= 0 || name.length > sizeof pictures[0].name ||
        pixels.length != count * sizeof(uint32_t)) {
        reply_error(
            reply,
            TEXT(
                "A picture needs a window of yours, a short name, and four bytes for each pixel."));
        return;
    }
    // The place it had before, or a free one: best one whose memory is big enough.
    uint64_t place = most_pictures;
    for (uint64_t index = 0; index < most_pictures; index++) {
        bool same =
            pictures[index].window == window->number &&
            text_same(name, (struct text){pictures[index].name, pictures[index].name_length});
        bool better = place == most_pictures || pictures[index].room >= count;
        if (same) {
            place = index;
            break;
        }
        if (pictures[index].window == 0 && better) {
            place = index;
        }
    }
    if (place == most_pictures) {
        reply_error(reply, TEXT("No more pictures can be kept."));
        return;
    }
    if (pictures[place].room < count) {
        build_record(&ask, TEXT("MEMORY"));
        build_number(&ask, field_mark, pixels.length);
        struct text answer = module_call(TEXT("CORE"), built(&ask));
        if (reply_failed(&answer, &why)) {
            reply_error(reply, why);
            return;
        }
        uint64_t at = text_number(record_part(set_find(answer, TEXT("AT")), 1, 0, 0));
        pictures[place].pixels = (const uint32_t *)at;
        pictures[place].room = count;
    }
    memcpy((void *)(uintptr_t)pictures[place].pixels, pixels.bytes, pixels.length);
    pictures[place].window = window->number;
    pictures[place].name_length = name.length;
    memcpy(pictures[place].name, name.bytes, name.length);
    pictures[place].wide = wide;
    pictures[place].high = high;
    redraw(window);
    mend();
}

// GONE: the manager's word that a module, or a copy of one, is no more. Field 1 is
// its name. The windows that were its are closed.
void do_gone(const struct request *request, struct builder *reply) {
    bool closed = false;
    (void)reply;
    for (struct window *window = windows; window < windows + most_windows; window++) {
        if (window->number != 0 && text_same(request->module, TEXT("MANAGER")) &&
            text_same(record_part(request->record, 1, 0, 0),
                      (struct text){window->owner, window->owner_length})) {
            terminal = terminal == window ? nullptr : terminal;
            shut(window);
            closed = true;
        }
    }
    if (closed) {
        mend();
    }
}
