#include "declared.h"

static uint8_t request_bytes[1 << 20]; // where requests to other modules are written
static uint8_t device_bytes[4096];     // the device records the core handed over

// Sends what was written to a module. Returns why it failed, or nothing.
static struct text send(struct text module, const struct builder *request) {
    struct text answer = module_call(module, built(request));
    struct text why = {};
    if (request->full) {
        return TEXT("A request was too big to write.");
    }
    return reply_failed(&answer, &why) ? why : (struct text){};
}

// Returns the handed-over device of this kind, or nothing.
static struct text device_of(struct text devices, struct text kind) {
    struct text device = {};
    while (kind.length > 0 && set_next(&devices, &device)) {
        if (text_same(record_part(device, 1, 0, 0), kind)) {
            return device;
        }
    }
    return (struct text){};
}

// Starts one module of the bundle. A module that drives a device the boot loader
// handed over is granted that device's memory and then told to drive it.
static struct text start_module(struct text name, struct text account, struct text module,
                                struct text devices) {
    struct text kind = record_part(set_find(module, TEXT("drives")), 1, 0, 0);
    struct text device = device_of(devices, kind);
    struct builder request = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&request, TEXT("START"));
    build_field(&request, name);
    build_field(&request, account);
    build_field(&request, record_part(device, 3, 0, 0));
    build_field(&request, record_part(set_find(module, TEXT("priority")), 1, 0, 0));
    build_record(&request, TEXT("CODE"));
    build_field(&request, record_raw(set_find(module, TEXT("CODE"))));
    struct text why = send(TEXT("CORE"), &request);
    if (why.length == 0 && device.length > 0) {
        request.length = 0;
        build_record(&request, TEXT("DRIVE"));
        build_record(&request, record_part(device, 0, 0, 0));
        build_field(&request, record_raw(device));
        why = send(name, &request);
    }
    return why;
}

// START: the core's one request at start-up. Its records are the bundle. Each record
// of the bundle's MODULES file is a module's name, then a set: the lines of its
// declaration and its CODE. Starts every module but this one.
void do_start(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&ask, TEXT("HANDOVER"));
    struct text devices = module_call(TEXT("CORE"), built(&ask));
    struct text why = {};
    if (reply_failed(&devices, &why) || devices.length > sizeof device_bytes) {
        reply_error(reply, TEXT("The core did not say what the boot loader handed over."));
        return;
    }
    memcpy(device_bytes, devices.bytes, devices.length);
    devices.bytes = device_bytes;

    struct text bundle = request->records;
    struct text entry = {};
    while (why.length == 0 && set_next(&bundle, &entry)) {
        struct text name = record_part(entry, 1, 0, 0);
        if (text_same(record_part(entry, 0, 0, 0), TEXT("MODULES")) &&
            !text_same(name, module_name)) {
            why = start_module(name, request->account, record_raw(record_raw(entry)), devices);
        }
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
