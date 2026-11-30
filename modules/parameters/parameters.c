// The parameters module (spec section 2, "Parameter"). It serves the system
// account's PARAMETERS file: a record for each setting of each module, named by the
// module, a dot and the setting. Field 1 is the value, field 2 the default, field 3
// NUMBER or TEXT, fields 4 and 5 the least and most a number may be, and field 6 LIVE
// if a change applies at once. The file's dictionary carries the rule that checks a
// new value, so this module checks nothing itself.
#include "declared.h"

static uint8_t ask_bytes[1 << 20];
static struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};

// Passes a request on to the storage engine, naming the system account's file, and
// copies the answer into the reply. Returns whether it succeeded.
static bool pass_on(const struct request *request, struct builder *reply) {
    struct text fields = record_raw(record_raw(request->record)); // all after the file's name
    struct text records = request->records;
    struct text record = {};
    struct text why = {};
    ask.length = 0;
    build_record(&ask, record_part(request->record, 0, 0, 0));
    build_field(&ask, TEXT("PARAMETERS"));
    build_part(&ask, value_mark, TEXT("SYSTEM"));
    if (fields.length > 0) {
        build_field(&ask, fields);
    }
    while (set_next(&records, &record)) {
        build_record(&ask, record);
    }
    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
    struct text all = answer;
    while (set_next(&all, &record)) {
        build_record(reply, record);
    }
    return !ask.full && !reply_failed(&answer, &why);
}

void do_read(const struct request *request, struct builder *reply) { pass_on(request, reply); }

void do_scan(const struct request *request, struct builder *reply) { pass_on(request, reply); }

// WRITE: changes settings. Only the system account may. A module whose setting
// applies live is told at once, by the request SETTINGS every module understands.
void do_write(const struct request *request, struct builder *reply) {
    uint8_t bytes[256];
    struct text records = request->records;
    struct text record = {};
    if (!text_same(request->account, TEXT("SYSTEM"))) {
        reply_error(reply, TEXT("Only the system account can change a setting."));
        return;
    }
    // Only settings that exist can be changed: a module's declaration makes them.
    uint64_t wanted = 0;
    uint64_t found = 0;
    ask.length = 0;
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("PARAMETERS"));
    build_part(&ask, value_mark, TEXT("SYSTEM"));
    build_field(&ask, (struct text){});
    for (struct text rest = records; set_next(&rest, &record); wanted++) {
        if (wanted > 0) {
            build_text(&ask, (struct text){&value_mark, 1});
        }
        build_text(&ask, record_part(record, 0, 0, 0));
    }
    struct text existing = module_call(TEXT("STORAGE"), built(&ask));
    struct text why = {};
    reply_failed(&existing, &why);
    while (set_next(&existing, &record)) {
        found++;
    }
    if (found != wanted) {
        reply_error(reply, TEXT("There is no such setting."));
        return;
    }
    if (!pass_on(request, reply)) {
        return;
    }
    while (set_next(&records, &record)) {
        struct builder tell = {.bytes = bytes, .capacity = sizeof bytes};
        struct text name = record_part(record, 0, 0, 0);
        uint64_t dot = 0;
        while (dot < name.length && name.bytes[dot] != '.') {
            dot++;
        }
        // Every change is recorded, so that it can be asked what was changed and when.
        struct builder detail = {.bytes = bytes, .capacity = sizeof bytes};
        build_record(&detail, name);
        build_text(&detail, TEXT(" set to "));
        build_text(&detail, record_part(record, 1, 0, 0));
        event(event_changed, (struct text){bytes + 4, detail.length - 4});
        if (dot < name.length && text_same(record_part(record, 6, 0, 0), TEXT("LIVE"))) {
            build_record(&tell, TEXT("SETTINGS"));
            build_record(&tell, (struct text){name.bytes + dot + 1, name.length - dot - 1});
            build_field(&tell, record_part(record, 1, 0, 0));
            module_post((struct text){name.bytes, dot}, built(&tell));
        }
        // The manager acts on the settings that are the core's to apply, and keeps a
        // copy of the settings of the modules that start before this file can be read.
        tell.length = 0;
        build_record(&tell, TEXT("CHANGED"));
        build_field(&tell, (struct text){name.bytes, dot});
        module_post(TEXT("MANAGER"), built(&tell));
    }
}

void do_delete(const struct request *request, struct builder *reply) {
    (void)request;
    reply_error(reply, TEXT("A setting cannot be deleted, only changed."));
}
