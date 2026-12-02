#include "declared.h"

// SAY: what the verb HI runs.
void do_say(const struct request *request, struct builder *reply) {
    build_record(reply, TEXT("OK"));
    build_field(reply, TEXT("Hi from a module that came in on a stick, "));
    build_text(reply, record_part(request->record, clause_records, 1, 0));
    module_end();
}
