// The events module (spec section 2, "Event"). Modules post it what happens; it adds
// what only it and the core can know (the time, the module, the account) and keeps
// each event as a record of the system account's EVENTS file:
//     the event's number, then: 1 the time, 2 the module, 3 the account it was acting
//     for, 4 the severity, 5 the event's name, 6 a line of detail, 7 how many times,
//     8 YES once a critical event has been acknowledged.
// The file is the system account's own, so every request on it comes here, and an
// account is shown only its own events. The record NEXT, never shown, holds the
// number the next event will get.
#include "declared.h"

static const struct text storage = {(const uint8_t *)"STORAGE", 7};
static const struct text system_account = {(const uint8_t *)"SYSTEM", 6};
static const struct text counter = {(const uint8_t *)"NEXT", 4};

static uint8_t ask_bytes[1 << 20];
static struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
static uint8_t reply_bytes[8 << 20];

// Events not yet on disk: recording must never fail, even before storage is running.
// Each is held as the fields that follow the event's number.
constexpr uint64_t most_waiting = 64;
constexpr uint64_t event_room = 640;
static struct {
    uint8_t fields[event_room];
    uint64_t length;
} waiting[most_waiting];
static uint64_t waiting_count;
static uint64_t next; // the number the next event gets; 0 until it has been read from disk
static bool refused;  // the storage engine could not do what it was last asked

// Asks the storage engine, with this module's own rights. Returns whether it worked,
// leaving the reply's first record in status and the rest in answer.
static bool send(struct text *status, struct text *answer) {
    struct text why = {};
    *answer = module_call_own(storage, built(&ask));
    struct text all = *answer;
    set_next(&all, status);
    refused = ask.full || reply_failed(answer, &why);
    return !refused;
}

static void begin(struct text operation) {
    ask.length = 0;
    ask.full = false;
    build_record(&ask, operation);
    build_field(&ask, TEXT("EVENTS"));
}

// Puts the waiting events on disk, if the disk can be reached, and shows the
// critical ones. Events past the most to be kept are removed, oldest first.
static void flush(void) {
    struct text status = {};
    struct text answer = {};
    struct text record = {};
    if (waiting_count == 0) {
        return;
    }
    if (next == 0) {
        begin(TEXT("READ"));
        build_field(&ask, counter);
        if (!send(&status, &answer)) {
            return;
        }
        next = set_next(&answer, &record) ? text_number(record_part(record, 1, 0, 0)) : 1;
    }
    begin(TEXT("WRITE"));
    build_field(&ask, (struct text){});
    build_field(&ask, TEXT("NONE")); // events are not changes to undo
    for (uint64_t index = 0; index < waiting_count; index++) {
        build_record(&ask, (struct text){});
        build_number(&ask, 0, next + index);
        build_text(&ask, (struct text){waiting[index].fields, waiting[index].length});
    }
    build_record(&ask, counter);
    build_number(&ask, field_mark, next + waiting_count);
    if (!send(&status, &answer)) {
        return;
    }
    for (uint64_t index = 0; index < waiting_count; index++) {
        struct text fields = {waiting[index].fields, waiting[index].length};
        if (text_same(record_part(fields, 4, 0, 0), TEXT("CRITICAL"))) {
            uint8_t bytes[event_room + 64];
            struct builder alert = {.bytes = bytes, .capacity = sizeof bytes};
            build_record(&alert, TEXT("ALERT"));
            build_number(&alert, field_mark, next + index);
            build_field(&alert, record_part(fields, 2, 0, 0));
            build_text(&alert, TEXT(" "));
            build_text(&alert, record_part(fields, 5, 0, 0));
            build_text(&alert, TEXT(": "));
            build_text(&alert, record_part(fields, 6, 0, 0));
            build_field(&alert, record_part(fields, 3, 0, 0));
            if (!module_post(TEXT("DISPLAY"), built(&alert))) {
                // The display module is not running: the text-only one shows the alert.
                alert.length = 0;
                build_record(&alert, TEXT("SHOW"));
                build_field(&alert, record_part(fields, 2, 0, 0));
                build_text(&alert, TEXT(" "));
                build_text(&alert, record_part(fields, 5, 0, 0));
                build_text(&alert, TEXT(": "));
                build_text(&alert, record_part(fields, 6, 0, 0));
                module_post(TEXT("TEXTDISPLAY"), built(&alert));
            }
        }
    }
    for (uint64_t index = 0; index < waiting_count; index++) {
        if (next + index > parameter_most) {
            begin(TEXT("DELETE"));
            build_number(&ask, field_mark, next + index - parameter_most);
            build_field(&ask, (struct text){});
            build_field(&ask, TEXT("NONE"));
            send(&status, &answer);
        }
    }
    next += waiting_count;
    waiting_count = 0;
}

// Listeners (spec section 2, "Event": a module can ask to be told when a given event
// is recorded). Each has asked for one thing: an event by its module, a dot and its
// name, or every event of one severity. It is posted the request EVENT for each: the
// event's module, name, severity, account and detail.
constexpr uint64_t most_listeners = 32;
static struct {
    uint8_t module[32];
    uint64_t module_length;
    uint8_t wanted[64];
    uint64_t wanted_length;
} listeners[most_listeners];
static uint64_t listener_count;

// LISTEN: the calling module asks to be told of what field 1 names; or, if field 2
// is OFF, no longer.
void do_listen(const struct request *request, struct builder *reply) {
    struct text wanted = record_part(request->record, 1, 0, 0);
    bool off = text_same(record_part(request->record, 2, 0, 0), TEXT("OFF"));
    uint64_t kept = 0;
    for (uint64_t index = 0; index < listener_count; index++) {
        bool same =
            text_same(request->module,
                      (struct text){listeners[index].module, listeners[index].module_length}) &&
            text_same(wanted,
                      (struct text){listeners[index].wanted, listeners[index].wanted_length});
        if (!same) {
            listeners[kept++] = listeners[index];
        }
    }
    listener_count = kept;
    if (off) {
        return;
    }
    if (listener_count == most_listeners || wanted.length == 0 ||
        wanted.length > sizeof listeners[0].wanted ||
        request->module.length > sizeof listeners[0].module) {
        reply_error(reply, TEXT("No more can listen, or that names no event."));
        return;
    }
    listeners[listener_count].module_length = request->module.length;
    memcpy(listeners[listener_count].module, request->module.bytes, request->module.length);
    listeners[listener_count].wanted_length = wanted.length;
    memcpy(listeners[listener_count++].wanted, wanted.bytes, wanted.length);
}

// Tells whoever listens for an event that it has been recorded.
static void tell_listeners(const struct request *request) {
    uint8_t bytes[event_room + 160];
    uint8_t named_bytes[100];
    struct builder told = {.bytes = bytes, .capacity = sizeof bytes};
    struct builder named = {.bytes = named_bytes, .capacity = sizeof named_bytes};
    build_record(&named, request->module);
    build_part(&named, '.', record_part(request->record, 1, 0, 0));
    build_record(&told, TEXT("EVENT"));
    build_field(&told, request->module);
    build_field(&told, record_part(request->record, 1, 0, 0));
    build_field(&told, record_part(request->record, 2, 0, 0));
    build_field(&told, request->account);
    build_field(&told, record_part(request->record, 3, 0, 0));
    for (uint64_t index = 0; index < listener_count; index++) {
        struct text wanted = {listeners[index].wanted, listeners[index].wanted_length};
        if (text_same(wanted, (struct text){named_bytes + 4, named.length - 4}) ||
            text_same(wanted, record_part(request->record, 2, 0, 0))) {
            module_post((struct text){listeners[index].module, listeners[index].module_length},
                        built(&told));
        }
    }
}

// RECORD: what a module posts when something happens. Field 1 is the event's name,
// field 2 its severity and field 3 a line of detail.
void do_record(const struct request *request, struct builder *reply) {
    static uint8_t staged[event_room + 4];
    uint8_t bytes[64];
    struct builder time = {.bytes = bytes, .capacity = sizeof bytes};
    struct builder fields = {.bytes = staged, .capacity = sizeof staged};
    struct text why = {};
    (void)reply;
    build_record(&time, TEXT("TIME"));
    struct text answer = module_call(TEXT("CORE"), built(&time));
    reply_failed(&answer, &why);
    if (waiting_count == most_waiting) {
        // No room: the oldest waiting event gives way.
        for (uint64_t index = 1; index < most_waiting; index++) {
            waiting[index - 1] = waiting[index];
        }
        waiting_count--;
    }
    // The fields are written as a record with no identifier, and kept without its length.
    build_record(&fields, (struct text){});
    build_field(&fields, record_part(set_find(answer, TEXT("TIME")), 2, 0, 0));
    build_field(&fields, request->module);
    build_field(&fields, request->account);
    build_field(&fields, record_part(request->record, 2, 0, 0));
    build_field(&fields, record_part(request->record, 1, 0, 0));
    build_field(&fields, record_part(request->record, 3, 0, 0));
    build_field(&fields, TEXT("1"));
    build_field(&fields, (struct text){});
    memcpy(waiting[waiting_count].fields, staged + 4, fields.length - 4);
    waiting[waiting_count++].length = fields.length - 4;
    tell_listeners(request);
    // The storage engine says what goes wrong with the disk as events, and keeping an
    // event is a request to the storage engine. While the engine is refusing those,
    // an event of its own waits: writing it would be refused too, and be one more
    // event to write, without end. It is written with the next event that is not the
    // engine's, or the next of the engine's once a write has worked.
    if (!refused || !text_same(request->module, storage)) {
        flush();
    }
}

// Says whether a request's account may see an event: its own, or any if it is the
// system account. The counter is nobody's to see.
static bool may_see(const struct request *request, struct text record) {
    return !text_same(record_part(record, 0, 0, 0), counter) &&
           (text_same(request->account, system_account) ||
            text_same(record_part(record, 3, 0, 0), request->account));
}

// Carries out READ or SCAN: passes the request to the storage engine, and replies
// with the events the account may see, their versions in step.
static void show(const struct request *request, struct builder *reply) {
    static uint8_t version_bytes[1 << 16];
    struct builder versions = {.bytes = version_bytes, .capacity = sizeof version_bytes};
    struct text status = {};
    struct text answer = {};
    struct text record = {};
    flush();
    begin(record_part(request->record, 0, 0, 0));
    build_field(&ask, record_part(request->record, 2, 0, 0));
    if (!send(&status, &answer)) {
        reply_error(reply, TEXT("The events cannot be read just now."));
        return;
    }
    *reply = (struct builder){.bytes = reply_bytes + sizeof version_bytes,
                              .capacity = sizeof reply_bytes - sizeof version_bytes};
    build_record(&versions, TEXT("OK"));
    build_field(&versions, (struct text){});
    for (uint64_t index = 1; set_next(&answer, &record); index++) {
        if (may_see(request, record)) {
            if (versions.bytes[versions.length - 1] != field_mark) {
                build_text(&versions, (struct text){&value_mark, 1});
            }
            build_text(&versions, record_part(status, 1, index, 0));
            build_record(reply, record);
        }
    }
    if (record_part(status, 2, 0, 0).length > 0) {
        build_field(&versions, record_part(status, 2, 0, 0));
    }
    // The first record goes just before the records, where room was left for it.
    uint8_t *start = reply->bytes - versions.length;
    memcpy(start, versions.bytes, versions.length);
    *reply = (struct builder){.bytes = start,
                              .capacity = versions.length + reply->length,
                              .length = versions.length + reply->length};
}

void do_read(const struct request *request, struct builder *reply) { show(request, reply); }

void do_scan(const struct request *request, struct builder *reply) { show(request, reply); }

// WRITE: the only change an event takes is to field 8: YES acknowledges it, and the
// display module is told, so that its alert goes.
void do_write(const struct request *request, struct builder *reply) {
    static uint8_t changed_bytes[1 << 20];
    struct builder changed = {.bytes = changed_bytes, .capacity = sizeof changed_bytes};
    struct text records = request->records;
    struct text record = {};
    struct text status = {};
    struct text answer = {};
    struct text kept = {};
    build_record(&changed, TEXT("WRITE"));
    build_field(&changed, TEXT("EVENTS"));
    while (set_next(&records, &record)) {
        begin(TEXT("READ"));
        build_field(&ask, record_part(record, 0, 0, 0));
        if (!send(&status, &answer) || !set_next(&answer, &kept) || !may_see(request, kept)) {
            reply_error(reply, TEXT("There is no such event of yours."));
            return;
        }
        build_record(&changed, (struct text){});
        build_changed(&changed, kept, 8, 0, 0, record_part(record, 8, 0, 0));
    }
    struct text why = {};
    answer = module_call_own(storage, built(&changed));
    if (changed.full || reply_failed(&answer, &why)) {
        reply_error(reply, TEXT("The events could not be changed."));
        return;
    }
    for (records = request->records; set_next(&records, &record);) {
        if (text_same(record_part(record, 8, 0, 0), TEXT("YES"))) {
            uint8_t bytes[64];
            struct builder alert = {.bytes = bytes, .capacity = sizeof bytes};
            build_record(&alert, TEXT("ALERT"));
            build_field(&alert, record_part(record, 0, 0, 0));
            module_post(TEXT("DISPLAY"), built(&alert));
        }
    }
}

void do_delete(const struct request *request, struct builder *reply) {
    (void)request;
    reply_error(reply, TEXT("Events are removed only as they grow old."));
}

// GIVE: the manager's request when this module is about to be replaced. The events
// still waiting go to the disk, and then there is nothing to hand over.
void do_give(const struct request *request, struct builder *reply) {
    (void)request;
    (void)reply;
    flush();
}
