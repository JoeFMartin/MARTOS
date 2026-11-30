// The image a compile makes: the machine code, the data, and at the end the whole as
// the core loads it (core/image.c reads the same two ELF structures this writes).
#include "compiler.h"

constexpr uint64_t code_room = 2 << 20;
constexpr uint64_t data_room = 2 << 20;
static uint8_t code[code_room];
static uint8_t data[data_room];
static uint64_t code_used, data_used, zero_used;

// A place in the code or the data that holds where a symbol is, to be filled in once
// everything has its place.
struct reference {
    bool in_code;
    bool relative; // four bytes: how far the symbol is from the end of the four
    uint64_t at;
    struct symbol *to;
    uint64_t added;
    struct reference *next;
};
static struct reference *references;

struct symbol *symbol_new(struct text name) {
    struct symbol *symbol = keep(sizeof *symbol);
    symbol->name = name;
    return symbol;
}

static void put(uint8_t *to, uint64_t number, uint64_t bytes) {
    for (uint64_t index = 0; index < bytes; index++) {
        to[index] = (uint8_t)(number >> (8 * index));
    }
}

void code_bytes(struct text bytes) {
    if (bytes.length > code_room - code_used) {
        fail(TEXT("The module's code is too big for the compiler."), (struct text){});
        return;
    }
    memcpy(code + code_used, bytes.bytes, bytes.length);
    code_used += bytes.length;
}

void code_number(uint64_t number, uint64_t bytes) {
    uint8_t written[8];
    put(written, number, bytes);
    code_bytes((struct text){written, bytes});
}

uint64_t code_at(void) { return code_used; }

void code_patch(uint64_t at, uint32_t number) { put(code + at, number, 4); }

static void refer(bool in_code, bool relative, uint64_t at, struct symbol *to, uint64_t added) {
    struct reference *reference = keep(sizeof *reference);
    *reference = (struct reference){in_code, relative, at, to, added, references};
    references = reference;
}

void code_refer(struct symbol *to, uint64_t added, bool relative) {
    refer(true, relative, code_used, to, added);
    code_number(0, relative ? 4 : 8);
}

void data_begin(struct symbol *symbol, uint64_t size, uint64_t align, bool zero) {
    uint64_t *used = zero ? &zero_used : &data_used;
    align = align == 0 ? 1 : align;
    *used = (*used + align - 1) / align * align;
    symbol->section = zero ? section_zero : section_data;
    symbol->at = *used;
    symbol->size = size;
    *used += size;
    if (!zero && data_used > data_room) {
        fail(TEXT("The module's data is too big for the compiler."), (struct text){});
        data_used = 0;
    }
}

void data_put(const struct symbol *symbol, uint64_t offset, uint64_t value, uint64_t bytes) {
    if (symbol->section == section_data && offset + bytes <= symbol->size && bytes <= 8) {
        put(data + symbol->at + offset, value, bytes);
    }
}

void data_put_bytes(const struct symbol *symbol, uint64_t offset, struct text bytes) {
    if (symbol->section == section_data && offset + bytes.length <= symbol->size) {
        memcpy(data + symbol->at + offset, bytes.bytes, bytes.length);
    }
}

void data_refer(const struct symbol *symbol, uint64_t offset, struct symbol *to, uint64_t added) {
    refer(false, false, symbol->at + offset, to, added);
}

bool image_write(struct builder *builder, struct symbol *entry) {
    constexpr uint64_t page = 4096;
    constexpr uint64_t base = 0x400000;
    static uint8_t first[page]; // the two structures, and nothing up to the end of the page
    uint64_t code_pages = (code_used + page - 1) / page * page;
    uint64_t data_bytes = (data_used + 15) / 16 * 16;
    // Where each section is in memory: the code after the first page, the data on the
    // page after the code, and what starts as zeros straight after the data.
    uint64_t places[] = {[section_code] = base + page,
                         [section_data] = base + page + code_pages,
                         [section_zero] = base + page + code_pages + data_bytes};
    for (const struct reference *reference = references; reference != nullptr;
         reference = reference->next) {
        const struct symbol *to = reference->to;
        if (to->section == section_none) {
            place_file = (struct text){};
            fail(TEXT("Nothing in the source defines "), to->name);
            return false;
        }
        uint64_t where = places[to->section] + to->at + reference->added;
        if (reference->relative) {
            put(code + reference->at, where - (places[section_code] + reference->at + 4), 4);
        } else {
            put((reference->in_code ? code : data) + reference->at, where, 8);
        }
    }
    // The header (see struct header in core/image.c), then a program for the code and
    // one for the data (struct program there).
    memcpy(first, "\177ELF\2\1\1", 7);
    put(first + 16, 2, 2);  // a program to run
    put(first + 18, 62, 2); // for this processor
    put(first + 20, 1, 4);
    put(first + 24, places[entry->section] + entry->at, 8);
    put(first + 32, 64, 8); // the programs follow the header
    put(first + 52, 64, 2);
    put(first + 54, 56, 2);
    put(first + 56, 2, 2);
    for (uint64_t which = 0; which < 2; which++) {
        uint8_t *program = first + 64 + which * 56;
        uint64_t at = which == 0 ? page : page + code_pages;
        put(program, 1, 4);                      // to be loaded
        put(program + 4, which == 0 ? 5 : 6, 4); // read and run, or read and write
        put(program + 8, at, 8);
        put(program + 16, base + at, 8);
        put(program + 24, base + at, 8);
        put(program + 32, which == 0 ? code_used : data_bytes, 8);
        put(program + 40, which == 0 ? code_used : data_bytes + zero_used, 8);
        put(program + 48, page, 8);
    }
    build_field(builder, (struct text){first, page});
    build_text(builder, (struct text){code, code_pages});
    build_text(builder, (struct text){data, data_bytes});
    return !builder->full;
}
