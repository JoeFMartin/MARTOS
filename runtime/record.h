// Records: the system's one universal data unit (spec section 2), and sets of them,
// which are what every message carries.
//
// A record is its identifier, then its fields, each field begun by a field mark. So the
// identifier is field 0. A field may hold values and a value subvalues. In a raw record
// everything after the first field mark is uninterpreted bytes.
//
// A set is records one after another, each led by its length as four bytes, lowest first.
#ifndef RUNTIME_RECORD_H
#define RUNTIME_RECORD_H

#include <stddef.h>
#include <stdint.h>

constexpr uint8_t field_mark = 0xfe;
constexpr uint8_t value_mark = 0xfd;
constexpr uint8_t subvalue_mark = 0xfc;

// A run of bytes held somewhere else. Nothing marks its end; the length does.
struct text {
    const uint8_t *bytes;
    uint64_t length;
};
#define TEXT(literal) ((struct text){(const uint8_t *)(literal), sizeof(literal) - 1})

bool text_same(struct text one, struct text other);
// Compares two pieces of text byte by byte: below 0 if the first comes first, 0 if
// they are the same, above 0 if the second comes first.
int64_t text_order(struct text one, struct text other);

// The two functions the compiler itself calls, to copy or clear a struct.
void *memcpy(void *restrict to, const void *restrict from, size_t count);
void *memset(void *to, int byte, size_t count);

// Returns one part of a record. Fields count from 0, the identifier. Values and
// subvalues count from 1, and 0 means the whole field or value. A missing part is empty.
struct text record_part(struct text record, uint64_t field, uint64_t value, uint64_t subvalue);

// Returns a number made from text's bytes, the same for the same bytes and very
// likely different for different ones: for spreading identifiers evenly, and for
// seeing that bytes kept somewhere are still whole.
uint64_t text_hash(struct text text);

// Returns where the word after a place in text ends, or with forward false where the
// word before it begins: for moving over text a word at a time. A word is letters,
// digits and _, and the bytes of characters beyond ASCII.
uint64_t text_word(struct text text, uint64_t at, bool forward);

// Takes the next character off the front of text, which is UTF-8 (spec section 7,
// "Appearance"), and returns its code point.
uint32_t text_character(struct text *text);

// A time is kept as the seconds since the start of 1970. Returns it as it is shown, a
// date and a time of day like 2024-03-05 14:07:09, in memory that the next call uses again.
struct text text_time(uint64_t seconds);

// Records hold only text, so a number is its decimal digits.
uint64_t text_number(struct text text);
// A number that may have a sign and a fraction, in whole ten-thousandths.
constexpr int64_t amount_unit = 10000;
int64_t text_amount(struct text text);

// Works out a sum: numbers joined by + - * and /, with brackets; multiplying and
// dividing come before adding and taking away. Its pieces may have spaces or value
// marks between them. A word in it is a name, whose amount named gives; with no named,
// a word makes no sense. wrong is set if the sum makes no sense, or divides by nothing.
int64_t text_sum(struct text sum, int64_t (*named)(struct text name), bool *wrong);

// Copies text in capitals, as words are kept, into room the caller owns.
struct text text_capitals(struct text typed, uint8_t *to, uint64_t room);

// Returns everything after a raw record's identifier.
struct text record_raw(struct text record);

// Says whether one of a field's values is this.
bool field_has(struct text field, struct text value);

// Takes the next record off the front of a set. Returns false when none is left.
bool set_next(struct text *set, struct text *record);
// Returns the first record of a set with this identifier, or nothing.
struct text set_find(struct text set, struct text identifier);

// A set being written into memory the caller owns. It never writes past the capacity;
// full says something did not fit.
struct builder {
    uint8_t *bytes;
    uint64_t capacity;
    uint64_t length;
    uint64_t record; // where the record being written starts
    bool full;
};

// Starts a new record with this identifier. Given a whole record, it copies it.
void build_record(struct builder *builder, struct text identifier);
// Adds bytes to the record being written.
void build_text(struct builder *builder, struct text bytes);
// Adds a mark, unless it is 0, then bytes.
void build_part(struct builder *builder, uint8_t mark, struct text part);
static inline void build_field(struct builder *builder, struct text field) {
    build_part(builder, field_mark, field);
}
// Adds a mark, unless it is 0, then a number as text.
void build_number(struct builder *builder, uint8_t mark, uint64_t number);
// Adds a mark, unless it is 0, then an amount as text: its sign, and its fraction
// without noughts at the end.
void build_amount(struct builder *builder, uint8_t mark, int64_t amount);
// Adds a count and what is counted, as a message says it: "1 record", "3 records",
// and then what was done to them.
void build_count(struct builder *builder, uint64_t count, struct text noun, struct text done);
// Adds a copy of a record with one part replaced. The part is named as for
// record_part, and parts the record lacks are made, empty, on the way to it.
void build_changed(struct builder *builder, struct text record, uint64_t field, uint64_t value,
                   uint64_t subvalue, struct text with);
static inline struct text built(const struct builder *builder) {
    return (struct text){builder->bytes, builder->length};
}

// Replies. A reply is a set whose first record says how the request went: its identifier
// is OK or ERROR, and an ERROR's first field is one line saying why.

// Writes a whole ERROR reply, replacing anything written so far.
void reply_error(struct builder *reply, struct text why);
// Takes the first record off a reply and returns true if it is not OK; why is then its line.
bool reply_failed(struct text *reply, struct text *why);

#endif
