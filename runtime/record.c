#include "record.h"

constexpr uint64_t length_bytes = 4; // the length that leads each record of a set

bool text_same(struct text one, struct text other) {
    if (one.length != other.length) {
        return false;
    }
    for (uint64_t at = 0; at < one.length; at++) {
        if (one.bytes[at] != other.bytes[at]) {
            return false;
        }
    }
    return true;
}

int64_t text_order(struct text one, struct text other) {
    for (uint64_t at = 0; at < one.length && at < other.length; at++) {
        if (one.bytes[at] != other.bytes[at]) {
            return (int64_t)one.bytes[at] - (int64_t)other.bytes[at];
        }
    }
    return (int64_t)one.length - (int64_t)other.length;
}

uint64_t text_word(struct text text, uint64_t at, bool forward) {
    for (int in_word = 0; in_word < 2; in_word++) {
        // First over what lies between words, then over the word.
        while (forward ? at < text.length : at > 0) {
            uint8_t byte = text.bytes[forward ? at : at - 1];
            bool of_word = (byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') ||
                           (byte >= 'a' && byte <= 'z') || byte == '_' ||
                           (byte >= 0x80 && byte < subvalue_mark);
            if (of_word != (in_word == 1)) {
                break;
            }
            at = forward ? at + 1 : at - 1;
        }
    }
    return at;
}

// Copying and filling: here in C, for the system's own compiler and for the tests on
// the development computer. What the build makes for the machine uses the processor's
// own instructions for them instead (x86_64/bytes.s).
#ifndef COPIES_IN_ASSEMBLY
void *memcpy(void *restrict to, const void *restrict from, size_t count) {
    for (size_t at = 0; at < count; at++) {
        ((uint8_t *)to)[at] = ((const uint8_t *)from)[at];
    }
    return to;
}

void *memset(void *to, int byte, size_t count) {
    for (size_t at = 0; at < count; at++) {
        ((uint8_t *)to)[at] = (uint8_t)byte;
    }
    return to;
}
#endif

// Returns the piece of text at this position, counting from 0, where mark divides pieces.
static struct text piece(struct text text, uint8_t mark, uint64_t position) {
    uint64_t start = 0;
    for (uint64_t at = 0; at <= text.length; at++) {
        if (at == text.length || text.bytes[at] == mark) {
            if (position-- == 0) {
                return (struct text){text.bytes + start, at - start};
            }
            start = at + 1;
        }
    }
    return (struct text){};
}

struct text record_part(struct text record, uint64_t field, uint64_t value, uint64_t subvalue) {
    struct text part = piece(record, field_mark, field);
    if (value > 0) {
        part = piece(part, value_mark, value - 1);
    }
    if (subvalue > 0) {
        part = piece(part, subvalue_mark, subvalue - 1);
    }
    return part;
}

uint64_t text_number(struct text text) {
    uint64_t number = 0;
    for (uint64_t at = 0; at < text.length && text.bytes[at] >= '0' && text.bytes[at] <= '9';
         at++) {
        number = number * 10 + text.bytes[at] - '0';
    }
    return number;
}

struct text text_time(uint64_t seconds) {
    static uint8_t bytes[32];
    struct builder shown = {.bytes = bytes, .capacity = sizeof bytes};
    // The date: days counted in the calendar's cycles of 400 years, and each year
    // from March, so that a leap day comes last.
    uint64_t days = seconds / 86400 + 719468;
    uint64_t in_cycle = days % 146097;
    uint64_t year = (in_cycle - in_cycle / 1460 + in_cycle / 36524 - in_cycle / 146096) / 365;
    uint64_t in_year = in_cycle - (365 * year + year / 4 - year / 100);
    uint64_t month = (5 * in_year + 2) / 153;
    const uint64_t parts[] = {
        days / 146097 * 400 + year + (month >= 10 ? 1 : 0),
        month < 10 ? month + 3 : month - 9,
        in_year - (153 * month + 2) / 5 + 1,
        seconds / 3600 % 24,
        seconds / 60 % 60,
        seconds % 60,
    };
    build_record(&shown, (struct text){});
    for (uint64_t part = 0; part < 6; part++) {
        build_text(&shown, (struct text){(const uint8_t *)&" -- ::"[part], part > 0 ? 1 : 0});
        build_text(&shown, parts[part] < 10 ? TEXT("0") : (struct text){});
        build_number(&shown, 0, parts[part]);
    }
    return (struct text){bytes + 4, shown.length - 4};
}

int64_t text_amount(struct text text) {
    int64_t value = 0;
    int64_t scale = 0;
    bool negative = text.length > 0 && text.bytes[0] == '-';
    for (uint64_t at = negative ? 1 : 0; at < text.length; at++) {
        if (text.bytes[at] == '.' && scale == 0) {
            scale = 1;
        } else if (text.bytes[at] >= '0' && text.bytes[at] <= '9' && scale < amount_unit) {
            value = value * 10 + text.bytes[at] - '0';
            scale *= 10;
        } else {
            break;
        }
    }
    value *= scale == 0 ? amount_unit : amount_unit / scale;
    return negative ? -value : value;
}

// A sum being worked out: its text, how far it has been read, whether something in it
// made no sense, and what gives a name's amount.
struct sum {
    struct text text;
    uint64_t at;
    bool wrong;
    int64_t (*named)(struct text name);
};

static int64_t sum_worked(struct sum *sum, bool products);

// The next byte that is part of the sum, or 0 past its end.
static uint8_t sum_next(struct sum *sum) {
    while (sum->at < sum->text.length &&
           (sum->text.bytes[sum->at] == ' ' || sum->text.bytes[sum->at] == value_mark)) {
        sum->at++;
    }
    return sum->at < sum->text.length ? sum->text.bytes[sum->at] : 0;
}

// A number, a name, a sum in brackets, or any of them with a minus before it.
static int64_t sum_value(struct sum *sum) {
    uint8_t byte = sum_next(sum);
    uint64_t from = sum->at++;
    if (byte == '-') {
        return -sum_value(sum);
    }
    if (byte == '(') {
        int64_t inside = sum_worked(sum, false);
        sum->wrong |= sum_next(sum) != ')';
        sum->at++;
        return inside;
    }
    bool name = sum->named != nullptr && ((byte | 0x20) >= 'a' && (byte | 0x20) <= 'z');
    for (sum->at = from; sum->at < sum->text.length; sum->at++) {
        uint8_t here = sum->text.bytes[sum->at];
        bool digit = here >= '0' && here <= '9';
        bool letter = ((here | 0x20) >= 'a' && (here | 0x20) <= 'z') || here == '_';
        if (!(digit || (name ? letter : here == '.'))) {
            break;
        }
    }
    struct text piece = {sum->text.bytes + from, sum->at - from};
    sum->wrong |= sum->at == from;
    return name ? sum->named(piece) : text_amount(piece);
}

// Values multiplied and divided, if products; otherwise those products added and
// taken away.
static int64_t sum_worked(struct sum *sum, bool products) {
    int64_t left = products ? sum_value(sum) : sum_worked(sum, true);
    for (;;) {
        uint8_t sign = sum_next(sum);
        if (products ? sign != '*' && sign != '/' : sign != '+' && sign != '-') {
            return left;
        }
        sum->at++;
        int64_t right = products ? sum_value(sum) : sum_worked(sum, true);
        if (sign == '+') {
            left += right;
        } else if (sign == '-') {
            left -= right;
        } else if (sign == '*') {
            left = left * right / amount_unit;
        } else if (right != 0) {
            left = left * amount_unit / right;
        } else {
            sum->wrong = true;
        }
    }
}

int64_t text_sum(struct text text, int64_t (*named)(struct text name), bool *wrong) {
    struct sum sum = {.text = text, .named = named};
    int64_t answer = sum_worked(&sum, false);
    *wrong = sum.wrong || sum_next(&sum) != 0;
    return answer;
}

struct text text_capitals(struct text typed, uint8_t *to, uint64_t room) {
    uint64_t length = typed.length < room ? typed.length : room;
    for (uint64_t at = 0; at < length; at++) {
        to[at] = typed.bytes[at] >= 'a' && typed.bytes[at] <= 'z' ? typed.bytes[at] - 32
                                                                  : typed.bytes[at];
    }
    return (struct text){to, length};
}

struct text record_raw(struct text record) {
    uint64_t start = piece(record, field_mark, 0).length + 1;
    return start > record.length ? (struct text){}
                                 : (struct text){record.bytes + start, record.length - start};
}

bool set_next(struct text *set, struct text *record) {
    if (set->length < length_bytes) {
        return false;
    }
    uint64_t length = 0;
    for (uint64_t byte = 0; byte < length_bytes; byte++) {
        length |= (uint64_t)set->bytes[byte] << (8 * byte);
    }
    if (length > set->length - length_bytes) {
        return false;
    }
    *record = (struct text){set->bytes + length_bytes, length};
    set->bytes += length_bytes + length;
    set->length -= length_bytes + length;
    return true;
}

struct text set_find(struct text set, struct text identifier) {
    struct text record = {};
    while (set_next(&set, &record) && !text_same(record_part(record, 0, 0, 0), identifier)) {
        record = (struct text){};
    }
    return record;
}

// Besides adding the bytes, this brings the record's leading length up to date.
void build_text(struct builder *builder, struct text bytes) {
    if (builder->full || bytes.length > builder->capacity - builder->length) {
        builder->full = true;
        return;
    }
    memcpy(builder->bytes + builder->length, bytes.bytes, bytes.length);
    builder->length += bytes.length;
    uint64_t length = builder->length - builder->record - length_bytes;
    for (uint64_t byte = 0; byte < length_bytes; byte++) {
        builder->bytes[builder->record + byte] = (uint8_t)(length >> (8 * byte));
    }
}

void build_record(struct builder *builder, struct text identifier) {
    if (builder->capacity - builder->length < length_bytes) {
        builder->full = true;
        return;
    }
    builder->record = builder->length;
    builder->length += length_bytes;
    build_text(builder, identifier);
}

uint32_t text_character(struct text *text) {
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

uint64_t text_hash(struct text text) {
    uint64_t value = 0xcbf29ce484222325; // the FNV-1a hash, in its 64-bit form
    for (uint64_t at = 0; at < text.length; at++) {
        value = (value ^ text.bytes[at]) * 0x100000001b3;
    }
    return value;
}

void build_part(struct builder *builder, uint8_t mark, struct text part) {
    build_text(builder, (struct text){&mark, mark != 0 ? 1 : 0});
    build_text(builder, part);
}

void build_number(struct builder *builder, uint8_t mark, uint64_t number) {
    uint8_t digits[20];
    uint64_t first = sizeof digits;
    do {
        digits[--first] = (uint8_t)('0' + number % 10);
        number /= 10;
    } while (number > 0);
    if (mark != 0) {
        build_text(builder, (struct text){&mark, 1});
    }
    build_text(builder, (struct text){digits + first, sizeof digits - first});
}

void build_amount(struct builder *builder, uint8_t mark, int64_t amount) {
    uint64_t whole = (uint64_t)(amount < 0 ? -amount : amount);
    uint64_t fraction = whole % amount_unit;
    uint8_t digits[] = {(uint8_t)('0' + fraction / 1000), (uint8_t)('0' + fraction / 100 % 10),
                        (uint8_t)('0' + fraction / 10 % 10), (uint8_t)('0' + fraction % 10)};
    uint64_t length = sizeof digits;
    while (length > 0 && digits[length - 1] == '0') {
        length--;
    }
    build_part(builder, mark, amount < 0 ? TEXT("-") : (struct text){});
    build_number(builder, 0, whole / amount_unit);
    build_text(builder, length > 0 ? TEXT(".") : (struct text){});
    build_text(builder, (struct text){digits, length});
}

// Copies text with one of its pieces replaced: the piece at wanted[level], counting
// from 0, where marks[level] divides pieces. A wanted of UINT64_MAX means the whole text.
static void change(struct builder *builder, struct text text, const uint64_t *wanted, int level,
                   struct text with) {
    const uint8_t marks[] = {field_mark, value_mark, subvalue_mark};
    if (level == 3 || wanted[level] == UINT64_MAX) {
        build_text(builder, with);
        return;
    }
    uint64_t count = 1;
    for (uint64_t at = 0; at < text.length; at++) {
        count += text.bytes[at] == marks[level] ? 1 : 0;
    }
    for (uint64_t index = 0; index < count || index <= wanted[level]; index++) {
        struct text part = index < count ? piece(text, marks[level], index) : (struct text){};
        if (index > 0) {
            build_text(builder, (struct text){&marks[level], 1});
        }
        if (index == wanted[level]) {
            change(builder, part, wanted, level + 1, with);
        } else {
            build_text(builder, part);
        }
    }
}

bool field_has(struct text field, struct text value) {
    for (uint64_t index = 1; record_part(field, 0, index, 0).length > 0; index++) {
        if (text_same(record_part(field, 0, index, 0), value)) {
            return true;
        }
    }
    return false;
}

void build_count(struct builder *builder, uint64_t count, struct text noun, struct text done) {
    build_number(builder, 0, count);
    build_text(builder, TEXT(" "));
    build_text(builder, noun);
    build_text(builder, count == 1 ? (struct text){} : TEXT("s"));
    build_text(builder, done);
}

void build_changed(struct builder *builder, struct text record, uint64_t field, uint64_t value,
                   uint64_t subvalue, struct text with) {
    const uint64_t wanted[] = {field, value == 0 ? UINT64_MAX : value - 1,
                               subvalue == 0 ? UINT64_MAX : subvalue - 1};
    change(builder, record, wanted, 0, with);
}

void reply_error(struct builder *reply, struct text why) {
    reply->length = 0;
    build_record(reply, TEXT("ERROR"));
    build_field(reply, why);
}

bool reply_failed(struct text *reply, struct text *why) {
    struct text status = {};
    set_next(reply, &status);
    *why = record_part(status, 1, 0, 0);
    return !text_same(record_part(status, 0, 0, 0), TEXT("OK"));
}
