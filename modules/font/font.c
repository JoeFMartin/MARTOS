// The font engine (spec section 12, "Scalable fonts"). It turns a character of an
// outline font, at a size, into a small picture that says how much of each pixel the
// character covers, for the display module to mix in the text's colour. A font is a
// TrueType file, a record of the system's file FONTS: its characters are outlines made
// of straight lines and curves, in units of which so many make the font's size. All
// the arithmetic here is in whole numbers.
#include "declared.h"

// The fonts read so far, and where in each the tables this engine reads are.
constexpr uint64_t most_fonts = 4;
constexpr uint64_t font_room = 1 << 20;
struct font {
    uint8_t name[32];
    uint64_t name_length;
    uint64_t length;
    const uint8_t *shapes;        // the outlines, one after another (the table glyf)
    const uint8_t *places;        // where each outline begins (loca)
    const uint8_t *codes;         // which outline each character has (cmap, in its format 4)
    const uint8_t *advances;      // how far each outline moves the pen (hmtx)
    int64_t units;                // how many units make the font's size
    int64_t ascent, descent, gap; // how far lines reach above and below, and lie apart
    uint64_t count;               // how many outlines there are
    uint64_t measured;            // how many of them have an advance of their own
    bool wide_places;             // places are four bytes each, not two
    bool fixed;                   // every character is as wide as every other
    uint8_t bytes[font_room];
};
static struct font fonts[most_fonts];
static uint64_t fonts_read;

// A font's numbers are kept highest byte first.
static uint64_t high(const uint8_t *at, uint64_t bytes) {
    uint64_t value = 0;
    for (uint64_t index = 0; index < bytes; index++) {
        value = value << 8 | at[index];
    }
    return value;
}

static int64_t signed16(const uint8_t *at) {
    int64_t value = (int64_t)high(at, 2);
    return value >= 0x8000 ? value - 0x10000 : value;
}

// Returns a table of a font by its four-letter name, or null.
static const uint8_t *table(const struct font *font, const char *name) {
    uint64_t tables = high(font->bytes + 4, 2);
    for (uint64_t index = 0; index < tables && 12 + 16 * index + 16 <= font->length; index++) {
        const uint8_t *entry = font->bytes + 12 + 16 * index;
        uint64_t at = high(entry + 8, 4);
        if (entry[0] == (uint8_t)name[0] && entry[1] == (uint8_t)name[1] &&
            entry[2] == (uint8_t)name[2] && entry[3] == (uint8_t)name[3] &&
            at + high(entry + 12, 4) <= font->length) {
            return font->bytes + at;
        }
    }
    return nullptr;
}

// Returns a font by its name in FONTS, read if it has not been yet; null if there is
// no such record or it is not a font this engine reads.
static struct font *font_of(struct text name) {
    uint8_t ask_bytes[96];
    struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
    struct text why = {};
    struct text record = {};
    for (uint64_t index = 0; index < most_fonts; index++) {
        if (text_same(name, (struct text){fonts[index].name, fonts[index].name_length})) {
            return &fonts[index];
        }
    }
    struct font *font = &fonts[fonts_read % most_fonts]; // in place of the oldest
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("FONTS"));
    build_part(&ask, value_mark, TEXT("SYSTEM"));
    build_field(&ask, name);
    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
    if (name.length == 0 || name.length > sizeof font->name || reply_failed(&answer, &why) ||
        !set_next(&answer, &record) || record_raw(record).length > font_room ||
        record_raw(record).length < 12) {
        return nullptr;
    }
    font->name_length = 0;
    font->length = record_raw(record).length;
    memcpy(font->bytes, record_raw(record).bytes, font->length);
    const uint8_t *heading = table(font, "head");
    const uint8_t *lines = table(font, "hhea");
    const uint8_t *most = table(font, "maxp");
    const uint8_t *maps = table(font, "cmap");
    const uint8_t *post = table(font, "post");
    font->shapes = table(font, "glyf");
    font->places = table(font, "loca");
    font->advances = table(font, "hmtx");
    font->codes = nullptr;
    // Of the ways the font maps characters to outlines, the one for Unicode's first
    // 65536 characters, in the format that lists runs of them (4).
    for (uint64_t index = 0; maps != nullptr && index < high(maps + 2, 2); index++) {
        const uint8_t *entry = maps + 4 + 8 * index;
        const uint8_t *map = maps + high(entry + 4, 4);
        bool unicode = high(entry, 2) == 0 || (high(entry, 2) == 3 && high(entry + 2, 2) == 1);
        if (unicode && high(map, 2) == 4) {
            font->codes = map;
        }
    }
    if ((high(font->bytes, 4) != 0x00010000 && high(font->bytes, 4) != 0x74727565) ||
        heading == nullptr || lines == nullptr || most == nullptr || font->shapes == nullptr ||
        font->places == nullptr || font->advances == nullptr || font->codes == nullptr ||
        high(heading + 18, 2) == 0) {
        return nullptr;
    }
    font->units = (int64_t)high(heading + 18, 2);
    font->wide_places = high(heading + 50, 2) != 0;
    font->ascent = signed16(lines + 4);
    font->descent = -signed16(lines + 6);
    font->gap = signed16(lines + 8);
    font->measured = high(lines + 34, 2);
    font->count = high(most + 4, 2);
    font->fixed = post != nullptr && high(post + 12, 4) != 0;
    font->name_length = name.length;
    memcpy(font->name, name.bytes, name.length);
    fonts_read++;
    return font;
}

// Returns the number of the outline a character has: 0, the font's mark for a
// character it lacks, if it has none.
static uint64_t outline_of(const struct font *font, uint64_t character) {
    const uint8_t *map = font->codes;
    uint64_t runs = high(map + 6, 2) / 2;
    const uint8_t *ends = map + 14;
    const uint8_t *starts = ends + 2 * runs + 2;
    const uint8_t *shifts = starts + 2 * runs;
    const uint8_t *ranges = shifts + 2 * runs;
    for (uint64_t run = 0; character < 0x10000 && run < runs; run++) {
        if (character > high(ends + 2 * run, 2)) {
            continue;
        }
        uint64_t start = high(starts + 2 * run, 2);
        uint64_t range = high(ranges + 2 * run, 2);
        if (character < start) {
            return 0;
        }
        if (range == 0) {
            return (character + high(shifts + 2 * run, 2)) & 0xffff;
        }
        uint64_t found = high(ranges + 2 * run + range + 2 * (character - start), 2);
        return found == 0 ? 0 : (found + high(shifts + 2 * run, 2)) & 0xffff;
    }
    return 0;
}

// How far an outline moves the pen, in the font's units.
static int64_t advance_of(const struct font *font, uint64_t outline) {
    uint64_t at = outline < font->measured ? outline : font->measured - 1;
    return font->measured == 0 ? 0 : (int64_t)high(font->advances + 4 * at, 2);
}

// The character being drawn: its outline as straight edges, in sixty-fourths of a
// pixel, measured from the pen's place on the line, down being more. An edge that
// lies flat is left out: it adds nothing to what is covered.
constexpr uint64_t most_edges = 8192;
struct spot {
    int64_t x, y;
};
static struct {
    struct spot from, to;
} edges[most_edges];
static uint64_t edge_count;
static struct spot least, most_far; // the corners of the box the edges lie in
static int64_t size;                // the size asked for, in pixels
static const struct font *drawn;

// Turns a place in the font's units into sixty-fourths of a pixel.
static struct spot placed(int64_t x, int64_t y) {
    int64_t wide = x * size * 64;
    int64_t tall = -y * size * 64;
    return (struct spot){(wide - (wide < 0 ? drawn->units - 1 : 0)) / drawn->units,
                         (tall - (tall < 0 ? drawn->units - 1 : 0)) / drawn->units};
}

static void edge(struct spot from, struct spot to) {
    if (edge_count == 0) {
        least = most_far = from;
    }
    least.x = to.x < least.x ? to.x : least.x;
    least.y = to.y < least.y ? to.y : least.y;
    most_far.x = to.x > most_far.x ? to.x : most_far.x;
    most_far.y = to.y > most_far.y ? to.y : most_far.y;
    if (from.y != to.y && edge_count < most_edges) {
        edges[edge_count].from = from;
        edges[edge_count++].to = to;
    }
}

// A curve from one spot to another, bent towards a third (a quadratic curve), as
// short straight edges: the more of them the longer the curve.
static void curve(struct spot from, struct spot bend, struct spot to) {
    int64_t reach = (to.x > from.x ? to.x - from.x : from.x - to.x) +
                    (to.y > from.y ? to.y - from.y : from.y - to.y);
    int64_t steps = reach / 128 + 2;
    steps = steps > 32 ? 32 : steps;
    struct spot last = from;
    for (int64_t step = 1; step <= steps; step++) {
        int64_t left = steps - step;
        struct spot next = {(left * left * from.x + 2 * left * step * bend.x + step * step * to.x) /
                                (steps * steps),
                            (left * left * from.y + 2 * left * step * bend.y + step * step * to.y) /
                                (steps * steps)};
        edge(last, step == steps ? to : next);
        last = next;
    }
}

// Adds the edges of an outline, moved by so many units. An outline is closed lines,
// each a run of points that are on the line or bend it; or it is made of other
// outlines, each moved to its place.
static void outline(uint64_t number, int64_t move_x, int64_t move_y, int depth) {
    constexpr uint64_t most_points = 2048;
    static struct spot points[most_points];
    static bool on[most_points];
    const struct font *font = drawn;
    uint64_t wide = font->wide_places ? 4 : 2;
    if (number >= font->count || depth > 4) {
        return;
    }
    uint64_t at = high(font->places + wide * number, wide) * (font->wide_places ? 1 : 2);
    uint64_t next = high(font->places + wide * (number + 1), wide) * (font->wide_places ? 1 : 2);
    const uint8_t *shape = font->shapes + at;
    if (next <= at) {
        return; // a character with nothing to draw, such as a space
    }
    int64_t lines = signed16(shape);
    if (lines < 0) {
        // Made of others: for each, some flags, its number, and where it goes.
        for (const uint8_t *part = shape + 10;;) {
            uint64_t flags = high(part, 2);
            uint64_t other = high(part + 2, 2);
            bool words = (flags & 1) != 0;
            int64_t x = words ? signed16(part + 4) : part[4] >= 128 ? part[4] - 256 : part[4];
            int64_t y = words ? signed16(part + 6) : part[5] >= 128 ? part[5] - 256 : part[5];
            part += words ? 8 : 6;
            part += (flags & 0x08) != 0 ? 2 : (flags & 0x40) != 0 ? 4 : (flags & 0x80) != 0 ? 8 : 0;
            outline(other, move_x + ((flags & 2) != 0 ? x : 0), move_y + ((flags & 2) != 0 ? y : 0),
                    depth + 1);
            if ((flags & 0x20) == 0) {
                return;
            }
        }
    }
    const uint8_t *ends = shape + 10;
    uint64_t count = lines == 0 ? 0 : high(ends + 2 * (uint64_t)(lines - 1), 2) + 1;
    const uint8_t *flags = ends + 2 * (uint64_t)lines;
    flags +=
        2 + high(flags, 2); // past the instructions for fitting it to pixels, which are not used
    if (count > most_points) {
        return;
    }
    // Each point's flags, where one byte may stand for several points; then how far
    // each is from the one before, across and then up, in one byte or two.
    const uint8_t *read = flags;
    static uint8_t kinds[most_points];
    for (uint64_t point = 0; point < count;) {
        uint8_t kind = *read++;
        uint64_t times = (kind & 8) != 0 ? 1u + *read++ : 1u;
        for (; times > 0 && point < count; times--) {
            kinds[point++] = kind;
        }
    }
    for (int axis = 0; axis < 2; axis++) {
        int64_t value = 0;
        uint8_t brief = axis == 0 ? 2 : 4;
        uint8_t same = axis == 0 ? 16 : 32;
        for (uint64_t point = 0; point < count; point++) {
            if ((kinds[point] & brief) != 0) {
                value += (kinds[point] & same) != 0 ? *read : -(int64_t)*read;
                read++;
            } else if ((kinds[point] & same) == 0) {
                value += signed16(read);
                read += 2;
            }
            if (axis == 0) {
                points[point].x = value;
            } else {
                points[point] = placed(points[point].x + move_x, value + move_y);
                on[point] = (kinds[point] & 1) != 0;
            }
        }
    }
    // Each closed line. Two bending points in a row have a point on the line midway
    // between them, which the font leaves out.
    for (uint64_t line = 0, first = 0; line < (uint64_t)lines; line++) {
        uint64_t last = high(ends + 2 * line, 2);
        if (last >= count || last < first) {
            return;
        }
        struct spot midway = {(points[first].x + points[last].x) / 2,
                              (points[first].y + points[last].y) / 2};
        struct spot start = on[first] ? points[first] : on[last] ? points[last] : midway;
        struct spot here = start;
        struct spot bend = {};
        bool bent = false;
        for (uint64_t step = 0; step <= last - first; step++) {
            uint64_t point = first + step;
            if ((step == 0 && on[first]) || (point == last && !on[first] && on[last])) {
                continue; // where the line starts
            }
            if (on[point]) {
                if (bent) {
                    curve(here, bend, points[point]);
                } else {
                    edge(here, points[point]);
                }
                here = points[point];
                bent = false;
            } else {
                if (bent) {
                    struct spot between = {(bend.x + points[point].x) / 2,
                                           (bend.y + points[point].y) / 2};
                    curve(here, bend, between);
                    here = between;
                }
                bend = points[point];
                bent = true;
            }
        }
        if (bent) {
            curve(here, bend, start);
        } else {
            edge(here, start);
        }
        first = last + 1;
    }
}

static void build_signed(struct builder *builder, int64_t number) {
    build_field(builder, number < 0 ? TEXT("-") : (struct text){});
    build_number(builder, 0, (uint64_t)(number < 0 ? -number : number));
}

// Sixty-fourths of a pixel as whole pixels: the pixel a place is in, and the first
// pixel wholly past it.
static int64_t pixel_of(int64_t value) { return value >= 0 ? value / 64 : -((63 - value) / 64); }

static int64_t pixel_past(int64_t value) { return -pixel_of(-value); }

// METRICS: what a font's lines measure at a size. Field 1 is the font's name in
// FONTS and field 2 the size in pixels. The reply's record METRICS holds, in pixels,
// how far a line reaches above the place its letters stand on and below it, how far
// apart lines are, how far a character moves the pen, and FIXED if every character
// moves it as far.
void do_metrics(const struct request *request, struct builder *reply) {
    const struct font *font = font_of(record_part(request->record, 1, 0, 0));
    int64_t pixels = (int64_t)text_number(record_part(request->record, 2, 0, 0));
    if (font == nullptr || pixels < 4 || pixels > 400) {
        reply_error(reply, TEXT("There is no such outline font, or no such size."));
        return;
    }
    int64_t above = (font->ascent * pixels + font->units - 1) / font->units;
    int64_t below = (font->descent * pixels + font->units - 1) / font->units;
    int64_t apart = above + below + font->gap * pixels / font->units;
    int64_t pen =
        (advance_of(font, outline_of(font, 'M')) * pixels + font->units / 2) / font->units;
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("METRICS"));
    build_number(reply, field_mark, (uint64_t)above);
    build_number(reply, field_mark, (uint64_t)below);
    build_number(reply, field_mark, (uint64_t)apart);
    build_number(reply, field_mark, (uint64_t)pen);
    build_field(reply, font->fixed ? TEXT("FIXED") : (struct text){});
}

// GLYPH: the picture of one character. Field 1 is the font's name, field 2 the size
// in pixels and field 3 the character's number in Unicode. The reply's record GLYPH
// holds how far the character moves the pen, how far right of the pen its picture
// begins, how many rows above the line the letters stand on it begins, and its width
// and height, all in pixels; the raw record after it holds a byte for each pixel of
// the picture, row by row: how much of the pixel is covered, 255 being all of it.
//
// What is covered is found a row of pixels at a time, along eight lines through each
// row: where the outline's edges cross a line, what lies between a crossing going one
// way and the crossing that undoes it is inside.
void do_glyph(const struct request *request, struct builder *reply) {
    constexpr int64_t lines = 8;
    constexpr uint64_t most_crossings = 64;
    constexpr int64_t most_wide = 512;
    static uint8_t reply_bytes[1 << 18];
    const struct font *font = font_of(record_part(request->record, 1, 0, 0));
    size = (int64_t)text_number(record_part(request->record, 2, 0, 0));
    if (font == nullptr || size < 4 || size > 400) {
        reply_error(reply, TEXT("There is no such outline font, or no such size."));
        return;
    }
    uint64_t number = outline_of(font, text_number(record_part(request->record, 3, 0, 0)));
    drawn = font;
    edge_count = 0;
    least = most_far = (struct spot){};
    outline(number, 0, 0, 0);
    int64_t left = pixel_of(least.x);
    int64_t top = pixel_of(least.y);
    int64_t wide = edge_count == 0 ? 0 : pixel_past(most_far.x) - left;
    int64_t tall = edge_count == 0 ? 0 : pixel_past(most_far.y) - top;
    wide = wide > most_wide ? most_wide : wide < 0 ? 0 : wide;
    tall = tall > most_wide ? most_wide : tall < 0 ? 0 : tall;
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    build_record(reply, TEXT("GLYPH"));
    build_number(reply, field_mark,
                 (uint64_t)((advance_of(font, number) * size + font->units / 2) / font->units));
    build_signed(reply, left);
    build_signed(reply, -top);
    build_number(reply, field_mark, (uint64_t)wide);
    build_number(reply, field_mark, (uint64_t)tall);
    build_record(reply, TEXT("PIXELS"));
    build_field(reply, (struct text){});
    for (int64_t row = 0; row < tall; row++) {
        static uint32_t covered[most_wide];
        memset(covered, 0, sizeof covered);
        for (int64_t line = 0; line < lines; line++) {
            int64_t y = (top + row) * 64 + (2 * line + 1) * 64 / (2 * lines);
            int64_t crossings[most_crossings];
            int8_t ways[most_crossings];
            uint64_t count = 0;
            for (uint64_t index = 0; index < edge_count && count < most_crossings; index++) {
                struct spot from = edges[index].from;
                struct spot to = edges[index].to;
                bool down = to.y > from.y;
                if (y < (down ? from.y : to.y) || y >= (down ? to.y : from.y)) {
                    continue;
                }
                int64_t x = from.x + (y - from.y) * (to.x - from.x) / (to.y - from.y) - left * 64;
                uint64_t place = count++;
                for (; place > 0 && crossings[place - 1] > x; place--) {
                    crossings[place] = crossings[place - 1];
                    ways[place] = ways[place - 1];
                }
                crossings[place] = x;
                ways[place] = down ? 1 : -1;
            }
            int64_t inside = 0;
            for (uint64_t index = 0; index + 1 < count; index++) {
                inside += ways[index];
                int64_t from = crossings[index] < 0 ? 0 : crossings[index];
                int64_t to = crossings[index + 1] > wide * 64 ? wide * 64 : crossings[index + 1];
                if (inside == 0 || to <= from) {
                    continue;
                }
                if (from / 64 == to / 64) {
                    covered[from / 64] += (uint32_t)(to - from);
                    continue;
                }
                covered[from / 64] += (uint32_t)(64 - from % 64);
                for (int64_t pixel = from / 64 + 1; pixel < to / 64; pixel++) {
                    covered[pixel] += 64;
                }
                if (to % 64 != 0) {
                    covered[to / 64] += (uint32_t)(to % 64);
                }
            }
        }
        for (int64_t pixel = 0; pixel < wide; pixel++) {
            uint32_t most = 64 * (uint32_t)lines;
            uint8_t byte = (uint8_t)((covered[pixel] > most ? most : covered[pixel]) * 255 / most);
            build_text(reply, (struct text){&byte, 1});
        }
    }
}
