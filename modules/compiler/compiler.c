// The compiler (spec section 10, "The compiler"): COMPILE CLOCK turns the source
// records of the module CLOCK, and the runtime library's, into the module's built
// form, and installs it by a write to the file CODE, as the build on the development
// computer does. The module's declaration, the record CLOCK.DECL, is read first: it
// says what the built form says of the module, and the C made from it is compiled with
// the rest. A copy of this module is made for each compile and ends with it.
#include "compiler.h"
#include "declare.h"

constexpr uint64_t form_room = 3 << 20;
static uint8_t form_bytes[form_room];
static uint8_t request_bytes[form_room + 4096];
// What is made from the declaration: its records, and the C to include and to compile.
constexpr uint64_t made_room = 1 << 19;
static uint8_t made_bytes[3][made_room];

// A record the declaration embeds: one of a file of the system account's.
static struct text embedded(struct text file, struct text record) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text why = {};
    struct text found = {};
    build_record(&ask, TEXT("READ"));
    build_field(&ask, file);
    build_part(&ask, value_mark, TEXT("SYSTEM"));
    build_field(&ask, record);
    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
    return !reply_failed(&answer, &why) && set_next(&answer, &found) ? record_raw(found)
                                                                     : (struct text){};
}

void do_compile(const struct request *request, struct builder *reply) {
    static uint8_t name_bytes[80];
    static uint8_t library_bytes[8];
    struct text typed = record_part(request->record, clause_records, 1, 0);
    struct text module = {name_bytes, typed.length < 64 ? typed.length : 0};
    struct builder form = {.bytes = form_bytes, .capacity = form_room};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder made[3] = {{.bytes = made_bytes[0], .capacity = made_room},
                              {.bytes = made_bytes[1], .capacity = made_room},
                              {.bytes = made_bytes[2], .capacity = made_room}};
    struct text why = {};
    struct text record = {};
    struct text lines = {};
    module_end();
    place_file = (struct text){}; // nothing has been read yet, so what is wrong has no place
    for (uint64_t at = 0; at < module.length; at++) {
        name_bytes[at] = typed.bytes[at] >= 'a' && typed.bytes[at] <= 'z' ? typed.bytes[at] - 32
                                                                          : typed.bytes[at];
    }
    memcpy(name_bytes + module.length, ".DECL", 5);
    source_load(module, request->account);
    // Which runtime library the module is built with: the first digits of a number
    // that is different for any other source of it (spec section 9).
    for (uint64_t digit = 0; digit < sizeof library_bytes; digit++) {
        library_bytes[digit] =
            (uint8_t)"0123456789ABCDEF"[source_sum(TEXT("RUNTIME")) >> (60 - 4 * digit) & 15];
    }
    if (failure.length == 0 &&
        !source_lines(module, (struct text){name_bytes, module.length + 5}, &lines)) {
        fail(TEXT("The file SOURCE has no source for a module called "), module);
    } else if (failure.length == 0 &&
               !declare(lines, (struct text){library_bytes, sizeof library_bytes}, embedded,
                        &made[0], &made[1], &made[2], &why)) {
        fail(why, (struct text){});
    }
    if (failure.length == 0 && record_part(request->record, clause_check, 0, 0).length > 0) {
        // Asked to check: the manager says whether installing the module should be
        // agreed to first (its operation CHECK), from the declaration alone.
        build_record(&ask, TEXT("CHECK"));
        build_field(&ask, TEXT("CODE"));
        build_record(&ask, module);
        build_field(&ask, built(&made[0]));
        struct text answer = module_call(TEXT("MANAGER"), built(&ask));
        set_next(&answer, &record);
        build_record(reply, TEXT("OK"));
        build_field(reply, record_part(record, 1, 0, 0));
        build_field(reply, record_part(record, 2, 0, 0));
        return;
    }
    if (failure.length == 0) {
        source_add(module, TEXT("DECLARED.H"),
                   (struct text){made[1].bytes + 4, made[1].length - 4});
        source_add(module, TEXT("DECLARED.C"),
                   (struct text){made[2].bytes + 4, made[2].length - 4});
    }
    // Every C file of the module, and of the runtime library, which is compiled into
    // every module (spec section 9); and of the library of parts, if the declaration
    // says "with: PARTS" (spec section 14).
    bool parts =
        text_same(record_part(set_find(built(&made[0]), TEXT("with")), 1, 0, 0), TEXT("PARTS"));
    for (uint64_t folder = 0; folder < (parts ? 3 : 2); folder++) {
        struct text from = folder == 0 ? module : folder == 1 ? TEXT("RUNTIME") : TEXT("PARTS");
        uint64_t index = 0;
        struct text file = {};
        while (failure.length == 0 && source_next(&index, from, TEXT(".C"), &file)) {
            uint64_t mark = lent();
            tokens_read(from, file);
            parse();
            hand_back(mark);
        }
    }
    struct symbol *trap = parse_shared(TEXT("core_trap"));
    if (trap->section == section_none) {
        generate_trap(trap);
    }
    // The built form is the declaration's records and then the code.
    for (struct text records = built(&made[0]); set_next(&records, &record);) {
        build_record(&form, record);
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
        struct text answer = module_call(TEXT("MANAGER"), built(&ask));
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
    // What the manager had to say of the install: words already in use.
    build_text(reply, why.length > 0 ? TEXT(" ") : (struct text){});
    build_text(reply, why);
}
