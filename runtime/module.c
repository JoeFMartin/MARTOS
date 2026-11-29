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
        if (entry < module_operation_count) {
            module_operations[entry].run(&request, &reply);
        } else {
            reply_error(&reply, TEXT("The module has no such operation."));
        }
        if (reply.length == 0) {
            build_record(&reply, TEXT("OK"));
        }
        core_trap(trap_reply, (uint64_t)reply.bytes, reply.length, 0, 0);
    }
}
