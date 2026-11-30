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

struct text module_call_own(struct text module, struct text request) {
    uint64_t length = core_trap(trap_call_own, (uint64_t)module.bytes, module.length,
                                (uint64_t)request.bytes, request.length);
    return (struct text){(const uint8_t *)reply_base, length};
}

// A severity's place among the four, lowest first.
static uint64_t rank(struct text severity) {
    static const struct text severities[] = {
        {(const uint8_t *)"TRACE", 5},
        {(const uint8_t *)"NOTE", 4},
        {(const uint8_t *)"WARNING", 7},
        {(const uint8_t *)"CRITICAL", 8},
    };
    uint64_t place = 0;
    while (place < 3 && !text_same(severity, severities[place])) {
        place++;
    }
    return place;
}

void module_record(struct text name, struct text severity, struct text lowest, struct text detail) {
    uint8_t bytes[512];
    struct builder record = {.bytes = bytes, .capacity = sizeof bytes};
    if (rank(severity) < rank(lowest)) {
        return;
    }
    build_record(&record, TEXT("RECORD"));
    build_field(&record, name);
    build_field(&record, severity);
    build_field(&record, (struct text){detail.bytes, detail.length < 400 ? detail.length : 400});
    module_post(TEXT("EVENTS"), built(&record));
}

bool module_post(struct text module, struct text request) {
    return core_trap(trap_post, (uint64_t)module.bytes, module.length, (uint64_t)request.bytes,
                     request.length) != 0;
}

void module_wait(void) { core_trap(trap_wait, 0, 0, 0, 0); }

static bool ending;

void module_end(void) { ending = true; }

uint8_t module_port(uint64_t port, uint8_t value, bool writing) {
    return (uint8_t)core_trap(trap_port, port, value, writing ? 1 : 0, 0);
}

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
            if (text_same(record_part(given, 0, 0, 0), TEXT("PRIORITY"))) {
                // Its priority level is the core's to act on (spec section 6).
                uint8_t bytes[48];
                struct builder level = {.bytes = bytes, .capacity = sizeof bytes};
                build_record(&level, TEXT("LEVEL"));
                build_field(&level, record_part(given, 1, 0, 0));
                module_call(TEXT("CORE"), built(&level));
            }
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
        if (ending) {
            core_trap(trap_end, 0, 0, 0, 0);
        }
    }
}
