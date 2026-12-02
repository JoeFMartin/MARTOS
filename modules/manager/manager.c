// The manager (spec sections 4 and 8): it starts the system's modules, gives each
// device to the module that drives it, starts a module again when it fails, and
// serves the system files that show what is running and what devices there are. It is
// the one module the core knows by name, and the only one that may ask the core to
// start and stop modules.
#include "abi.h"
#include "declared.h"

static uint8_t request_bytes[1 << 20]; // where requests to other modules are written
static const struct text account = {(const uint8_t *)"SYSTEM", 6};

// The start-up bundle, kept so that a bundle module can be started again without the
// disk. It is a set of records, each the name of a system file and then a record of
// that file: of MODULES, a module's name and then a set, the lines of its declaration
// and its CODE; of PARAMETERS, a setting and its value, because bundle modules start
// before the parameters file can be read (spec section 8, "Startup order"). Its first
// record, BUNDLE, is about the bundle itself: how new it is, how many bytes follow
// and their hash, then where on the disk this copy and the other copy are kept and
// how many disk blocks each has room for.
static struct text bundle;
static bool recovery; // a recovery start: no module is given settings, so all have their defaults

// The names of the modules that are running.
constexpr uint64_t most_modules = 64;
constexpr uint64_t name_room = 32;
static uint8_t running[most_modules][name_room];

// Every device found so far: its record, laid out as the core's HANDOVER operation
// describes, and the module that drives it, if any.
constexpr uint64_t most_devices = 64;
static struct device {
    uint8_t record[1024];
    uint64_t length;
    uint8_t driver[name_room];
} devices[most_devices];
static uint64_t device_count;

// When each module last failed, to tell a module that fails once from one that
// cannot be kept running; and when it was last replaced, to tell a new version that
// fails from the start.
constexpr uint64_t most_remembered = 8;
static struct past {
    uint8_t name[name_room];
    uint64_t times[most_remembered];
    uint64_t count;
    uint64_t replaced; // 0 if never, or if its old version has been brought back since
} failures[most_modules];

static struct text name_of(const uint8_t *name) {
    uint64_t length = 0;
    while (length < name_room && name[length] != 0) {
        length++;
    }
    return (struct text){name, length};
}

static void name_set(uint8_t *name, struct text text) {
    memset(name, 0, name_room);
    memcpy(name, text.bytes, text.length < name_room ? text.length : name_room);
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

// Returns the place among the running modules of this name, or of a free place for
// an empty name; null if there is none.
static uint8_t *running_place(struct text name) {
    for (uint64_t index = 0; index < most_modules; index++) {
        if (text_same(name_of(running[index]), name)) {
            return running[index];
        }
    }
    return nullptr;
}

// Says whether a module's declaration has a line with this key that has this word.
static bool declares(struct text module, struct text key, struct text word) {
    struct text line = {};
    while (set_next(&module, &line)) {
        for (uint64_t field = 1; text_same(record_part(line, 0, 0, 0), key); field++) {
            if (record_part(line, field, 0, 0).length == 0) {
                break;
            }
            if (text_same(record_part(line, field, 0, 0), word)) {
                return true;
            }
        }
    }
    return false;
}

// Returns a module of the bundle in its built form: the one of this name, or with no
// name the one that drives this kind of device, whose name is then reported.
static struct text bundled(struct text *name, struct text kind) {
    struct text rest = bundle;
    struct text entry = {};
    while (set_next(&rest, &entry)) {
        struct text module = record_raw(record_raw(entry));
        if (!text_same(record_part(entry, 0, 0, 0), TEXT("MODULES"))) {
            continue;
        }
        if (name->length > 0 ? text_same(record_part(entry, 1, 0, 0), *name)
                             : declares(module, TEXT("drives"), kind)) {
            *name = record_part(entry, 1, 0, 0);
            return module;
        }
    }
    return (struct text){};
}

// A module whose declaration says "lifetime: per-run" gets a copy for each call to
// it (spec section 6, "How long a module runs"). A copy runs for the caller's account
// and is named after the module, with # and a number of its own; it ends itself when
// its work is done, and is not started again if it fails.
static struct text copy_for; // the account the module being started is a copy for; else nothing
static uint64_t copies_made;
static struct text last_copy;  // the name of the copy made last
static struct text copy_known; // the module the one being started is a new version of; else nothing
static bool copy_held;         // the copy to make is held until it has been told its settings
static bool settle_by_call;    // the settings are told by a call, which reaches a copy that is held
static bool copy_standing;     // the copy to make is the standing one of a module its account owns
static bool disk_ready;        // the system's files can be read: storage and its disk are running

// Starts a module from its built form, with the device memory it is granted. The
// core's answer says where that memory went. A module whose declaration says
// "account: default" runs for the account the system starts in, which the parameter
// ACCOUNT names; any other runs for the system account.
static struct text start_module(struct text name, struct text module, struct text memory,
                                struct text *answer) {
    static uint8_t copy_name[2 * name_room + 24];
    struct builder named = {.bytes = copy_name, .capacity = sizeof copy_name};
    struct builder request = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    uint8_t *place = running_place((struct text){});
    struct text made_for = copy_for;
    struct text copy_of = {};
    bool standing = copy_standing;
    struct text known = copy_known;
    bool held = copy_held;
    copy_for = (struct text){};
    copy_known = (struct text){};
    copy_held = false;
    copy_standing = false;
    if (made_for.length > 0) {
        // A copy for one call is the module's name, # and a number; the one running
        // copy of a module an account owns is the module's name, @ and the account's.
        build_record(&named, name);
        if (standing) {
            build_part(&named, '@', made_for);
        } else {
            build_number(&named, '#', ++copies_made);
        }
        copy_of = name;
        name = (struct text){copy_name + 4, named.length - 4};
        last_copy = name;
    }
    // The most memory it may have: its setting, if the parameters file can be read
    // yet, and else the default its declaration gives.
    static uint8_t limit[24];
    uint64_t limit_length = 0;
    for (struct text rest = module, line = {}; set_next(&rest, &line);) {
        struct text most = record_part(line, 5, 0, 0);
        if (text_same(record_part(line, 0, 0, 0), TEXT("parameter")) &&
            text_same(record_part(line, 1, 0, 0), TEXT("MEMORY")) && most.length <= sizeof limit) {
            memcpy(limit, most.bytes, most.length);
            limit_length = most.length;
        }
    }
    if (disk_ready) {
        struct text setting = {};
        struct text settings = {};
        build_record(&request, TEXT("READ"));
        build_field(&request, TEXT("PARAMETERS"));
        build_field(&request, copy_of.length > 0 ? copy_of : name);
        build_text(&request, TEXT(".MEMORY"));
        if (send(TEXT("STORAGE"), &request, &settings).length == 0 &&
            set_next(&settings, &setting) && record_part(setting, 1, 0, 0).length <= sizeof limit) {
            limit_length = record_part(setting, 1, 0, 0).length;
            memcpy(limit, record_part(setting, 1, 0, 0).bytes, limit_length);
        }
        request.length = 0;
    }
    build_record(&request, TEXT("START"));
    build_field(&request, name);
    build_field(&request, made_for.length > 0                                  ? made_for
                          : declares(module, TEXT("account"), TEXT("default")) ? parameter_account
                                                                               : account);
    build_field(&request, memory);
    build_field(&request, record_part(set_find(module, TEXT("priority")), 1, 0, 0));
    build_field(&request, copy_of);
    build_field(&request, (struct text){limit, limit_length});
    // A system module whose declaration says "stays: yes" is never moved to disk.
    build_field(&request, declares(module, TEXT("stays"), TEXT("yes")) && made_for.length == 0
                              ? TEXT("STAYS")
                              : (struct text){});
    build_field(&request, known);
    build_field(&request, held ? TEXT("HELD") : (struct text){});
    build_record(&request, set_find(module, TEXT("CODE")));
    if (place == nullptr || name.length >= name_room) {
        return TEXT("Too many modules to keep track of.");
    }
    struct text why = send(TEXT("CORE"), &request, answer);
    if (why.length == 0) {
        // Its settings as the bundle has them, if the bundle has any for it.
        static uint8_t settings_bytes[1 << 12];
        struct builder settings = {.bytes = settings_bytes, .capacity = sizeof settings_bytes};
        struct text entry = {};
        if (copy_of.length == 0) {
            name_set(place, name); // a copy made for one call is the core's to keep track of
        }
        build_record(&settings, TEXT("SETTINGS"));
        uint64_t none = settings.length;
        for (struct text rest = bundle; !recovery && set_next(&rest, &entry);) {
            struct text setting = record_part(entry, 1, 0, 0);
            if (text_same(record_part(entry, 0, 0, 0), TEXT("PARAMETERS")) &&
                setting.length > name.length + 1 && setting.bytes[name.length] == '.' &&
                text_same((struct text){setting.bytes, name.length}, name)) {
                build_record(&settings, (struct text){setting.bytes + name.length + 1,
                                                      setting.length - name.length - 1});
                build_field(&settings, record_part(entry, 2, 0, 0));
            }
        }
        if (settings.length > none) {
            module_post(name, built(&settings));
        }
    }
    return why;
}

// Gives a device to a module to drive: starts the module if need be, grants it the
// Keeps the record of a device found. One found again has been made ready afresh, so
// whatever drives it must be told to drive it again: it is left without a driver for
// adopt to see to.
static struct text device_keep(struct text found) {
    struct device *place = devices;
    while (place < devices + device_count &&
           !text_same(record_part((struct text){place->record, place->length}, 0, 0, 0),
                      record_part(found, 0, 0, 0))) {
        place++;
    }
    if (place == devices + most_devices || found.length > sizeof devices[0].record) {
        return TEXT("Too many devices to keep track of.");
    }
    memcpy(place->record, found.bytes, found.length);
    place->length = found.length;
    place->driver[0] = 0;
    device_count += place == devices + device_count ? 1 : 0;
    return (struct text){};
}

// device's memory and tells it to drive, passing on what the core said: where the
// memory went and what the device must be told so its signals arrive (fields 1 to 3
// of DRIVE). The reply may hold the records of further devices found through this
// one; they join the others (spec section 8, "Finding devices").
static struct text give(struct device *device, struct text name, struct text module) {
    struct text record = {device->record, device->length};
    struct text memory = record_part(record, 3, 0, 0);
    struct builder request = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    struct text found = {};
    struct text why = {};
    if (running_place(name) == nullptr) {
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
        build_record(&request, record);
        why = send(name, &request, &answer);
    }
    if (why.length == 0) {
        name_set(device->driver, name);
    }
    while (why.length == 0 && set_next(&answer, &found)) {
        why = device_keep(found);
    }
    return why;
}

// Reads a module's built form from the CODE file, or OLDCODE, of the account named,
// or of the account the manager is acting for, into memory of the manager's own, where
// it stays until the next is read.
static struct text stored_of(struct text owner, struct text file, struct text name,
                             struct text *module) {
    static uint8_t bytes[1 << 20];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    struct text code = {};
    build_record(&ask, TEXT("READ"));
    build_field(&ask, file);
    build_part(&ask, owner.length > 0 ? value_mark : 0, owner);
    build_field(&ask, name);
    struct text why = send(TEXT("STORAGE"), &ask, &answer);
    if (why.length == 0 && (!set_next(&answer, &code) || code.length > sizeof bytes)) {
        why = TEXT("There is no module of that name.");
    }
    if (why.length == 0) {
        memcpy(bytes, code.bytes, code.length);
        *module = record_raw((struct text){bytes, code.length});
    }
    return why;
}

static struct text stored(struct text file, struct text name, struct text *module) {
    return stored_of((struct text){}, file, name, module);
}

// Reads a module's built form: from the bundle if it is there, else from CODE.
static struct text load(struct text name, struct text *module) {
    *module = bundled(&name, (struct text){});
    return module->length > 0 ? (struct text){} : stored(TEXT("CODE"), name, module);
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
// not called: the module may be busy with a request that needs the manager. A copy
// made for one call is given the settings of the module it is a copy of.
static struct text settings_of; // the account whose PARAMETERS file is read; else the system's

static void settle_as(struct text name, struct text to, bool tell) {
    static uint8_t settings_bytes[1 << 14];
    static const struct text core_side[] = {{(const uint8_t *)"PRIORITY", 8},
                                            {(const uint8_t *)"MEMORY", 6}};
    static uint8_t core_values[2][32];
    uint64_t core_lengths[2] = {};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder settings = {.bytes = settings_bytes, .capacity = sizeof settings_bytes};
    struct text all = {};
    struct text record = {};
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("PARAMETERS"));
    build_part(&ask, settings_of.length > 0 ? value_mark : 0, settings_of);
    settings_of = (struct text){};
    if (recovery || send(TEXT("STORAGE"), &ask, &all).length > 0) {
        return;
    }
    build_record(&settings, TEXT("SETTINGS"));
    while (set_next(&all, &record)) {
        struct text setting = record_part(record, 0, 0, 0);
        if (setting.length > name.length + 1 && setting.bytes[name.length] == '.' &&
            text_same((struct text){setting.bytes, name.length}, name)) {
            struct text short_name = {setting.bytes + name.length + 1,
                                      setting.length - name.length - 1};
            struct text value = record_part(record, 1, 0, 0);
            build_record(&settings, short_name);
            build_field(&settings, value);
            for (uint64_t index = 0; index < 2; index++) {
                if (text_same(short_name, core_side[index]) &&
                    value.length <= sizeof core_values[0]) {
                    memcpy(core_values[index], value.bytes, value.length);
                    core_lengths[index] = value.length;
                }
            }
        }
    }
    if (tell && settle_by_call) {
        send(to, &settings, &all);
    } else if (tell) {
        module_post(to, built(&settings));
    }
    settle_by_call = false;
    // Two settings are the core's to act on: the module's priority level and the
    // most memory it may have (spec section 6).
    for (uint64_t index = 0; index < 2; index++) {
        if (core_lengths[index] > 0) {
            ask.length = 0;
            build_record(&ask, index == 0 ? TEXT("LEVEL") : TEXT("LIMIT"));
            build_field(&ask, to);
            build_field(&ask, (struct text){core_values[index], core_lengths[index]});
            send(TEXT("CORE"), &ask, &all);
        }
    }
}

static void settle(struct text name) { settle_as(name, name, true); }

// Starts a module that drives no device, gives it its settings, and sends it BEGIN
// if it has such an operation. BEGIN is posted, not called: to begin, the module may
// need others started, and the manager must be free to start them.
static struct text start_plain(struct text name, struct text module) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    bool begins = declares(module, TEXT("operation"), TEXT("BEGIN"));
    struct text why = start_module(name, module, (struct text){}, &answer);
    if (why.length == 0) {
        settle(name);
        if (begins) {
            build_record(&ask, TEXT("BEGIN"));
            module_post(name, built(&ask));
        }
    }
    return why;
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

// Reads the module index into memory of the manager's own.
static struct text index_read(struct text *index) {
    static uint8_t index_bytes[1 << 16];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("MODULES"));
    struct text why = send(TEXT("STORAGE"), &ask, index);
    if (why.length > 0 || index->length > sizeof index_bytes) {
        return why.length > 0 ? why : TEXT("The module index is too big to read.");
    }
    memcpy(index_bytes, index->bytes, index->length);
    index->bytes = index_bytes;
    return why;
}

static bool keeps_failing(struct text name, bool failed_now);

// Gives each device that has no driver to the module that drives its kind, if there
// is one that has not been left stopped: the bundle's, or else one the module index
// marks as needed at start-up. More devices may be found as that goes on.
static struct text adopt(void) {
    struct text index = {};
    struct text why = index_read(&index);
    for (uint64_t at = 0; why.length == 0 && at < device_count; at++) {
        struct device *device = &devices[at];
        struct text kind = record_part((struct text){device->record, device->length}, 1, 0, 0);
        struct text name = {};
        struct text module = bundled(&name, kind);
        if (device->driver[0] != 0) {
            continue;
        }
        if (module.length == 0 || keeps_failing(name, false)) {
            name = record_part(disk_driver_of(index, kind), 0, 0, 0);
            module = (struct text){};
            why = name.length > 0 && !keeps_failing(name, false) ? load(name, &module) : why;
        }
        if (why.length == 0 && module.length > 0) {
            why = give(device, name, module);
        }
    }
    return why;
}

// With storage running, starts the modules the module index marks as needed at
// start-up (spec section 8, "Startup order"). First those that drive devices: each
// device one of them drives is given to it, taken from the bundle's driver if it had
// one, and the devices found through it get the same treatment in their turn. Then
// the rest.
static struct text start_from_disk(void) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text index = {};
    struct text entry = {};
    struct text module = {};
    struct text answer = {};
    disk_ready = true;
    struct text why = index_read(&index);
    for (uint64_t at = 0; why.length == 0 && at < device_count; at++) {
        struct device *device = &devices[at];
        struct text kind = record_part((struct text){device->record, device->length}, 1, 0, 0);
        entry = disk_driver_of(index, kind);
        if (entry.length == 0) {
            continue;
        }
        uint8_t *old = running_place(name_of(device->driver));
        if (device->driver[0] != 0 && old != nullptr) {
            ask.length = 0;
            build_record(&ask, TEXT("STOP"));
            build_field(&ask, name_of(device->driver));
            send(TEXT("CORE"), &ask, &answer);
            old[0] = 0;
        }
        why = load(record_part(entry, 0, 0, 0), &module);
        why = why.length > 0 ? why : give(device, record_part(entry, 0, 0, 0), module);
    }
    // Every module started before its settings could be read gets them now, and so
    // does the core: before the modules that drive nothing are started, which may ask
    // things of those at once, and are to find them as they were set.
    for (uint64_t place = 0; why.length == 0 && place < most_modules; place++) {
        if (running[place][0] != 0) {
            settle(name_of(running[place]));
        }
    }
    settle(TEXT("CORE"));
    for (struct text rest = index; why.length == 0 && set_next(&rest, &entry);) {
        struct text name = record_part(entry, 0, 0, 0);
        if (text_same(record_part(entry, 3, 0, 0), TEXT("yes")) && running_place(name) == nullptr &&
            record_part(entry, 6, 0, 0).length == 0) {
            why = load(name, &module);
            why = why.length > 0 ? why : start_plain(name, module);
        }
    }
    return why;
}

// Asks the core for a record of every running copy (see its TASKS operation).
static struct text tasks(void) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    build_record(&ask, TEXT("TASKS"));
    send(TEXT("CORE"), &ask, &answer);
    return answer;
}

constexpr uint64_t bundle_block = 512; // the disk's blocks, as the bundle's place is given

// START: the core's request at start-up. Its records are the bundle. Starts every
// bundle module that drives no device, then gives each device to its driver,
// beginning with those the boot loader handed over, then starts what is on disk.
// With AGAIN in field 1 the manager itself is being started again after failing:
// the system is running, and the manager only finds out what is.
void do_start(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    struct text entry = {};
    // The bundle is copied to memory with room for the largest it may become.
    uint64_t room = text_number(record_part(set_find(request->records, TEXT("BUNDLE")), 6, 0, 0)) *
                    bundle_block;
    build_record(&ask, TEXT("MEMORY"));
    build_number(&ask, field_mark, room > request->records.length ? room : request->records.length);
    struct text why = send(TEXT("CORE"), &ask, &answer);
    if (why.length > 0) {
        reply_error(reply, why);
        return;
    }
    uint64_t at = text_number(record_part(set_find(answer, TEXT("AT")), 1, 0, 0));
    memcpy((void *)at, request->records.bytes, request->records.length);
    bundle = (struct text){(const uint8_t *)at, request->records.length};
    recovery = text_same(record_part(request->record, 2, 0, 0), TEXT("RECOVERY"));
    if (text_same(record_part(request->record, 1, 0, 0), TEXT("AGAIN"))) {
        disk_ready = true;
        for (struct text rest = tasks(); set_next(&rest, &entry);) {
            uint8_t *place = running_place((struct text){});
            if (place != nullptr && running_place(record_part(entry, 1, 0, 0)) == nullptr) {
                name_set(place, record_part(entry, 1, 0, 0));
            }
        }
        return;
    }
    name_set(running[0], module_name);
    ask.length = 0;
    build_record(&ask, TEXT("HANDOVER"));
    why = send(TEXT("CORE"), &ask, &answer);
    while (why.length == 0 && device_count < most_devices && set_next(&answer, &entry)) {
        memcpy(devices[device_count].record, entry.bytes, entry.length);
        devices[device_count++].length = entry.length;
    }
    for (struct text rest = bundle; why.length == 0 && set_next(&rest, &entry);) {
        struct text name = record_part(entry, 1, 0, 0);
        struct text module = record_raw(record_raw(entry));
        if (text_same(record_part(entry, 0, 0, 0), TEXT("MODULES")) &&
            running_place(name) == nullptr && set_find(module, TEXT("drives")).length == 0) {
            why = start_module(name, module, (struct text){}, &answer);
        }
    }
    // More devices are found as drivers are given theirs, so the count grows. Before
    // the first device on the bus is given to a driver, devices must be confined (spec
    // section 4): the core turns that on when the finder has found the hardware for
    // it. If the machine has none, the system goes no further, unless the core's
    // setting UNCONFINED, which the bundle holds, says YES: then it says so, as a
    // critical alert, at every start-up (spec section 8, "When device confinement is
    // missing").
    bool confined = false;
    bool unconfined = false;
    for (uint64_t index = 0; why.length == 0 && index < device_count; index++) {
        struct device *device = &devices[index];
        struct text record = {device->record, device->length};
        struct text name = {};
        struct text module = bundled(&name, record_part(record, 1, 0, 0));
        if (text_same(record_part(record, 1, 0, 0), TEXT("CONFINER"))) {
            ask.length = 0;
            build_record(&ask, TEXT("CONFINE"));
            build_field(&ask, record_part(record, 3, 1, 1));
            confined = send(TEXT("CORE"), &ask, &answer).length == 0;
            name_set(device->driver, confined ? TEXT("CORE") : (struct text){});
        }
        bool on_bus = record.length > 4 && text_same((struct text){record.bytes, 4}, TEXT("PCI."));
        if (on_bus && !confined) {
            bool allowed = false;
            for (struct text rest = bundle; set_next(&rest, &entry);) {
                allowed =
                    allowed || (text_same(record_part(entry, 0, 0, 0), TEXT("PARAMETERS")) &&
                                text_same(record_part(entry, 1, 0, 0), TEXT("CORE.UNCONFINED")) &&
                                text_same(record_part(entry, 2, 0, 0), TEXT("YES")));
            }
            if (!allowed) {
                why = TEXT("This machine does not confine devices to their drivers' memory. In "
                           "QEMU, add: -device intel-iommu. To start without, set "
                           "CORE.UNCONFINED to YES.");
                break;
            }
            confined = unconfined = true; // to be said once the system is up
        }
        if (module.length > 0) {
            why = give(device, name, module);
        }
    }
    if (why.length == 0) {
        why = start_from_disk();
    }
    // A bundle module that has the operation BEGIN gets it now that the disk is there.
    for (struct text rest = bundle; why.length == 0 && set_next(&rest, &entry);) {
        if (text_same(record_part(entry, 0, 0, 0), TEXT("MODULES")) &&
            declares(record_raw(record_raw(entry)), TEXT("operation"), TEXT("BEGIN"))) {
            ask.length = 0;
            build_record(&ask, TEXT("BEGIN"));
            module_post(record_part(entry, 1, 0, 0), built(&ask));
        }
    }
    if (why.length == 0 && unconfined) {
        event(event_unconfined,
              TEXT("devices are not confined to their drivers' memory on this machine"));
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

// Returns the time, in hundredths of a second since the system started.
static uint64_t now(void) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    build_record(&ask, TEXT("TIME"));
    send(TEXT("CORE"), &ask, &answer);
    return text_number(record_part(set_find(answer, TEXT("TIME")), 1, 0, 0));
}

// Returns what is remembered of a module's past.
static struct past *past_of(struct text name) {
    uint64_t entry = 0;
    while (entry < most_modules - 1 && failures[entry].name[0] != 0 &&
           !text_same(name_of(failures[entry].name), name)) {
        entry++;
    }
    name_set(failures[entry].name, name);
    return &failures[entry];
}

// Says whether a module has failed as often as the parameter RESTARTS allows within
// the number of seconds the parameter PERIOD gives, counting a failure now if told
// of one. Such a module is left stopped (spec section 4, "When a module fails").
static bool keeps_failing(struct text name, bool failed_now) {
    struct past *past = past_of(name);
    uint64_t time = now();
    uint64_t recent = 0;
    for (uint64_t index = 0; index < past->count; index++) {
        if (time - past->times[index] < parameter_period * 100) {
            past->times[recent++] = past->times[index];
        }
    }
    past->count = recent;
    if (recent >= parameter_restarts || recent == most_remembered) {
        return true;
    }
    if (failed_now) {
        past->times[past->count++] = time;
    }
    return false;
}

// A start that was put off because memory was short (spec section 6, "Moving memory
// to disk": more can run than fits in memory). The keeper is making room; the
// manager tries again on a timer, and the callers wait meanwhile.
static uint8_t put_off[2][name_room]; // the module, and the account its caller acts for
static uint64_t put_off_tries;
static uint64_t closing_until; // when programs told to close are stopped; 0 if none are closing

// Asks the core for a tick every so often, while a start is put off or a shutdown
// waits; or for no more.
static void tick(bool on) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    build_record(&ask, TEXT("TIMER"));
    build_number(&ask, field_mark, on ? 25 : 0);
    build_field(&ask, TEXT("EVERY"));
    send(TEXT("CORE"), &ask, &answer);
}

// Starts a module something has called: the system's, or one of the caller's
// account's own, as a standing module or as a copy for the one call.
static void hold(struct text name, bool on);

static struct text start_wanted(struct text name, struct text for_account) {
    struct text module = {};
    struct text answer = {};
    struct text why = keeps_failing(name, false)
                          ? TEXT("That module keeps failing and has been left stopped.")
                          : load(name, &module);
    // A module the system has not may be the caller's account's own (spec section 6,
    // "Modules owned by an account"): then it runs for that account, whatever it is.
    bool owned = why.length > 0 && !text_same(for_account, account) &&
                 stored_of(for_account, TEXT("CODE"), name, &module).length == 0;
    why = owned ? (struct text){} : why;
    if (why.length == 0 && (owned || declares(module, TEXT("lifetime"), TEXT("per-run")))) {
        copy_for = for_account;
        copy_standing = !declares(module, TEXT("lifetime"), TEXT("per-run"));
        bool begins = copy_standing && declares(module, TEXT("operation"), TEXT("BEGIN"));
        // The copy is held until it has been told its settings: else the call it was
        // made for, which is waiting, would reach it first and find the defaults.
        copy_held = true;
        why = start_module(name, module, (struct text){}, &answer);
        if (why.length == 0) {
            settings_of = owned ? for_account : (struct text){};
            settle_by_call = true;
            settle_as(name, last_copy, true);
            hold(last_copy, false);
            if (begins) {
                struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
                build_record(&ask, TEXT("BEGIN"));
                module_post(last_copy, built(&ask));
            }
        }
    } else if (why.length == 0) {
        why = start_plain(name, module);
    }
    return why;
}

// WANT: the core's request when something calls a module that is not running. Field 1
// is the module's name and field 2 the account the caller is acting for, which a copy
// made for the call runs for. If there is not the memory just now, the reply is WAIT:
// the start is put off, and tried again as the keeper makes room.
void do_want(const struct request *request, struct builder *reply) {
    static uint8_t names[2][name_room];
    name_set(names[0], record_part(request->record, 1, 0, 0));
    name_set(names[1], record_part(request->record, 2, 0, 0));
    struct text why = start_wanted(name_of(names[0]), name_of(names[1]));
    if (text_same(why, TEXT("There is not enough free memory just now.")) && put_off[0][0] == 0) {
        memcpy(put_off, names, sizeof put_off);
        put_off_tries = 0;
        tick(true);
        build_record(reply, TEXT("WAIT"));
    } else if (why.length > 0) {
        reply_error(reply, why);
    }
}

// Tells the display module that a module or a copy is no more, so that it closes the
// windows that were its.
static void gone(struct text name) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    build_record(&ask, TEXT("GONE"));
    build_field(&ask, name);
    module_post(TEXT("DISPLAY"), built(&ask));
}

// Says whether a name is that of a copy made for one call, which has a #; or with
// owned, of the running copy of a module an account owns, which has an @.
static bool is_copy_of(struct text name, uint8_t mark) {
    for (uint64_t at = 0; at < name.length; at++) {
        if (name.bytes[at] == mark) {
            return true;
        }
    }
    return false;
}

static bool is_copy(struct text name) { return is_copy_of(name, '#'); }

// ENDED: the core's request when a copy has ended itself, its work done. Field 1 is
// its name.
void do_ended(const struct request *request, struct builder *reply) {
    (void)reply;
    gone(record_part(request->record, 1, 0, 0));
}

// Starts a module that is not running, fresh, with the devices it drove.
static struct text restart(struct text name) {
    struct text module = {};
    struct text why = load(name, &module);
    bool drove = false;
    for (uint64_t index = 0; why.length == 0 && index < device_count; index++) {
        if (text_same(name_of(devices[index].driver), name)) {
            devices[index].driver[0] = 0;
            why = give(&devices[index], name, module);
            drove = true;
        }
    }
    if (drove && why.length == 0) {
        settle(name);
        adopt(); // the devices found again through the ones it drives
    } else if (!drove && why.length == 0) {
        why = start_plain(name, module);
    }
    return why;
}

// Writes a module's name, a colon and something about it, as the detail of an event.
static struct text about(struct text name, struct text what) {
    static uint8_t bytes[300];
    struct builder detail = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&detail, name);
    build_text(&detail, TEXT(": "));
    build_text(&detail, what);
    return (struct text){bytes + 4, detail.length - 4};
}

static struct text install(struct text name, struct text module, uint64_t *old_size);

// Puts a module's old code back in place of its new: the records only.
static struct text back(struct text name) {
    struct text module = {};
    uint64_t size = 0;
    struct text why = stored(TEXT("OLDCODE"), name, &module);
    return why.length > 0 ? why : install(name, module, &size);
}

// FAILED: the core's request when it has stopped a module that failed. Field 1 is the
// module's name. The module is started again, fresh, with the devices it drove,
// unless it keeps failing: then it is left stopped. One that fails soon after it was
// replaced, within the seconds the parameter ROLLBACK gives, gets its old code back.
void do_failed(const struct request *request, struct builder *reply) {
    static uint8_t kept[name_room];
    (void)reply;
    name_set(kept, record_part(request->record, 1, 0, 0));
    struct text name = name_of(kept);
    gone(name);
    if (is_copy(name) || is_copy_of(name, '@')) {
        // A copy made for one call stays stopped (spec section 6); a module an
        // account owns is started again when the account next calls it.
        event(event_copyfailed, name);
        return;
    }
    struct past *past = past_of(name);
    uint8_t *place = running_place(name);
    if (place != nullptr) {
        place[0] = 0;
    }
    if (past->replaced != 0 && now() - past->replaced < parameter_rollback * 100) {
        past->replaced = 0;
        if (back(name).length == 0) {
            event(event_rolledback,
                  about(name, TEXT("its new version failed, so the old one is back")));
        }
    }
    struct text why = keeps_failing(name, true) ? TEXT("it keeps failing") : restart(name);
    if (why.length == 0) {
        event(event_restarted, name);
    } else {
        // What it drove goes to whatever else can drive it. That is how the text-only
        // display module takes the screen if the display module is left stopped, so
        // that an alert can always be shown (spec section 7, "Critical alerts").
        static uint8_t why_bytes[200];
        why.length = why.length < sizeof why_bytes ? why.length : sizeof why_bytes;
        memcpy(why_bytes, why.bytes, why.length);
        for (uint64_t index = 0; index < device_count; index++) {
            if (text_same(name_of(devices[index].driver), name)) {
                devices[index].driver[0] = 0;
            }
        }
        adopt();
        event(event_stopped, about(name, (struct text){why_bytes, why.length}));
    }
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

// Installing (spec section 9, "Module declarations"). A module's built form is a set:
// the lines of its declaration, each a record of the line's key and then its words,
// and its code, the raw record CODE. Installing a module is one write of its built
// form to the system account's CODE file, which the manager serves. From the
// declaration the manager makes the module's record in the module index, MODULES,
// and its parameters' records in PARAMETERS; the code that was there before is kept
// in OLDCODE.

// Adds to a record what a module's declaration says under one key: the words of each
// such line, with the marks given between words and between lines.
static void build_said(struct builder *to, struct text module, struct text key, uint8_t lines,
                       uint8_t words) {
    struct text line = {};
    for (bool first = true; set_next(&module, &line);) {
        for (uint64_t word = 1; text_same(record_part(line, 0, 0, 0), key); word++) {
            if (record_part(line, word, 0, 0).length == 0) {
                first = false;
                break;
            }
            if (word > 1 || !first) {
                build_text(to, (struct text){word > 1 ? &words : &lines, 1});
            }
            build_text(to, record_part(line, word, 0, 0));
        }
    }
}

// Begins a request to the storage engine that writes records for good: no old
// values are kept, for the way back from a new module is OLDCODE.
static void write_begin(struct builder *ask, struct text file) {
    ask->length = 0;
    build_record(ask, TEXT("WRITE"));
    build_field(ask, file);
    build_field(ask, (struct text){});
    build_field(ask, TEXT("NONE"));
}

// Writes a module's parameters' records: for each its value, its default, its type,
// its least and most, and LIVE or LOAD. A value set before is kept if keep says so
// and the parameter is still of the same type. Parameters the module no longer
// declares are removed.
static struct text install_settings(struct text name, struct text module, bool keep) {
    static uint8_t had_bytes[1 << 16];
    static uint8_t gone_bytes[1 << 12];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder gone = {.bytes = gone_bytes, .capacity = sizeof gone_bytes};
    struct text had = {};
    struct text line = {};
    struct text record = {};
    struct text answer = {};
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("PARAMETERS"));
    struct text why = send(TEXT("STORAGE"), &ask, &had);
    if (why.length > 0 || had.length > sizeof had_bytes) {
        return why.length > 0 ? why : TEXT("There are too many parameters to read.");
    }
    memcpy(had_bytes, had.bytes, had.length);
    had.bytes = had_bytes;
    write_begin(&ask, TEXT("PARAMETERS"));
    for (struct text rest = module; set_next(&rest, &line);) {
        struct text old = {};
        if (!text_same(record_part(line, 0, 0, 0), TEXT("parameter"))) {
            continue;
        }
        build_record(&ask, name);
        build_part(&ask, '.', record_part(line, 1, 0, 0));
        uint64_t start = ask.length - name.length - 1 - record_part(line, 1, 0, 0).length;
        for (struct text all = had; old.length == 0 && set_next(&all, &record);) {
            if (text_same(record_part(record, 0, 0, 0),
                          (struct text){ask.bytes + start, ask.length - start}) &&
                text_same(record_part(record, 3, 0, 0), record_part(line, 2, 0, 0)) && keep) {
                old = record_part(record, 1, 0, 0);
            }
        }
        build_field(&ask, old.length > 0 ? old : record_part(line, 5, 0, 0));
        build_field(&ask, record_part(line, 5, 0, 0));
        build_field(&ask, record_part(line, 2, 0, 0));
        for (uint64_t limit = 3; limit <= 4; limit++) {
            struct text bound = record_part(line, limit, 0, 0);
            build_field(&ask, text_same(bound, TEXT("-")) ? (struct text){} : bound);
        }
        build_field(&ask, text_same(record_part(line, 6, 0, 0), TEXT("load")) ? TEXT("LOAD")
                                                                              : TEXT("LIVE"));
    }
    // What the module had and no longer declares goes.
    build_record(&gone, TEXT("DELETE"));
    build_field(&gone, TEXT("PARAMETERS"));
    build_field(&gone, (struct text){});
    uint64_t empty = gone.length;
    for (struct text all = had; set_next(&all, &record);) {
        struct text setting = record_part(record, 0, 0, 0);
        struct text declared = {};
        if (setting.length <= name.length || setting.bytes[name.length] != '.' ||
            !text_same((struct text){setting.bytes, name.length}, name)) {
            continue;
        }
        for (struct text rest = module; declared.length == 0 && set_next(&rest, &line);) {
            if (text_same(record_part(line, 0, 0, 0), TEXT("parameter")) &&
                text_same(record_part(line, 1, 0, 0),
                          (struct text){setting.bytes + name.length + 1,
                                        setting.length - name.length - 1})) {
                declared = line;
            }
        }
        if (declared.length == 0) {
            build_part(&gone, gone.length > empty ? value_mark : 0, setting);
        }
    }
    why = send(TEXT("STORAGE"), &ask, &answer);
    if (why.length == 0 && gone.length > empty) {
        build_field(&gone, (struct text){});
        build_field(&gone, TEXT("NONE"));
        why = send(TEXT("STORAGE"), &gone, &answer);
    }
    return why;
}

// The words a module's declaration gives verbs for that were already in use, a space
// between them: what the reply to the write that installed it says.
static uint8_t taken_bytes[256];
static struct builder taken_words = {.bytes = taken_bytes, .capacity = sizeof taken_bytes};

// Gives the vocabulary the verbs a module's declaration names (spec section 11, "Verbs
// in the declaration"): each line is a word and the operation it runs. A word that
// the account's vocabulary or the system's already has for something else is left as
// it is, and added to taken_words.
static struct text install_verbs(struct text name, struct text module) {
    static uint8_t write_bytes[1 << 12];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder write = {.bytes = write_bytes, .capacity = sizeof write_bytes};
    struct text line = {};
    struct text answer = {};
    write_begin(&write, TEXT("VOCABULARY"));
    uint64_t empty = write.length;
    while (set_next(&module, &line)) {
        struct text word = record_part(line, 1, 0, 0);
        struct text had = {};
        if (!text_same(record_part(line, 0, 0, 0), TEXT("verb"))) {
            continue;
        }
        for (int layer = 0; layer < 2 && had.length == 0; layer++) {
            ask.length = 0;
            build_record(&ask, TEXT("READ"));
            build_field(&ask, TEXT("VOCABULARY"));
            build_part(&ask, layer == 1 ? value_mark : 0, layer == 1 ? account : (struct text){});
            build_field(&ask, word);
            if (send(TEXT("STORAGE"), &ask, &answer).length == 0) {
                set_next(&answer, &had);
            }
        }
        if (had.length == 0) {
            build_record(&write, word);
            build_field(&write, TEXT("VERB"));
            build_field(&write, name);
            build_field(&write, record_part(line, 2, 0, 0));
        } else if (!text_same(record_part(had, 1, 0, 0), TEXT("VERB")) ||
                   !text_same(record_part(had, 2, 0, 0), name) ||
                   !text_same(record_part(had, 3, 0, 0), record_part(line, 2, 0, 0))) {
            if (taken_words.length == 0) {
                build_record(&taken_words, word);
            } else {
                build_part(&taken_words, ' ', word);
            }
        }
    }
    return write.length > empty ? send(TEXT("STORAGE"), &write, &answer) : (struct text){};
}

// Installs a module from its built form: writes its records and keeps its old code.
// Reports the size of the code that was there before, or 0.
static struct text install(struct text name, struct text module, uint64_t *old_size) {
    static const struct {
        struct text key;
        uint8_t lines, words;
    } said[] = {
        {{(const uint8_t *)"job", 3}, ' ', ' '},
        {{(const uint8_t *)"operation", 9}, value_mark, subvalue_mark},
        {{(const uint8_t *)"startup", 7}, ' ', ' '},
        {{(const uint8_t *)"priority", 8}, ' ', ' '},
        {{(const uint8_t *)"uses", 4}, value_mark, ' '},
        {{(const uint8_t *)"drives", 6}, ' ', ' '},
    };
    static const struct text lifetime = {(const uint8_t *)"lifetime", 8};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text code = record_raw(set_find(module, TEXT("CODE")));
    struct text answer = {};
    struct text old = {};
    *old_size = 0;
    if (code.length == 0 ||
        !text_same(record_part(set_find(module, TEXT("name")), 1, 0, 0), name)) {
        return TEXT("That is not the built form of a module of that name.");
    }
    // The module index's record: the fields of system/SYSTEM/DICT.MODULES.txt.
    write_begin(&ask, TEXT("MODULES"));
    build_record(&ask, name);
    for (uint64_t part = 0; part < sizeof said / sizeof *said; part++) {
        build_field(&ask, (struct text){});
        build_said(&ask, module, said[part].key, said[part].lines, said[part].words);
    }
    build_number(&ask, field_mark, code.length);
    build_field(&ask, record_part(set_find(module, TEXT("library")), 1, 0, 0));
    build_field(&ask, record_part(set_find(module, lifetime), 1, 0, 0));
    struct text why = send(TEXT("STORAGE"), &ask, &answer);
    // A setting whose kept value the new limits refuse goes back to its default.
    why = why.length > 0 ? why : install_settings(name, module, true);
    why = why.length > 0 ? install_settings(name, module, false) : why;
    why = why.length > 0 ? why : install_verbs(name, module);
    if (why.length > 0) {
        return why;
    }
    ask.length = 0;
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("CODE"));
    build_field(&ask, name);
    why = send(TEXT("STORAGE"), &ask, &answer);
    if (why.length == 0 && set_next(&answer, &old)) {
        *old_size = record_raw(set_find(record_raw(old), TEXT("CODE"))).length;
        write_begin(&ask, TEXT("OLDCODE"));
        build_record(&ask, old);
        why = send(TEXT("STORAGE"), &ask, &answer);
    }
    if (why.length == 0) {
        write_begin(&ask, TEXT("CODE"));
        build_record(&ask, name);
        build_field(&ask, module);
        why = send(TEXT("STORAGE"), &ask, &answer);
    }
    return why;
}

// Removes from a file the records whose identifiers are given, as values. Nothing is
// kept of them for undoing: what installing a module wrote is not a user's change.
static struct text take_out(struct text file, struct text identifiers) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    build_record(&ask, TEXT("DELETE"));
    build_field(&ask, file);
    build_field(&ask, identifiers);
    build_field(&ask, (struct text){});
    build_field(&ask, TEXT("NONE"));
    return identifiers.length > 0 ? send(TEXT("STORAGE"), &ask, &answer) : (struct text){};
}

// Says whether a module, by its record in the module index, uses another: each value of
// what it uses is the other module's name and then the operations.
static bool uses(struct text entry, struct text name) {
    struct text used = record_part(entry, 5, 0, 0);
    for (uint64_t value = 1; record_part(used, 0, value, 0).length > 0; value++) {
        struct text words = record_part(used, 0, value, 0);
        if (words.length > name.length && words.bytes[name.length] == ' ' &&
            text_same((struct text){words.bytes, name.length}, name)) {
            return true;
        }
    }
    return false;
}

// CHECK: says what writing the records sent, the built forms of modules, to the file
// CODE would do that the user should agree to first (spec section 13). A module that
// is new to whoever installs it is one: the reply's line asks, and says which modules
// the newcomer's declaration lets it call and for what. So is a new version that would
// call a module the old one did not. Field 2 of the reply's first record is then a
// number above any limit, as a verb that destroys gives when it is checked; else 0.
// The declaration alone is enough: the compiler asks before it has made the code.
void do_check(const struct request *request, struct builder *reply) {
    static uint8_t said_bytes[800];
    struct builder said = {.bytes = said_bytes, .capacity = sizeof said_bytes};
    struct text records = request->records;
    struct text record = {};
    struct text index = {};
    struct text line = {};
    index_read(&index);
    while (said.length == 0 && set_next(&records, &record)) {
        struct text form = record_raw(record);
        struct text name = record_part(set_find(form, TEXT("name")), 1, 0, 0);
        struct text had = set_find(index, name);
        uint64_t listed = 0;
        build_record(&said, had.length > 0 ? name : TEXT("Install "));
        build_text(&said, had.length > 0 ? TEXT(" would now also use ") : name);
        build_text(&said, had.length > 0 ? (struct text){} : TEXT(", which is new here? It uses "));
        for (struct text rest = form; set_next(&rest, &line);) {
            if (!text_same(record_part(line, 0, 0, 0), TEXT("uses")) ||
                (had.length > 0 && uses(had, record_part(line, 1, 0, 0)))) {
                continue;
            }
            build_text(&said, listed++ > 0 ? TEXT("; ") : (struct text){});
            for (uint64_t word = 1; record_part(line, word, 0, 0).length > 0; word++) {
                build_text(&said, word > 1 ? TEXT(" ") : (struct text){});
                build_text(&said, record_part(line, word, 0, 0));
            }
        }
        if (name.length == 0 || (had.length > 0 && listed == 0)) {
            said.length = 0; // nothing to ask about this one
        } else {
            build_text(&said, listed == 0      ? TEXT("no other module.")
                              : had.length > 0 ? TEXT(". Install it?")
                                               : TEXT("."));
        }
    }
    build_record(reply, TEXT("OK"));
    build_field(reply,
                said.length > 0 ? (struct text){said_bytes + 4, said.length - 4} : (struct text){});
    build_number(reply, field_mark, said.length > 0 ? UINT32_MAX : 0);
}

// Says why a module cannot be removed: because the system or another module depends on
// it, or it is running. Returns nothing if it can be. Its record in the module index
// is entry; the index, the vocabulary and the running copies are those of the account
// the request is made for, which for the system account are the system's.
static struct text needed(const struct request *request, struct text name, struct text entry) {
    static uint8_t bytes[200];
    struct builder said = {.bytes = bytes, .capacity = sizeof bytes};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text startup = record_part(entry, 3, 0, 0);
    struct text set = {};
    struct text other = {};
    if (startup.length > 0 && !text_same(startup, TEXT("yes"))) {
        build_record(&said, TEXT("The system cannot start without "));
        build_text(&said, name);
    }
    for (index_read(&set); said.length == 0 && set_next(&set, &other);) {
        if (uses(other, name)) {
            build_record(&said, record_part(other, 0, 0, 0));
            build_text(&said, TEXT(" uses "));
            build_text(&said, name);
        }
    }
    // A file word may name it as the module that serves the file.
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("VOCABULARY"));
    send(TEXT("STORAGE"), &ask, &set);
    while (said.length == 0 && set_next(&set, &other)) {
        if (text_same(record_part(other, 1, 0, 0), TEXT("FILE")) &&
            text_same(record_part(other, 4, 0, 0), name)) {
            build_record(&said, name);
            build_text(&said, TEXT(" serves the file "));
            build_text(&said, record_part(other, 0, 0, 0));
        }
    }
    // A running copy is called by the module's name, or by that and # or @ and more.
    for (set = tasks(); said.length == 0 && set_next(&set, &other);) {
        struct text copy = record_part(other, 1, 0, 0);
        bool its = copy.length >= name.length &&
                   text_same((struct text){copy.bytes, name.length}, name) &&
                   (copy.length == name.length || copy.bytes[name.length] == '#' ||
                    copy.bytes[name.length] == '@');
        if (its && (text_same(request->account, account) ||
                    text_same(record_part(other, 2, 0, 0), request->account))) {
            build_record(&said, name);
            build_text(&said, TEXT(" is running: stop it first (LIST TASKS shows it)"));
        }
    }
    build_text(&said, TEXT("."));
    return said.length > 5 ? (struct text){bytes + 4, said.length - 4} : (struct text){};
}

// Removes a module: its record in the module index, its code, its settings and the
// verbs its declaration gave the vocabulary (spec section 11, "Verbs in the
// declaration"). The code goes to OLDCODE, as code that is replaced does, so COPY
// OLDCODE name TO CODE installs the module again. Returns why not, or nothing.
static struct text uninstall(const struct request *request, struct text name) {
    static uint8_t verb_bytes[1 << 10];
    struct builder verbs = {.bytes = verb_bytes, .capacity = sizeof verb_bytes};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text index = {};
    struct text entry = {};
    struct text answer = {};
    struct text old = {};
    struct text line = {};
    struct text why = index_read(&index);
    entry = set_find(index, name);
    if (why.length > 0 || entry.length == 0) {
        return why.length > 0 ? why : TEXT("No module of that name is installed here.");
    }
    why = needed(request, name, entry);
    if (why.length > 0) {
        return why;
    }
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("CODE"));
    build_field(&ask, name);
    why = send(TEXT("STORAGE"), &ask, &answer);
    if (why.length > 0 || !set_next(&answer, &old)) {
        return why.length > 0 ? why : TEXT("The module's code is not there.");
    }
    // The words its declaration has verbs for are noted before the code is let go.
    build_record(&verbs, (struct text){});
    for (struct text rest = record_raw(old); set_next(&rest, &line);) {
        if (text_same(record_part(line, 0, 0, 0), TEXT("verb"))) {
            build_part(&verbs, verbs.length > 4 ? value_mark : 0, record_part(line, 1, 0, 0));
        }
    }
    write_begin(&ask, TEXT("OLDCODE"));
    build_record(&ask, old);
    why = send(TEXT("STORAGE"), &ask, &answer);
    why = why.length > 0 ? why : take_out(TEXT("CODE"), name);
    why = why.length > 0 ? why : take_out(TEXT("MODULES"), name);
    // With no declaration to go by, every setting it had is one it no longer declares.
    why = why.length > 0 ? why : install_settings(name, (struct text){}, false);
    // A word is taken out only if it is still this module's verb.
    struct text words = {verb_bytes + 4, verbs.length - 4};
    for (uint64_t value = 1; why.length == 0 && record_part(words, 0, value, 0).length > 0;
         value++) {
        struct text word = record_part(words, 0, value, 0);
        struct text had = {};
        ask.length = 0;
        build_record(&ask, TEXT("READ"));
        build_field(&ask, TEXT("VOCABULARY"));
        build_field(&ask, word);
        if (send(TEXT("STORAGE"), &ask, &answer).length == 0 && set_next(&answer, &had) &&
            text_same(record_part(had, 1, 0, 0), TEXT("VERB")) &&
            text_same(record_part(had, 2, 0, 0), name)) {
            why = take_out(TEXT("VOCABULARY"), word);
        }
    }
    if (why.length == 0) {
        event(event_removed, name);
    }
    return why;
}

// Says whether a module's declaration has this operation.
static bool operates(struct text module, struct text operation) {
    struct text line = {};
    while (set_next(&module, &line)) {
        if (text_same(record_part(line, 0, 0, 0), TEXT("operation")) &&
            text_same(record_part(line, 1, 0, 0), operation)) {
            return true;
        }
    }
    return false;
}

// Says which operation, that another module's declaration says it uses, a new version
// of a module would drop (spec section 4, "Replacing a module while running"): the
// reason the new version is refused, or nothing.
static struct text dropped(struct text name, struct text module) {
    static uint8_t bytes[200];
    struct builder said = {.bytes = bytes, .capacity = sizeof bytes};
    struct text index = {};
    struct text entry = {};
    if (index_read(&index).length > 0) {
        return (struct text){};
    }
    while (said.length == 0 && set_next(&index, &entry)) {
        struct text uses = record_part(entry, 5, 0, 0);
        for (uint64_t value = 1; record_part(uses, 0, value, 0).length > 0; value++) {
            struct text words = record_part(uses, 0, value, 0);
            for (uint64_t start = 0, at = 0, word = 0; at <= words.length; at++) {
                if (at < words.length && words.bytes[at] != ' ') {
                    continue;
                }
                struct text one = {words.bytes + start, at - start};
                start = at + 1;
                if (word++ == 0 && !text_same(one, name)) {
                    break; // this line is about another module
                }
                if (word > 1 && said.length == 0 && !operates(module, one)) {
                    build_record(&said, record_part(entry, 0, 0, 0));
                    build_text(&said, TEXT(" uses "));
                    build_text(&said, name);
                    build_text(&said, TEXT(" "));
                    build_text(&said, one);
                    build_text(&said, TEXT(", which the new version does not have."));
                }
            }
        }
    }
    return said.length > 0 ? (struct text){bytes + 4, said.length - 4} : (struct text){};
}

// WRITE: installs each record sent, a module's built form, in the file CODE. The module
// is the one the declaration inside the built form names, whatever identifier the
// record came under: a built module brought in from outside comes under its file's
// name there (spec section 11, "What is shared"). If the module is running, the manager then posts
// itself SWITCH, to bring the new version in once this request is out of the way. The reply's line
// names any word the module has a verb for that was already in use, and so was left as it was. A
// write to the file POWER shuts the system down (spec section 8, "Shutting down"): its one record,
// MACHINE, is given OFF or RESTART in field 1. The manager posts itself POWER, for the same reason.
void do_write(const struct request *request, struct builder *reply) {
    struct text records = request->records;
    struct text record = {};
    bool power = text_same(record_part(request->record, 1, 1, 0), TEXT("POWER"));
    bool system = text_same(request->account, account);
    struct text why =
        (power && system) ||
                (!power && text_same(record_part(request->record, 1, 1, 0), TEXT("CODE")))
            ? (struct text){}
            : TEXT("Only the system account may write to that file of the manager's.");
    if (power && why.length == 0) {
        struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
        set_next(&records, &record);
        struct text state = record_part(record, 1, 0, 0);
        bool off = state.length == 3 && (state.bytes[1] | 0x20) == 'f';
        bool restart = state.length == 7 && (state.bytes[0] | 0x20) == 'r';
        if (!text_same(record_part(record, 0, 0, 0), TEXT("MACHINE")) || (!off && !restart)) {
            reply_error(reply,
                        TEXT("The record MACHINE of POWER can be set to OFF or to RESTART."));
            return;
        }
        build_record(&ask, TEXT("POWER"));
        build_field(&ask, off ? TEXT("OFF") : TEXT("RESTART"));
        module_post(module_name, built(&ask));
        return;
    }
    taken_words.length = 0;
    while (why.length == 0 && set_next(&records, &record)) {
        struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
        struct text name = record_part(set_find(record_raw(record), TEXT("name")), 1, 0, 0);
        struct text taken = {};
        uint64_t old_size = 0;
        if (name.length == 0) {
            why = TEXT("That is not the built form of a module.");
            break;
        }
        if (!system) {
            // An account's module goes in the account's own index, code and
            // parameters, which are made if they are not there; and its name must not
            // be a system module's (spec section 6, "Modules owned by an account").
            static const char *const files[] = {"MODULES\xfeSTRUCTURED", "PARAMETERS\xfeSTRUCTURED",
                                                "CODE\xfeRAW", "OLDCODE\xfeRAW"};
            for (uint64_t index = 0; index < sizeof files / sizeof *files; index++) {
                uint64_t length = 0;
                while (files[index][length] != 0) {
                    length++;
                }
                ask.length = 0;
                build_record(&ask, TEXT("CREATE"));
                build_field(&ask, (struct text){(const uint8_t *)files[index], length});
                send(TEXT("STORAGE"), &ask, &taken);
            }
            ask.length = 0;
            build_record(&ask, TEXT("READ"));
            build_field(&ask, TEXT("MODULES"));
            build_part(&ask, value_mark, account);
            build_field(&ask, name);
            if (send(TEXT("STORAGE"), &ask, &taken).length == 0 && taken.length > 0) {
                reply_error(reply, TEXT("The system has a module of that name."));
                return;
            }
        }
        why = dropped(name, record_raw(record));
        why = why.length > 0 ? why : install(name, record_raw(record), &old_size);
        if (why.length == 0 && system && running_place(name) != nullptr &&
            !text_same(name, module_name)) {
            build_record(&ask, TEXT("SWITCH"));
            build_field(&ask, name);
            build_number(&ask, field_mark, old_size);
            module_post(module_name, built(&ask));
        }
    }
    if (why.length > 0) {
        reply_error(reply, why);
    } else if (taken_words.length > 0) {
        build_record(reply, TEXT("OK"));
        build_field(reply, TEXT("Already in use, and left as they were: "));
        build_text(reply, (struct text){taken_bytes + 4, taken_words.length - 4});
        build_text(reply, TEXT("."));
    }
}

// FOUND: what a driver posts when the devices found through the one it drives have
// changed while the system runs (spec section 8, "Finding devices"). Field 1 holds, as
// values, the identifiers of devices that have gone; the records sent along are those
// of devices that have come. A device that has gone leaves the list, and its driver is
// told so (LOST, with the identifier); one that has come is given to the module that
// drives its kind. An event is recorded for each.
void do_found(const struct request *request, struct builder *reply) {
    struct text gone = record_part(request->record, 1, 0, 0);
    struct text records = request->records;
    struct text record = {};
    struct text answer = {};
    // Only a module of the system's may say so: a driver is one.
    bool drives = text_same(request->account, account) && running_place(request->module) != nullptr;
    (void)reply;
    for (uint64_t value = 1; drives && record_part(gone, 0, value, 0).length > 0; value++) {
        struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
        struct text name = record_part(gone, 0, value, 0);
        uint64_t index = 0;
        while (index < device_count &&
               !text_same(record_part((struct text){devices[index].record, devices[index].length},
                                      0, 0, 0),
                          name)) {
            index++;
        }
        if (index == device_count) {
            continue;
        }
        static uint8_t driver[name_room];
        memcpy(driver, devices[index].driver, sizeof driver);
        for (device_count--; index < device_count; index++) {
            devices[index] = devices[index + 1];
        }
        event(event_unplugged, name);
        if (driver[0] != 0 && running_place(name_of(driver)) != nullptr) {
            build_record(&ask, TEXT("LOST"));
            build_field(&ask, name);
            send(name_of(driver), &ask, &answer);
        }
    }
    while (drives && set_next(&records, &record)) {
        if (device_keep(record).length == 0) {
            event(event_plugged, record_part(record, 0, 0, 0));
        }
    }
    adopt();
}

// Memory for what is too big for the stack: a module's state on its way from the old
// version to the new, and the bundle while it is put together.
static uint8_t spare_bytes[1 << 20];

// Brings the start-up bundle up to date with the disk (spec section 8, "Startup
// order"): the code of its modules as CODE now holds it, and a copy of their
// settings. The new bundle is written over the other of the two copies kept on the
// boot partition, and the next start takes whichever whole copy is newer, so a crash
// while it is written loses nothing.
static void bundle_keep(void) {
    constexpr uint64_t heading_room = 200;
    uint8_t heading_bytes[heading_room];
    struct builder heading = {.bytes = heading_bytes, .capacity = sizeof heading_bytes};
    struct builder fresh = {.bytes = spare_bytes + heading_room,
                            .capacity = sizeof spare_bytes - heading_room - bundle_block};
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text old = set_find(bundle, TEXT("BUNDLE"));
    struct text entry = {};
    struct text module = {};
    struct text settings = {};
    uint64_t room = text_number(record_part(old, 6, 0, 0)) * bundle_block;
    if (old.length == 0) {
        return; // this system was not started from a bundle that says where it is kept
    }
    for (struct text rest = bundle; set_next(&rest, &entry);) {
        struct text name = record_part(entry, 1, 0, 0);
        if (!text_same(record_part(entry, 0, 0, 0), TEXT("MODULES"))) {
            continue;
        }
        if (stored(TEXT("CODE"), name, &module).length > 0) {
            return; // a bundle short of a module would not start: the one there stays
        }
        build_record(&fresh, TEXT("MODULES"));
        build_field(&fresh, name);
        build_field(&fresh, module);
    }
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("PARAMETERS"));
    send(TEXT("STORAGE"), &ask, &settings);
    while (set_next(&settings, &entry)) {
        struct text setting = record_part(entry, 0, 0, 0);
        struct text name = setting;
        struct text none = {};
        while (name.length > 0 && name.bytes[name.length - 1] != '.') {
            name.length--;
        }
        name.length -= name.length > 0 ? 1 : 0;
        if (bundled(&name, none).length > 0 || text_same(name, TEXT("CORE"))) {
            build_record(&fresh, TEXT("PARAMETERS"));
            build_field(&fresh, setting);
            build_field(&fresh, record_part(entry, 1, 0, 0));
        }
    }
    // The first record says how new this bundle is and that it is whole; this copy
    // and the other change places in it.
    build_record(&heading, TEXT("BUNDLE"));
    build_number(&heading, field_mark, text_number(record_part(old, 1, 0, 0)) + 1);
    build_number(&heading, field_mark, fresh.length);
    build_number(&heading, field_mark, text_hash(built(&fresh)));
    build_field(&heading, record_part(old, 5, 0, 0));
    build_field(&heading, record_part(old, 4, 0, 0));
    build_field(&heading, record_part(old, 6, 0, 0));
    uint8_t *start = fresh.bytes - heading.length;
    uint64_t length = heading.length + fresh.length;
    uint64_t whole = (length + bundle_block - 1) / bundle_block * bundle_block;
    if (fresh.full || heading.full || whole > room) {
        return;
    }
    memcpy(start, heading.bytes, heading.length);
    memset(start + length, 0, whole - length);
    ask.length = 0;
    build_record(&ask, TEXT("WRITE"));
    build_field(&ask, record_part(old, 5, 0, 0));
    build_record(&ask, TEXT("DATA"));
    build_field(&ask, (struct text){start, whole});
    if (send(TEXT("NVME"), &ask, &settings).length == 0) {
        memcpy((void *)(uintptr_t)bundle.bytes, start, length);
        bundle.length = length;
    }
}

// CHANGED: what the parameters module posts when a setting has changed. Field 1 is the
// setting's module. If it is running, the core is told its priority and memory limit
// as they now are; if it is in the bundle, the bundle's copy of its settings is renewed.
void do_changed(const struct request *request, struct builder *reply) {
    static uint8_t kept[name_room];
    struct text none = {};
    (void)reply;
    name_set(kept, record_part(request->record, 1, 0, 0));
    struct text name = name_of(kept);
    if (running_place(name) != nullptr) {
        settle_as(name, name, false);
    }
    if (bundled(&name, none).length > 0 || text_same(name, TEXT("CORE"))) {
        bundle_keep();
    }
}

// Says whether a running module, other than the manager and the one asked about,
// says in its declaration that it uses the module asked about.
static bool in_use(struct text index, struct text name) {
    struct text entry = {};
    while (set_next(&index, &entry)) {
        struct text user = record_part(entry, 0, 0, 0);
        struct text uses = record_part(entry, 5, 0, 0);
        if (text_same(user, name) || text_same(user, module_name) ||
            running_place(user) == nullptr) {
            continue;
        }
        for (uint64_t value = 1; record_part(uses, 0, value, 0).length > 0; value++) {
            struct text words = record_part(uses, 0, value, 0);
            if (words.length > name.length && words.bytes[name.length] == ' ' &&
                text_same((struct text){words.bytes, name.length}, name)) {
                return true;
            }
        }
    }
    return false;
}

static void stop(struct text name);
static bool closing_restart; // the shutdown that waits on programs is a restart

// TIMER: the core's request while a start is put off for want of memory, or a
// shutdown waits for programs to close. The start is tried again, and given up after
// a while; once no program is left, or their time is up, the shutdown carries on.
void do_timer(const struct request *request, struct builder *reply) {
    // A start put off is tried four times a second, for as many seconds as the
    // parameter STARTWAIT says.
    uint64_t most_tries = 4 * parameter_startwait;
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text entry = {};
    uint64_t programs = 0;
    (void)reply;
    if (!text_same(request->module, TEXT("CORE"))) {
        return;
    }
    if (put_off[0][0] != 0) {
        struct text why = start_wanted(name_of(put_off[0]), name_of(put_off[1]));
        bool short_still = text_same(why, TEXT("There is not enough free memory just now."));
        if (!short_still || ++put_off_tries >= most_tries) {
            if (why.length > 0) {
                build_record(&ask, TEXT("REFUSE"));
                build_field(&ask, name_of(put_off[0]));
                build_field(&ask, why);
                send(TEXT("CORE"), &ask, &entry);
                ask.length = 0;
            }
            put_off[0][0] = 0;
        }
    }
    if (put_off[0][0] == 0 && closing_until == 0) {
        tick(false);
    }
    if (closing_until == 0) {
        return;
    }
    for (struct text rest = tasks(); set_next(&rest, &entry);) {
        programs += is_copy(record_part(entry, 1, 0, 0)) ? 1 : 0;
    }
    if (programs == 0 || now() >= closing_until) {
        closing_until = 0;
        tick(put_off[0][0] != 0);
        build_record(&ask, TEXT("POWER"));
        build_field(&ask, closing_restart ? TEXT("RESTART") : TEXT("OFF"));
        build_field(&ask, TEXT("WAITED"));
        module_post(module_name, built(&ask));
    }
}

// POWER: what the manager posts itself when the power record is written (spec section
// 8, "Shutting down"). Field 1 is OFF or RESTART. The standing modules are stopped in
// the reverse of the order they depend on each other: each time, one that no module
// still running uses. Before it stops, a module that has the operation GIVE is asked
// it, which is how the storage engine and others write out what they hold; the
// storage engine uses only the disk driver, so those two go last. Then the core
// turns the machine off or restarts it, as the device record POWER says how.
void do_power(const struct request *request, struct builder *reply) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text index = {};
    struct text answer = {};
    struct text how = {};
    struct text entry = {};
    bool restart = text_same(record_part(request->record, 1, 0, 0), TEXT("RESTART"));
    bool waited = text_same(record_part(request->record, 2, 0, 0), TEXT("WAITED"));
    uint64_t programs = 0;
    (void)reply;
    if (!text_same(request->module, module_name)) {
        return;
    }
    // Programs are told first: each copy made for a call gets the request CLOSING,
    // and as long as the parameter CLOSETIME says to end itself. Those still there
    // after that are stopped.
    for (struct text rest = tasks(); set_next(&rest, &entry);) {
        if (is_copy(record_part(entry, 1, 0, 0))) {
            programs++;
            ask.length = 0;
            build_record(&ask, waited ? TEXT("STOP") : TEXT("CLOSING"));
            build_field(&ask, waited ? record_part(entry, 1, 0, 0) : (struct text){});
            if (waited) {
                send(TEXT("CORE"), &ask, &answer);
            } else {
                module_post(record_part(entry, 1, 0, 0), built(&ask));
            }
        }
    }
    if (programs > 0 && !waited && parameter_closetime > 0) {
        closing_restart = restart;
        closing_until = now() + parameter_closetime * 100;
        tick(true);
        return;
    }
    index_read(&index);
    for (;;) {
        uint8_t *next = nullptr;
        for (uint64_t place = 0; place < most_modules; place++) {
            // Failing one that nothing uses, any will do: modules may use each other.
            if (running[place][0] != 0 && !text_same(name_of(running[place]), module_name) &&
                (next == nullptr || !in_use(index, name_of(running[place])))) {
                next = running[place];
            }
        }
        if (next == nullptr) {
            break;
        }
        ask.length = 0;
        build_record(&ask, TEXT("GIVE"));
        send(name_of(next), &ask, &answer);
        stop(name_of(next));
        next[0] = 0;
    }
    for (uint64_t index_of = 0; index_of < device_count; index_of++) {
        struct text device = {devices[index_of].record, devices[index_of].length};
        if (text_same(record_part(device, 0, 0, 0), TEXT("POWER"))) {
            how = record_part(device, 5, restart ? 2 : 1, 0);
        }
    }
    ask.length = 0;
    build_record(&ask, TEXT("POWER"));
    build_field(&ask, restart ? TEXT("RESTART") : TEXT("OFF"));
    for (uint64_t part = 1; part <= 3; part++) {
        build_field(&ask, record_part(how, 0, 0, part));
    }
    send(TEXT("CORE"), &ask, &answer);
}

// Asks the core to hold the calls to a module, or to let them go ahead again.
static void hold(struct text name, bool on) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    build_record(&ask, TEXT("HOLD"));
    build_field(&ask, name);
    build_field(&ask, on ? (struct text){} : TEXT("OFF"));
    send(TEXT("CORE"), &ask, &answer);
}

// Asks the core to stop a module, and forgets that it was running.
static void stop(struct text name) {
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct text answer = {};
    uint8_t *place = running_place(name);
    build_record(&ask, TEXT("STOP"));
    build_field(&ask, name);
    if (place != nullptr && send(TEXT("CORE"), &ask, &answer).length == 0) {
        place[0] = 0;
    }
}

// SWITCH: brings in the new version of a running module (spec section 4, "Replacing a
// module while running"). Field 1 is the module and field 2 the size of its old code.
// Calls to the module are held. The old version finishes the requests it has
// accepted and then gives its state, by its operation GIVE, if it has one. The new
// version is started beside it under another name, with the devices the module
// drives, takes the state by its operation TAKE, and is given the module's name; the
// old version stops and the held calls go ahead. If the new version cannot be brought
// in, the old one carries on and the module's records are put back.
void do_switch(const struct request *request, struct builder *reply) {
    static uint8_t kept[name_room];
    static uint8_t beside_bytes[name_room + 8];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder beside = {.bytes = beside_bytes, .capacity = sizeof beside_bytes};
    struct text module = {};
    struct text answer = {};
    struct text record = {};
    struct text state = {};
    (void)reply;
    name_set(kept, record_part(request->record, 1, 0, 0));
    struct text name = name_of(kept);
    if (!text_same(request->module, module_name) || running_place(name) == nullptr) {
        return;
    }
    build_record(&beside, TEXT("NEW."));
    build_text(&beside, name);
    struct text fresh = {beside_bytes + 4, beside.length - 4};
    struct text why = stored(TEXT("CODE"), name, &module);
    bool drives = set_find(module, TEXT("drives")).length > 0;
    if (why.length == 0) {
        hold(name, true);
        build_record(&ask, TEXT("GIVE"));
        // A module with no state to hand over has no such operation, and says so.
        if (send(name, &ask, &answer).length == 0 && answer.length <= sizeof spare_bytes) {
            memcpy(spare_bytes, answer.bytes, answer.length);
            state = (struct text){spare_bytes, answer.length};
        }
        // Whatever the new version asks for while it is made ready, it asks in the
        // module's name: a driver that has its device's data posted to it must still
        // get that data once the names are swapped.
        copy_known = name;
        why = drives ? why : start_module(fresh, module, (struct text){}, &answer);
    }
    for (uint64_t index = 0; drives && why.length == 0 && index < device_count; index++) {
        if (text_same(name_of(devices[index].driver), name)) {
            why = give(&devices[index], fresh, module);
        }
    }
    copy_known = (struct text){};
    if (why.length == 0 && operates(module, TEXT("TAKE"))) {
        ask.length = 0;
        build_record(&ask, TEXT("TAKE"));
        for (struct text rest = state; set_next(&rest, &record);) {
            build_record(&ask, record);
        }
        why = send(fresh, &ask, &answer);
    }
    if (why.length == 0) {
        ask.length = 0;
        build_record(&ask, TEXT("SWAP"));
        build_field(&ask, name);
        build_field(&ask, fresh);
        why = send(TEXT("CORE"), &ask, &answer);
    }
    // Whichever version runs now, it runs under the module's name.
    uint8_t *place = running_place(fresh);
    if (place != nullptr && why.length == 0) {
        place[0] = 0;
    }
    for (uint64_t index = 0; index < device_count; index++) {
        if (text_same(name_of(devices[index].driver), fresh)) {
            name_set(devices[index].driver, name);
        }
    }
    if (why.length == 0) {
        // The event carries the old size and the new (spec section 9).
        uint8_t sizes[64];
        struct builder said = {.bytes = sizes, .capacity = sizeof sizes};
        build_record(&said, (struct text){});
        build_number(&said, 0, text_number(record_part(request->record, 2, 0, 0)));
        build_text(&said, TEXT(" bytes of code before, "));
        build_number(&said, 0, record_raw(set_find(module, TEXT("CODE"))).length);
        build_text(&said, TEXT(" now"));
        settle(name);
        if (!drives && !operates(module, TEXT("TAKE")) && operates(module, TEXT("BEGIN"))) {
            ask.length = 0;
            build_record(&ask, TEXT("BEGIN"));
            module_post(name, built(&ask));
        }
        adopt(); // the devices found again through the ones a new driver drives
        past_of(name)->replaced = now();
        event(event_replaced, about(name, (struct text){sizes + 4, said.length - 4}));
        struct text none = {};
        if (bundled(&name, none).length > 0) {
            bundle_keep(); // so that the next start-up uses the new version too
        }
        return;
    }
    static uint8_t why_bytes[200];
    why.length = why.length < sizeof why_bytes ? why.length : sizeof why_bytes;
    memcpy(why_bytes, why.bytes, why.length);
    why.bytes = why_bytes;
    stop(fresh);
    back(name);
    if (drives) {
        // The new version may have made the devices ready its own way: the old one
        // starts afresh.
        stop(name);
        restart(name);
    } else {
        hold(name, false);
    }
    event(event_notreplaced, about(name, why));
}

// The manager serves system files, which are not on disk but are what it and the
// core know (spec section 6, "How long a module runs", and section 4, "Hardware
// access for driver modules"):
//     TASKS    a record for each running copy: its number, then its module, its
//              account, when it started, what it is doing and its pages of memory.
//              An account sees its own copies; deleting a record stops the copy.
//     CODE     a record for each module installed, its built form: the system's for
//              the system account, and for another account the modules of its own.
//              Writing a record installs a module (see WRITE) and deleting one
//              removes it (see uninstall).
//     DEVICES  a record for each device, with the module that drives it in field 2.
//     POWER    one record, MACHINE: ON. Writing OFF or RESTART to it shuts the system down.

// Says whether a record is one of those a request asks for: any, for SCAN, or for
// READ and DELETE those whose identifiers are the values of field 2.
static bool asked_for(const struct request *request, struct text record) {
    struct text wanted = record_part(request->record, 2, 0, 0);
    if (text_same(record_part(request->record, 0, 0, 0), TEXT("SCAN"))) {
        return true;
    }
    for (uint64_t index = 1; record_part(wanted, 0, index, 0).length > 0; index++) {
        if (text_same(record_part(wanted, 0, index, 0), record_part(record, 0, 0, 0))) {
            return true;
        }
    }
    return false;
}

static void serve(const struct request *request, struct builder *reply) {
    static uint8_t reply_bytes[1 << 17];
    struct text file = record_part(request->record, 1, 1, 0);
    struct text record = {};
    bool stopping = text_same(record_part(request->record, 0, 0, 0), TEXT("DELETE"));
    bool everything = text_same(request->account, account);
    *reply = (struct builder){.bytes = reply_bytes, .capacity = sizeof reply_bytes};
    build_record(reply, TEXT("OK"));
    if (text_same(file, TEXT("TASKS"))) {
        static uint8_t list[1 << 14];
        struct text all = tasks();
        all.length = all.length < sizeof list ? all.length : 0;
        memcpy(list, all.bytes, all.length);
        all.bytes = list;
        while (set_next(&all, &record)) {
            bool own = everything || text_same(record_part(record, 2, 0, 0), request->account);
            if (!own || !asked_for(request, record)) {
                continue;
            }
            if (stopping) {
                struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
                struct text answer = {};
                uint8_t *place = running_place(record_part(record, 1, 0, 0));
                build_record(&ask, TEXT("STOP"));
                build_field(&ask, (struct text){});
                build_field(&ask, record_part(record, 0, 0, 0));
                if (send(TEXT("CORE"), &ask, &answer).length == 0) {
                    gone(record_part(record, 1, 0, 0));
                    if (place != nullptr) {
                        place[0] = 0;
                    }
                }
            } else {
                build_record(reply, record);
            }
        }
    } else if (text_same(file, TEXT("CODE")) && stopping) {
        struct text wanted = record_part(request->record, 2, 0, 0);
        struct text why = {};
        static uint8_t wanted_bytes[1 << 10];
        wanted.length = wanted.length < sizeof wanted_bytes ? wanted.length : 0;
        memcpy(wanted_bytes, wanted.bytes, wanted.length);
        wanted.bytes = wanted_bytes;
        for (uint64_t index = 1; why.length == 0 && record_part(wanted, 0, index, 0).length > 0;
             index++) {
            why = uninstall(request, record_part(wanted, 0, index, 0));
        }
        if (why.length > 0) {
            reply_error(reply, why);
        }
    } else if (text_same(file, TEXT("CODE"))) {
        // Reading the code is the storage engine's work: the request is passed on, for
        // the file CODE of the account it is made for.
        struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
        build_record(&ask, (struct text){});
        build_changed(&ask, request->record, 1, 0, 0, TEXT("CODE"));
        struct text answer = module_call(TEXT("STORAGE"), built(&ask));
        memcpy(reply_bytes, answer.bytes, answer.length < sizeof reply_bytes ? answer.length : 0);
        reply->length = answer.length < sizeof reply_bytes ? answer.length : reply->length;
    } else if (text_same(file, TEXT("POWER")) && !stopping) {
        build_record(reply, TEXT("MACHINE"));
        build_field(reply, TEXT("ON"));
    } else if (text_same(file, TEXT("DEVICES")) && !stopping) {
        for (uint64_t index = 0; index < device_count; index++) {
            record = (struct text){devices[index].record, devices[index].length};
            if (asked_for(request, record)) {
                build_record(reply, (struct text){});
                build_changed(reply, record, 2, 0, 0, name_of(devices[index].driver));
            }
        }
    } else {
        reply_error(reply, TEXT("The manager cannot do that with that file."));
    }
}

void do_read(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_scan(const struct request *request, struct builder *reply) { serve(request, reply); }

void do_delete(const struct request *request, struct builder *reply) { serve(request, reply); }
