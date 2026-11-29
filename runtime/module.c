#include "module.h"
#include "abi.h"

// Implemented in trap.s.
uint64_t core_trap(enum trap operation, uint64_t first, uint64_t second, uint64_t third,
                   uint64_t fourth);
[[noreturn]] void module_entry(void);

struct text module_call(struct text module, struct text request) {
    uint64_t length = core_trap(trap_call, (uint64_t)module.bytes, module.length,
                                (uint64_t)request.bytes, request.length);
    return (struct text){(const uint8_t *)reply_base, length};
}

bool module_post(struct text module, struct text request) {
    return core_trap(trap_post, (uint64_t)module.bytes, module.length, (uint64_t)request.bytes,
                     request.length) != 0;
}

void module_wait(void) { core_trap(trap_wait, 0, 0, 0, 0); }

// Where every module starts: it handles one request at a time, for good.
[[noreturn]] void module_entry(void) {
    constexpr uint64_t reply_capacity = 65536;
    static uint8_t reply_bytes[reply_capacity];
    for (;;) {
        struct request request = {};
        request.records.bytes = (const uint8_t *)inbox_base;
        request.records.length = core_trap(trap_receive, 0, 0, 0, 0);
        struct text stamp = {};
        set_next(&request.records, &stamp);
        set_next(&request.records, &request.record);
        request.account = record_part(stamp, 0, 0, 0);
        request.module = record_part(stamp, 1, 0, 0);

        struct builder reply = {.bytes = reply_bytes, .capacity = reply_capacity};
        struct text wanted = record_part(request.record, 0, 0, 0);
        uint64_t entry = 0;
        while (entry < module_operation_count &&
               !text_same(module_operations[entry].name, wanted)) {
            entry++;
        }
        // SETTINGS is every module's: the records sent along are its parameters' new
        // values, each a name and a value. A module can have an operation of that name
        // too, to act on the change.
        bool settings = text_same(wanted, TEXT("SETTINGS"));
        struct text given = {};
        for (struct text rest = request.records; settings && set_next(&rest, &given);) {
            module_setting(record_part(given, 0, 0, 0), record_part(given, 1, 0, 0), true);
        }
        // A request may set parameters for this run only (spec section 3, "Clauses").
        given = entry < module_operation_count && module_operations[entry].settings
                    ? record_part(request.record, clause_settings, 0, 0)
                    : (struct text){};
        bool allowed = true;
        for (uint64_t value = 1; record_part(given, 0, value, 0).length > 0; value++) {
            allowed = allowed && module_setting(record_part(given, 0, value, 1),
                                                record_part(given, 0, value, 2), false);
        }
        if (!allowed) {
            reply_error(&reply,
                        TEXT("One of those settings is unknown, or its value is not allowed."));
        } else if (entry < module_operation_count) {
            module_operations[entry].run(&request, &reply);
        } else if (!settings) {
            reply_error(&reply, TEXT("The module has no such operation."));
        }
        module_settings_restore();
        if (reply.length == 0) {
            build_record(&reply, TEXT("OK"));
        }
        core_trap(trap_reply, (uint64_t)reply.bytes, reply.length, 0, 0);
    }
}
