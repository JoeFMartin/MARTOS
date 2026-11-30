// The calculator: CALC 2 + 3 * 4 says 14. A sum is numbers joined by + - * and /,
// with brackets; multiplying and dividing come before adding and taking away. Numbers
// are amounts, whole ten-thousandths (runtime/record.h), so an answer has up to four
// decimal places. The runtime library works the sum out (text_sum), as it does for a
// name of a dictionary that is a calculation.
#include "declared.h"

// WORK: what the verb CALC runs. The records clause is the sum, as the reader sent it:
// a value mark where each space was typed. The reply's line is the answer.
void do_work(const struct request *request, struct builder *reply) {
    bool wrong = false;
    int64_t answer = text_sum(record_part(request->record, clause_records, 0, 0), nullptr, &wrong);
    if (wrong) {
        reply_error(reply, TEXT("I cannot work that out."));
    } else {
        build_record(reply, TEXT("OK"));
        build_amount(reply, field_mark, answer);
    }
    module_end();
}
