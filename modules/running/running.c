// Tasks (spec section 14, "The first programs"): what is running, and stopping it.
// The window shows the records of the file TASKS, which the manager serves, and
// reads them again every so often (the parameter PERIOD, in hundredths of a second). Stop is the
// sentence STOP with the number of the task chosen, as it would be typed.
#include "declared.h"
#include "parts.h"

static struct part tasks, stop;
static uint8_t rows_bytes[1 << 14];

// Reads what is running. The task that was chosen stays chosen, if it is still there.
static void load(void) {
    static const uint64_t shown[] = {1, 2, 4, 5}; // the module, the account, doing, pages
    uint8_t ask_bytes[32];
    struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
    struct builder rows = {.bytes = rows_bytes, .capacity = sizeof rows_bytes};
    struct text record = {};
    struct text why = {};
    uint64_t was = text_number(record_part(part_row(&tasks, tasks.chosen), 0, 1, 0));
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("TASKS"));
    struct text answer = module_call(TEXT("MANAGER"), built(&ask));
    if (reply_failed(&answer, &why)) {
        panel_say(why);
        return;
    }
    tasks.chosen = 0;
    for (uint64_t row = 1; set_next(&answer, &record); row++) {
        rows_add(&rows, record_part(record, 0, 0, 0));
        for (uint64_t index = 0; index < sizeof shown / sizeof *shown; index++) {
            build_part(&rows, value_mark, record_part(record, shown[index], 0, 0));
        }
        if (was != 0 && text_number(record_part(record, 0, 0, 0)) == was) {
            tasks.chosen = row;
        }
    }
    tasks.words = rows_of(&rows);
}

void panel_lay(void) {
    tasks.x = 12;
    tasks.y = 12;
    tasks.wide = panel.wide - 24;
    tasks.high = panel.high - 60;
    stop.x = 12;
    stop.y = panel.high - 38;
    stop.wide = 110;
    stop.high = 28;
}

void panel_act(struct part *part) {
    if (part == &stop && tasks.chosen > 0) {
        panel_tell(TEXT("STOP "), record_part(part_row(&tasks, tasks.chosen), 0, 1, 0),
                   (struct text){});
    }
    if (part != &tasks) {
        load();
    }
}

// OPEN: what the verb RUNNING runs, in a copy of this module made for the call.
void do_open(const struct request *request, struct builder *reply) {
    uint8_t ask_bytes[32];
    struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
    (void)request;
    panel_add(&tasks, part_list, (struct text){});
    tasks.heads = TEXT("Task\xfd"
                       "Module\xfd"
                       "Account\xfd"
                       "Doing\xfd"
                       "Pages");
    tasks.tabs[0] = 70;
    tasks.tabs[1] = 250;
    tasks.tabs[2] = 360;
    tasks.tabs[3] = 470;
    panel_add(&stop, part_button, TEXT("Stop"));
    if (!panel_open(TEXT("Tasks"), 580, 340, reply)) {
        return;
    }
    load();
    panel_show();
    build_record(&ask, TEXT("TIMER"));
    build_number(&ask, field_mark, parameter_period);
    build_field(&ask, TEXT("EVERY"));
    module_call(TEXT("CORE"), built(&ask));
}

// TIMER: the period has passed.
void do_timer(const struct request *request, struct builder *reply) {
    (void)reply;
    if (text_same(request->module, TEXT("CORE"))) {
        load();
        panel_show();
    }
}
