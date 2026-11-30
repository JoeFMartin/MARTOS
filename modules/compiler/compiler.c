// The compiler (spec section 10, "The compiler"): COMPILE CLOCK turns the source
// records of the module CLOCK, and the runtime library's, into the module's built
// form, and installs it by a write to the file CODE, as the build on the development
// computer does. A copy of this module is made for each compile and ends with it.
#include "compiler.h"

constexpr uint64_t form_room = 3 << 20;
static uint8_t form_bytes[form_room];
static uint8_t request_bytes[form_room + 4096];

void do_compile(const struct request *request, struct builder *reply) {
    static uint8_t name_bytes[64];
    struct text typed = record_part(request->record, clause_records, 1, 0);
    struct text module = {name_bytes, typed.length < sizeof name_bytes ? typed.length : 0};
    struct builder form = {.bytes = form_bytes, .capacity = form_room};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text why = {};
    struct text record = {};
    uint64_t files = 0;
    module_end();
    for (uint64_t at = 0; at < module.length; at++) {
        name_bytes[at] = typed.bytes[at] >= 'a' && typed.bytes[at] <= 'z' ? typed.bytes[at] - 32
                                                                          : typed.bytes[at];
    }
    // Every C file of the module, and of the runtime library, which is compiled into
    // every module (spec section 9).
    source_load(module);
    for (uint64_t folder = 0; folder < 2; folder++) {
        uint64_t index = 0;
        struct text file = {};
        while (failure.length == 0 &&
               source_next(&index, folder == 0 ? module : TEXT("RUNTIME"), TEXT(".C"), &file)) {
            uint64_t mark = lent();
            tokens_read(folder == 0 ? module : TEXT("RUNTIME"), file);
            parse();
            hand_back(mark);
            files += folder == 0 ? 1 : 0;
        }
    }
    if (files == 0) {
        place_file = (struct text){};
        fail(TEXT("The file SOURCE has no source for a module called "), module);
    }
    struct symbol *trap = parse_shared(TEXT("core_trap"));
    if (trap->section == section_none) {
        generate_trap(trap);
    }
    // The built form is the declaration's records and then the code. The compiler does
    // not read declarations yet, so the records are those of the form now installed:
    // a record of the file CODE of the account the module belongs to, the caller's.
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("CODE"));
    build_field(&ask, module);
    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
    if (failure.length == 0 && (reply_failed(&answer, &why) || !set_next(&answer, &record))) {
        place_file = (struct text){};
        fail(TEXT("The build has not installed a module called "), module);
    }
    for (struct text records = record_raw(record);
         failure.length == 0 && set_next(&records, &record);) {
        if (!text_same(record_part(record, 0, 0, 0), TEXT("CODE"))) {
            build_record(&form, record);
        }
    }
    build_record(&form, TEXT("CODE"));
    if (failure.length == 0 && !image_write(&form, parse_shared(TEXT("module_entry")))) {
        fail(TEXT("The module is too big for the compiler."), (struct text){});
    }
    if (failure.length == 0) {
        ask.length = 0;
        build_record(&ask, TEXT("WRITE"));
        build_field(&ask, TEXT("CODE"));
        build_record(&ask, module);
        build_field(&ask, built(&form));
        answer = module_call(TEXT("MANAGER"), built(&ask));
        if (reply_failed(&answer, &why)) {
            place_file = (struct text){};
            fail(why, (struct text){});
        }
    }
    if (failure.length > 0) {
        reply_error(reply, failure);
        return;
    }
    build_record(reply, TEXT("OK"));
    build_field(reply, module);
    build_text(reply, TEXT(" compiled: "));
    build_number(reply, 0, form.length);
    build_text(reply, TEXT(" bytes."));
}
