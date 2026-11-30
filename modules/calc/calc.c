// The calculator: CALC 2 + 3 * 4 says 14. A sum is numbers joined by + - * and /,
// with brackets; multiplying and dividing come before adding and taking away. Numbers
// are amounts, whole ten-thousandths (runtime/record.h), so an answer has up to four
// decimal places.
#include "declared.h"

// The sum as the reader sent it, a value mark where each space was typed; how far it
// has been read; and whether something in it made no sense.
static struct text sum;
static uint64_t at;
static bool wrong;

static int64_t worked(bool products);

// The byte being read, or 0 past the end.
static uint8_t here(void) { return at < sum.length ? sum.bytes[at] : 0; }

// The next byte that is part of the sum.
static uint8_t next(void) {
    while (here() == value_mark) {
        at++;
    }
    return here();
}

// A number, a sum in brackets, or either with a minus before it.
static int64_t value(void) {
    uint8_t byte = next();
    uint64_t from = at++;
    if (byte == '-') {
        return -value();
    }
    if (byte == '(') {
        int64_t inside = worked(false);
        wrong |= next() != ')';
        at++;
        return inside;
    }
    for (at = from; (here() >= '0' && here() <= '9') || here() == '.'; at++) {
    }
    wrong |= at == from;
    return text_amount((struct text){sum.bytes + from, at - from});
}

// Values multiplied and divided, if products; otherwise those products added and
// taken away.
static int64_t worked(bool products) {
    int64_t left = products ? value() : worked(true);
    for (;;) {
        uint8_t sign = next();
        if (products ? sign != '*' && sign != '/' : sign != '+' && sign != '-') {
            return left;
        }
        at++;
        int64_t right = products ? value() : worked(true);
        if (sign == '+') {
            left += right;
        } else if (sign == '-') {
            left -= right;
        } else if (sign == '*') {
            left = left * right / amount_unit;
        } else if (right != 0) {
            left = left * amount_unit / right;
        } else {
            wrong = true;
        }
    }
}

// WORK: what the verb CALC runs. The records clause is the sum; the reply's line is
// the answer.
void do_work(const struct request *request, struct builder *reply) {
    sum = record_part(request->record, clause_records, 0, 0);
    at = 0;
    wrong = false;
    int64_t answer = worked(false);
    if (wrong || next() != 0) {
        reply_error(reply, TEXT("I cannot work that out."));
    } else {
        build_record(reply, TEXT("OK"));
        build_amount(reply, field_mark, answer);
    }
    module_end();
}
