#include "declared.h"

// START: the core's one request at start-up. Its records are the bundle: each is a
// module's name, then its built code. Starts every module in it but this one.
void do_start(const struct request *request, struct builder *reply) {
    static uint8_t bytes[1 << 20];
    struct text bundle = request->records;
    struct text module = {};
    while (set_next(&bundle, &module)) {
        struct text name = record_part(module, 0, 0, 0);
        if (text_same(name, module_name)) {
            continue;
        }
        struct builder start = {.bytes = bytes, .capacity = sizeof bytes};
        build_record(&start, TEXT("START"));
        build_field(&start, name);
        build_field(&start, request->account);
        build_record(&start, TEXT("CODE"));
        build_field(&start, record_raw(module));
        struct text answer = module_call(TEXT("CORE"), built(&start));
        struct text why = {};
        if (start.full || reply_failed(&answer, &why)) {
            reply_error(reply, start.full ? TEXT("A module in the bundle is too big.") : why);
            return;
        }
    }
}
