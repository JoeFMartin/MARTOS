#include "abi.h"
#include "declared.h"

static uint8_t request_bytes[1 << 20]; // where requests to other modules are written
static uint8_t device_bytes[1 << 16];  // every device found so far, as a set of records
static struct builder devices = {.bytes = device_bytes, .capacity = sizeof device_bytes};

static const struct text default_account = {(const uint8_t *)"HOME", 4};

// What START is working from. Both lie in its request, so they last as long as it does.
static struct text bundle;
static struct text account;

// The names of the modules started so far.
constexpr uint64_t most_modules = 64;
constexpr uint64_t name_room = 32;
static uint8_t running[most_modules][name_room];
static uint64_t running_count;

static struct text running_name(uint64_t index) {
    uint64_t length = 0;
    while (length < name_room && running[index][length] != 0) {
        length++;
    }
    return (struct text){running[index], length};
}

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
        if (text_same(running_name(index), name)) {
            return true;
        }
    }
    return false;
}

// Starts a module from its built form, with the device memory it is granted. The
// core's answer says where that memory went. A module whose declaration says
// "account: default" runs for the account the system starts in; any other runs for
// the system account.
static struct text start_module(struct text name, struct text module, struct text memory,
                                struct text *answer) {
    struct builder request = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    bool for_user =
        text_same(record_part(set_find(module, TEXT("account")), 1, 0, 0), TEXT("default"));
    build_record(&request, TEXT("START"));
    build_field(&request, name);
    build_field(&request, for_user ? default_account : account);
    build_field(&request, memory);
    build_field(&request, record_part(set_find(module, TEXT("priority")), 1, 0, 0));
    build_record(&request, set_find(module, TEXT("CODE")));
    if (running_count == most_modules || name.length >= name_room) {
        return TEXT("Too many modules to keep track of.");
    }
    memcpy(running[running_count++], name.bytes, name.length);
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
// (fields 1 to 3 of DRIVE). The reply may hold the records of further devices found
// through this one; they join the others. With no module, the device is left alone
// (spec section 8, "Finding devices").
static struct text give(struct text device, struct text name, struct text module) {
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

static struct text drive(struct text device) {
    struct text name = {};
    struct text module = driver_of(record_part(device, 1, 0, 0), &name);
    return give(device, name, module);
}

// Reads a module's built form from the system account's CODE file.
static struct text load(struct text name, struct text *module) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    struct text code = {};
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("CODE"));
    build_field(&ask, name);
    struct text why = send(TEXT("STORAGE"), &ask, &answer);
    if (why.length == 0 && !set_next(&answer, &code)) {
        why = TEXT("There is no module of that name.");
    }
    *module = record_raw(code);
    return why;
}

// Says whether a list of words with spaces between them has this word.
static bool has_word(struct text list, struct text word) {
    for (uint64_t start = 0, at = 0; at <= list.length; at++) {
        if (at == list.length || list.bytes[at] == ' ') {
            if (text_same((struct text){list.bytes + start, at - start}, word)) {
                return true;
            }
            start = at + 1;
        }
    }
    return false;
}

// Gives a running module the values of its settings, from the system account's
// PARAMETERS file, by the request SETTINGS every module understands. It is posted,
// not called: the module may be busy with a request that needs the manager.
static void settle(struct text name) {
    static uint8_t settings_bytes[1 << 14];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder settings = {.bytes = settings_bytes, .capacity = sizeof settings_bytes};
    struct text all = {};
    struct text record = {};
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("PARAMETERS"));
    if (send(TEXT("STORAGE"), &ask, &all).length > 0) {
        return;
    }
    build_record(&settings, TEXT("SETTINGS"));
    while (set_next(&all, &record)) {
        struct text setting = record_part(record, 0, 0, 0);
        if (setting.length > name.length + 1 && setting.bytes[name.length] == '.' &&
            text_same((struct text){setting.bytes, name.length}, name)) {
            build_record(&settings, (struct text){setting.bytes + name.length + 1,
                                                  setting.length - name.length - 1});
            build_field(&settings, record_part(record, 1, 0, 0));
        }
    }
    module_post(name, built(&settings));
}

// Returns the module index's record of a module that is needed at start-up and
// drives this kind of device, or nothing.
static struct text disk_driver_of(struct text index, struct text kind) {
    struct text entry = {};
    while (set_next(&index, &entry)) {
        if (text_same(record_part(entry, 3, 0, 0), TEXT("yes")) &&
            has_word(record_part(entry, 6, 0, 0), kind)) {
            return entry;
        }
    }
    return (struct text){};
}

// With storage running, starts the modules the module index marks as needed at
// start-up (spec section 8, "Startup order"). First those that drive devices: each
// device one of them drives is given to it, taken from the bundle's driver if it had
// one, and the devices found through it get the same treatment in their turn. Then
// the rest, each of which is sent BEGIN if it has such an operation.
static struct text start_from_disk(void) {
    static uint8_t index_bytes[1 << 16];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text index = {};
    struct text entry = {};
    struct text module = {};
    struct text answer = {};
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("MODULES"));
    struct text why = send(TEXT("STORAGE"), &ask, &index);
    if (why.length > 0 || index.length > sizeof index_bytes) {
        return why.length > 0 ? why : TEXT("The module index is too big to read.");
    }
    memcpy(index_bytes, index.bytes, index.length);
    index.bytes = index_bytes;
    for (uint64_t at = 0; why.length == 0 && at < devices.length;) {
        struct text left = {devices.bytes + at, devices.length - at};
        struct text device = {};
        struct text old_name = {};
        set_next(&left, &device);
        at = devices.length - left.length;
        entry = disk_driver_of(index, record_part(device, 1, 0, 0));
        if (entry.length == 0) {
            continue;
        }
        driver_of(record_part(device, 1, 0, 0), &old_name);
        for (uint64_t place = 0; place < running_count; place++) {
            if (old_name.length > 0 && text_same(running_name(place), old_name)) {
                ask.length = 0;
                build_record(&ask, TEXT("STOP"));
                build_field(&ask, old_name);
                send(TEXT("CORE"), &ask, &answer);
                running[place][0] = 0;
            }
        }
        why = load(record_part(entry, 0, 0, 0), &module);
        why = why.length > 0 ? why : give(device, record_part(entry, 0, 0, 0), module);
    }
    for (struct text rest = index; why.length == 0 && set_next(&rest, &entry);) {
        struct text name = record_part(entry, 0, 0, 0);
        bool begins = false;
        if (!text_same(record_part(entry, 3, 0, 0), TEXT("yes")) || is_running(name) ||
            record_part(entry, 6, 0, 0).length > 0) {
            continue;
        }
        for (uint64_t value = 1; record_part(entry, 2, value, 0).length > 0; value++) {
            begins = begins || text_same(record_part(entry, 2, value, 1), TEXT("BEGIN"));
        }
        why = load(name, &module);
        why = why.length > 0 ? why : start_module(name, module, (struct text){}, &answer);
        if (why.length == 0) {
            settle(name);
        }
        if (why.length == 0 && begins) {
            // Posted, not called: to begin, the module may need others started, and
            // the manager must be free to start them.
            ask.length = 0;
            build_record(&ask, TEXT("BEGIN"));
            module_post(name, built(&ask));
        }
    }
    // Every module started before this one could read its settings gets them now.
    for (uint64_t place = 0; why.length == 0 && place < running_count; place++) {
        if (running[place][0] != 0 && !text_same(running_name(place), module_name) &&
            !text_same(running_name(place), TEXT("TERMINAL"))) {
            settle(running_name(place));
        }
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
    memcpy(running[running_count++], module_name.bytes, module_name.length);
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
    if (why.length == 0) {
        why = start_from_disk();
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

// WANT: the core's request when something calls a module that is not running. Field 1
// is the module's name. Its built form is the record of that name in the system
// account's CODE file.
void do_want(const struct request *request, struct builder *reply) {
    struct text name = record_part(request->record, 1, 0, 0);
    struct text module = {};
    struct text answer = {};
    account = request->account;
    struct text why = load(name, &module);
    if (why.length == 0) {
        why = start_module(name, module, (struct text){}, &answer);
    }
    if (why.length > 0) {
        reply_error(reply, why);
        return;
    }
    settle(name);
}

// ACT: the accounts module's request once it has checked that the terminal may enter
// an account. Field 1 is the module to move, field 2 the account it is to run for.
void do_act(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    if (!text_same(request->module, TEXT("ACCOUNTS"))) {
        reply_error(reply, TEXT("Only the accounts module may ask that."));
        return;
    }
    build_record(&ask, TEXT("ACCOUNT"));
    build_field(&ask, record_part(request->record, 1, 0, 0));
    build_field(&ask, record_part(request->record, 2, 0, 0));
    struct text why = send(TEXT("CORE"), &ask, &answer);
    if (why.length > 0) {
        reply_error(reply, why);
    }
}
