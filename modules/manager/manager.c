#include "abi.h"
#include "declared.h"

static uint8_t request_bytes[1 << 20]; // where requests to other modules are written
static uint8_t device_bytes[1 << 16];  // every device found so far, as a set of records
static struct builder devices = {.bytes = device_bytes, .capacity = sizeof device_bytes};

// What START is working from. Both lie in its request, so they last as long as it does.
static struct text bundle;
static struct text account;

// The names of the modules started so far.
constexpr uint64_t most_modules = 64;
static struct text running[most_modules];
static uint64_t running_count;

// Sends what was written to a module. Returns why it failed, or nothing; the records
// after the reply's first are left in answer.
static struct text send(struct text module, const struct builder *request, struct text *answer) {
    struct text why = {};
    *answer = module_call(module, built(request));
    if (request->full) {
        return TEXT("A request was too big to write.");
    }
    return reply_failed(answer, &why) ? why : (struct text){};
}

static bool is_running(struct text name) {
    for (uint64_t index = 0; index < running_count; index++) {
        if (text_same(running[index], name)) {
            return true;
        }
    }
    return false;
}

// Starts a module of the bundle from its built form, with the device memory it is
// granted. The core's answer says where that memory went.
static struct text start_module(struct text name, struct text module, struct text memory,
                                struct text *answer) {
    struct builder request = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&request, TEXT("START"));
    build_field(&request, name);
    build_field(&request, account);
    build_field(&request, memory);
    build_field(&request, record_part(set_find(module, TEXT("priority")), 1, 0, 0));
    build_record(&request, set_find(module, TEXT("CODE")));
    if (running_count == most_modules) {
        return TEXT("Too many modules to keep track of.");
    }
    running[running_count++] = name;
    return send(TEXT("CORE"), &request, answer);
}

// Returns the bundle's module whose declaration says it drives this kind of device.
static struct text driver_of(struct text kind, struct text *name) {
    struct text rest = bundle;
    struct text entry = {};
    while (set_next(&rest, &entry)) {
        struct text module = record_raw(record_raw(entry));
        struct text drives = set_find(module, TEXT("drives"));
        for (uint64_t field = 1; record_part(drives, field, 0, 0).length > 0; field++) {
            if (text_same(record_part(drives, field, 0, 0), kind)) {
                *name = record_part(entry, 1, 0, 0);
                return module;
            }
        }
    }
    return (struct text){};
}

// Gives a device to the module that drives its kind: starts the module if need be,
// grants it the device's memory and tells it to drive, passing on what the core said:
// where the memory went and what the device must be told so its signals arrive
// (fields 1 to 3 of DRIVE). The reply may hold the records
// of further devices found through this one; they join the others. A device no
// module drives is left alone (spec section 8, "Finding devices").
static struct text drive(struct text device) {
    struct text name = {};
    struct text module = driver_of(record_part(device, 1, 0, 0), &name);
    struct text memory = record_part(device, 3, 0, 0);
    struct builder request = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    struct text found = {};
    struct text why = {};
    if (module.length == 0) {
        return why;
    }
    if (!is_running(name)) {
        why = start_module(name, module, memory, &answer);
    } else {
        build_record(&request, TEXT("GRANT"));
        build_field(&request, name);
        build_field(&request, memory);
        why = send(TEXT("CORE"), &request, &answer);
    }
    if (why.length == 0) {
        request.length = 0;
        build_record(&request, TEXT("DRIVE"));
        build_field(&request, record_raw(set_find(answer, TEXT("AT"))));
        build_record(&request, device);
        why = send(name, &request, &answer);
    }
    while (why.length == 0 && set_next(&answer, &found)) {
        build_record(&devices, found);
    }
    return why;
}

// START: the core's one request at start-up. Its records are the bundle. Each record
// of the bundle's MODULES file is a module's name, then a set: the lines of its
// declaration and its CODE. Starts every module that drives no device, then gives
// each device to its driver, beginning with those the boot loader handed over.
void do_start(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    struct text entry = {};
    bundle = request->records;
    account = request->account;
    running[running_count++] = module_name;
    build_record(&ask, TEXT("HANDOVER"));
    struct text why = send(TEXT("CORE"), &ask, &answer);
    while (why.length == 0 && set_next(&answer, &entry)) {
        build_record(&devices, entry);
    }
    for (struct text rest = bundle; why.length == 0 && set_next(&rest, &entry);) {
        struct text name = record_part(entry, 1, 0, 0);
        struct text module = record_raw(record_raw(entry));
        if (!is_running(name) && set_find(module, TEXT("drives")).length == 0) {
            why = start_module(name, module, (struct text){}, &answer);
        }
    }
    // The set of devices grows as drivers find more, so walk it by position.
    for (uint64_t at = 0; why.length == 0 && at < devices.length;) {
        struct text rest = {devices.bytes + at, devices.length - at};
        set_next(&rest, &entry);
        at = devices.length - rest.length;
        why = drive(entry);
    }
    if (why.length == 0 && devices.full) {
        why = TEXT("Too many devices to keep track of.");
    }
    if (why.length > 0) {
        // Start-up failed: say why in plain text, if the text display is there to say it.
        struct builder show = {.bytes = request_bytes, .capacity = sizeof request_bytes};
        build_record(&show, TEXT("SHOW"));
        build_field(&show, why);
        reply_error(reply, why);
        module_call(TEXT("TEXTDISPLAY"), built(&show));
    }
}
