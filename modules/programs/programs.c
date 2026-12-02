// Programs (spec section 14, "The first programs"): what is installed, what a module
// may call, bringing one in from the stick and removing one. The list on the left has
// the modules: the account's own, and the system's. The one chosen is told of on the
// right, from its record of the file MODULES. Remove and Bring in are the sentences
// they would be at the terminal, and what must be agreed to is asked at the foot.
#include "declared.h"
#include "parts.h"

static struct part modules, about, remove, name, bring;
static uint8_t read_bytes[1 << 16];
static struct builder known;
static uint64_t own; // how much of what is known is the account's own modules
static uint8_t rows_bytes[1 << 12];
static uint8_t about_bytes[1 << 13];

// Reads the modules there are, and lists them.
static void load(void) {
    struct builder rows = {.bytes = rows_bytes, .capacity = sizeof rows_bytes};
    known = (struct builder){.bytes = read_bytes, .capacity = sizeof read_bytes};
    records_read(TEXT("MODULES"), (struct text){}, &known, nullptr, 0);
    own = known.length;
    if (!records_read(TEXT("MODULES"), TEXT("SYSTEM"), &known, nullptr, 0)) {
        panel_say(TEXT("The modules could not be listed."));
    }
    for (struct text record = {}; records_next(built(&known), &record);) {
        rows_add(&rows, record_part(record, 0, 0, 0));
    }
    modules.words = rows_of(&rows);
    modules.chosen = modules.chosen > part_rows(&modules) ? 0 : modules.chosen;
}

// A row of what is told of the module chosen: what it is about, and what it says.
static void tell(struct builder *rows, struct text what, struct text says) {
    rows_add(rows, what);
    build_part(rows, value_mark, says);
}

// The record of the module chosen, and whether it is one of the account's own.
static struct text chosen_record(void) {
    return set_find(built(&known), part_row(&modules, modules.chosen));
}

static bool chosen_own(void) {
    struct text record = chosen_record();
    return record.length > 0 && record.bytes < known.bytes + own;
}

// Tells of the module chosen: the fields of its record (system/SYSTEM/DICT.MODULES.txt).
static void show(void) {
    struct builder rows = {.bytes = about_bytes, .capacity = sizeof about_bytes};
    struct text record = chosen_record();
    struct text starts = record_part(record, 3, 0, 0);
    about.words = (struct text){};
    about.first = about.chosen = 0;
    if (record.length == 0) {
        return;
    }
    tell(&rows, TEXT("Does"), record_part(record, 1, 0, 0));
    tell(&rows, TEXT("Belongs to"), chosen_own() ? TEXT("this account") : TEXT("the system"));
    tell(&rows, TEXT("Starts"),
         starts.length > 0 ? TEXT("with the system") : TEXT("when it is called"));
    tell(&rows, TEXT("Runs"),
         record_part(record, 9, 0, 0).length > 0 ? TEXT("as a copy for each call")
                                                 : TEXT("as one copy"));
    tell(&rows, TEXT("Size"), record_part(record, 7, 0, 0));
    build_text(&rows, TEXT(" bytes"));
    if (record_part(record, 6, 0, 0).length > 0) {
        tell(&rows, TEXT("Drives"), record_part(record, 6, 0, 0));
    }
    // A module is built with the runtime library there was then: the manager is
    // always built with the one there is now.
    if (!text_same(record_part(record, 8, 0, 0),
                   record_part(set_find(built(&known), TEXT("MANAGER")), 8, 0, 0))) {
        tell(&rows, TEXT("Built with"), TEXT("an older runtime library: COMPILE it again"));
    }
    // What it may call: a module and its operations to a row.
    for (uint64_t value = 1; value == 1 || record_part(record, 5, value, 0).length > 0; value++) {
        struct text uses = record_part(record, 5, value, 0);
        tell(&rows, value == 1 ? TEXT("May call") : (struct text){},
             uses.length > 0 ? uses : TEXT("nothing"));
    }
    // What it answers: the operations' names, which are the first subvalue of each.
    for (uint64_t value = 1; record_part(record, 2, value, 0).length > 0; value++) {
        if (value % 6 == 1) {
            tell(&rows, value == 1 ? TEXT("Answers") : (struct text){}, (struct text){});
        } else {
            build_text(&rows, TEXT(", "));
        }
        build_text(&rows, record_part(record, 2, value, 1));
    }
    about.words = rows_of(&rows);
}

void panel_lay(void) {
    modules.x = remove.x = 12;
    modules.y = about.y = 12;
    modules.wide = 190;
    modules.high = about.high = panel.high - 64;
    about.x = 214;
    about.wide = panel.wide - 226;
    remove.y = name.y = bring.y = panel.high - 40;
    remove.high = name.high = bring.high = 28;
    remove.wide = 190;
    name.x = 214;
    name.wide = 200;
    bring.x = 422;
    bring.wide = 210;
}

void panel_act(struct part *part) {
    struct text chosen = part_row(&modules, modules.chosen);
    struct text typed = {name.typed, name.typed_length};
    if (part == &remove && chosen.length > 0 && !chosen_own()) {
        panel_say(TEXT("That module is the system's: the system account removes it."));
    } else if (part == &remove && chosen.length > 0) {
        panel_tell(TEXT("DELETE CODE "), chosen, (struct text){});
    } else if (part == &bring || (part == &name && panel.opened)) {
        // As at the terminal: the source comes in from the stick, and is compiled.
        if (typed.length == 0) {
            panel_say(TEXT("Type the module's name first: its folder on the stick."));
        } else if (panel_tell(TEXT("COPY OUTSIDE "), typed, TEXT("/ TO SOURCE"))) {
            panel_tell(TEXT("COMPILE "), typed, (struct text){});
        }
    }
    if (part != &modules && part != &name) {
        load();
    }
    show();
}

// OPEN: what the verb PROGRAMS runs, in a copy of this module made for the call.
void do_open(const struct request *request, struct builder *reply) {
    (void)request;
    panel_add(&modules, part_list, (struct text){});
    panel_add(&about, part_list, (struct text){});
    panel_add(&remove, part_button, TEXT("Remove"));
    panel_add(&name, part_line, TEXT("A module on the stick"));
    panel_add(&bring, part_button, TEXT("Bring in from the stick"));
    about.tabs[0] = 100;
    if (!panel_open(TEXT("Programs"), 820, 460, reply)) {
        return;
    }
    load();
    modules.chosen = part_rows(&modules) > 0 ? 1 : 0;
    show();
    panel_show();
}
