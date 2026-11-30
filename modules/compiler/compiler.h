// What the parts of the compiler share (spec section 10, "The compiler"). A compile
// goes: the module's source records are read (tokens.c), each source file is turned
// into tokens with its includes and macros dealt with (tokens.c), the tokens into
// trees of what the code says (parse.c), each function's tree into machine code
// (generate.c), and all of it into the image the core loads (image.c).
#ifndef COMPILER_COMPILER_H
#define COMPILER_COMPILER_H

#include "declared.h"

// The first thing found wrong, with its place in the source; empty while nothing is.
// Once it is set the tokens run out, so every part stops soon after.
extern struct text failure;
extern struct text place_file; // the source being read, and the line, for fail
extern uint64_t place_line;
void fail(struct text why, struct text what); // what is added to why: a name, mostly

// Memory for one compile: kept until its end, or lent until handed back.
void *keep(uint64_t bytes);
void *lend(uint64_t bytes);
uint64_t lent(void);
void hand_back(uint64_t mark);

// Reads the source records a module is made from. Its own are those of its folder in
// the file SOURCE of the account that asks, if that account has such a file with
// source for it, and else in the system's; the runtime library's are the system's
// (spec section 11, "Who may install").
void source_load(struct text module, struct text account);
// Each record of a folder whose name ends as given, in turn; index starts at 0.
bool source_next(uint64_t *index, struct text folder, struct text ending, struct text *name);
// The lines of one record of a folder; false if there is no such record.
bool source_lines(struct text folder, struct text file, struct text *lines);
// Adds a record made during the compile, to be read like those of SOURCE.
void source_add(struct text folder, struct text file, struct text lines);
// A number that changes whenever any record read from a folder does: the sum of the
// records' hashes.
uint64_t source_sum(struct text folder);

enum token_kind { token_end, token_name, token_number, token_text, token_mark };
struct token {
    uint8_t kind;     // an enum token_kind
    bool is_unsigned; // a number written with u, or too big to be signed
    bool is_wide;     // a number that does not fit in 32 bits, or written with l
    uint16_t file;    // which source record it is from
    uint32_t line;
    struct text text; // a name or mark as written; a string's bytes
    uint64_t number;  // a number's or a character's value
};
// One source file as tokens, everything it includes in place and its macros replaced.
// The last is a token_end.
extern struct token *tokens;
void tokens_read(struct text folder, struct text name);
void place_at(const struct token *token);

enum type_kind {
    type_void,
    type_bool,
    type_integer,
    type_pointer,
    type_array,
    type_function,
    type_struct
};
struct member {
    struct text name;
    struct type *type;
    uint64_t offset;
    struct member *next;
};
struct type {
    enum type_kind kind;
    uint64_t size, align;
    bool is_signed;
    bool open;              // an array whose length is not known yet
    struct type *of;        // what a pointer points to, an array holds, a function returns
    uint64_t count;         // an array's length
    struct member *members; // a struct's members, or a function's parameters
};

// Something with a place in the image: a function, an object, a string.
enum section { section_none, section_code, section_data, section_zero };
struct symbol {
    struct text name;
    enum section section;
    uint64_t at; // where in its section
    uint64_t size;
    struct symbol *next;
};
struct symbol *symbol_new(struct text name);

// What the code says, as a tree. Every node has the type of its value.
enum node_kind {
    node_number,      // value
    node_string,      // symbol: the bytes
    node_local,       // value: where in the function's frame
    node_global,      // symbol; after: its value is known, and is value
    node_member,      // left, and value: how far into it
    node_deref,       // what left points to
    node_address,     // where left is
    node_cast,        // left as this node's type
    node_negate,      // -left
    node_not,         // !left
    node_invert,      // ~left
    node_binary,      // left mark right: + - * / % & | ^ < >   (< and > are the shifts)
    node_compare,     // left mark right: = ! < > [ ]   ([ is <=, ] is >=)
    node_and,         // left && right
    node_or,          // left || right
    node_assign,      // left = right
    node_assign_with, // left mark= right; a step (++ --) is one too, and after says
                      // the value is what left was before
    node_conditional, // left ? right : third
    node_comma,       // left, then right
    node_call,        // left called with right, whose next are the arguments; value:
                      // where in the frame a struct it returns is to be put
    node_zero,        // left filled with zeros
    // Statements.
    node_block,  // left, whose next are the statements
    node_if,     // left ? right : third
    node_loop,   // while left: right, then third; after: right is done once before left
    node_return, // left, or nothing
    node_break,
    node_continue,
};
struct node {
    enum node_kind kind;
    uint8_t mark;
    bool after;
    struct type *type;
    struct node *left, *right, *third, *next;
    uint64_t value;
    struct symbol *symbol;
};

// Reads the tokens as C, and has each function and object put in the image.
void parse(void);
// What every source file of the module can name, by its name.
struct symbol *parse_shared(struct text name);
// Works out a tree that the compiler can know the value of: a number, or a place in
// the image (a symbol and how far past it). Returns false if it is neither.
bool constant(const struct node *node, uint64_t *value, struct symbol **symbol);

// generate.c: a function's machine code, from its tree; frame is how much of the stack
// its variables take. And the one routine no source has: the trap into the core.
void generate(struct symbol *function, const struct node *body, uint64_t frame);
void generate_trap(struct symbol *function);

// image.c: the code and data so far, and the image at the end.
void code_bytes(struct text bytes);
void code_number(uint64_t number, uint64_t bytes);
uint64_t code_at(void);
void code_patch(uint64_t at, uint32_t number);
void code_refer(struct symbol *to, uint64_t added, bool relative); // 8 bytes, or 4 relative
void data_begin(struct symbol *symbol, uint64_t size, uint64_t align, bool zero);
void data_put(const struct symbol *symbol, uint64_t offset, uint64_t value, uint64_t bytes);
void data_put_bytes(const struct symbol *symbol, uint64_t offset, struct text bytes);
void data_refer(const struct symbol *symbol, uint64_t offset, struct symbol *to, uint64_t added);
// Writes the image, as the core loads it, into a builder as one field. Returns false
// if something the code names was never defined, having said so with fail.
bool image_write(struct builder *builder, struct symbol *entry);

#endif
