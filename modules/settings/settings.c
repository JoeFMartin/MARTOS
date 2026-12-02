// Settings (spec section 14, "The first programs"): the looks, the size of text, the
// keyboard, how the system starts, and the accounts, as controls over the parameters.
// Each control shows what a parameter is now, and changing it is the sentence that
// would set it at the terminal: so only the system account changes them here too, and
// any other is told so at the foot. An account is made, or given a password, by a
// write to the file ACCOUNTS, which the accounts module serves.
#include "declared.h"
#include "parts.h"

static struct part looks_label, looks, size_label, size, keys_label, keys, desktop, restart;
static struct part accounts_label, accounts, name, password, add, note;
static uint8_t request_bytes[512];
static uint8_t keys_bytes[1 << 10];
static uint8_t accounts_bytes[1 << 12];

// Chooses the row of a menu that says this; none, if no row does.
static void choose(struct part *menu, struct text says) {
    menu->chosen = 0;
    for (uint64_t row = 1; row <= part_rows(menu); row++) {
        if (text_same(part_row(menu, row), says)) {
            menu->chosen = row;
        }
    }
}

// Reads what the controls show: the parameters, the keyboard layouts and the accounts.
static void load(void) {
    static uint8_t read_bytes[1 << 15];
    struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
    struct builder read = {.bytes = read_bytes, .capacity = sizeof read_bytes};
    struct builder rows = {.bytes = keys_bytes, .capacity = sizeof keys_bytes};
    struct text record = {};
    rows_add(&rows, TEXT("US")); // the layout the keyboard's driver has built in
    records_read(TEXT("KEYBOARDS"), TEXT("SYSTEM"), &read, nullptr, 0);
    for (struct text rest = built(&read); set_next(&rest, &record);) {
        rows_add(&rows, record_part(record, 0, 0, 0));
    }
    keys.words = rows_of(&rows);
    build_record(&ask, TEXT("READ"));
    build_field(&ask, TEXT("PARAMETERS"));
    build_field(&ask, TEXT("DISPLAY.BACKGROUND\xfd"
                           "DISPLAY.SIZE\xfd"
                           "DISPLAY.GROUND\xfd"
                           "HID.LAYOUT"));
    struct text answer = module_call(TEXT("PARAMETERS"), built(&ask));
    struct text ground = record_part(set_find(answer, TEXT("DISPLAY.BACKGROUND")), 1, 0, 0);
    choose(&looks, text_same(ground, TEXT("0C0F14"))   ? TEXT("Dark")
                   : text_same(ground, TEXT("F4F5F7")) ? TEXT("Light")
                                                       : (struct text){});
    choose(&size, record_part(set_find(answer, TEXT("DISPLAY.SIZE")), 1, 0, 0));
    choose(&keys, record_part(set_find(answer, TEXT("HID.LAYOUT")), 1, 0, 0));
    desktop.ticked =
        text_same(record_part(set_find(answer, TEXT("DISPLAY.GROUND")), 1, 0, 0), TEXT("DESKTOP"));
    rows = (struct builder){.bytes = accounts_bytes, .capacity = sizeof accounts_bytes};
    ask.length = 0;
    build_record(&ask, TEXT("SCAN"));
    build_field(&ask, TEXT("ACCOUNTS"));
    answer = module_call(TEXT("ACCOUNTS"), built(&ask));
    struct text why = {};
    for (bool failed = reply_failed(&answer, &why); !failed && set_next(&answer, &record);) {
        rows_add(&rows, record_part(record, 0, 0, 0));
        build_part(&rows, value_mark,
                   record_part(record, 1, 0, 0).length > 0 ? TEXT("has a password")
                                                           : TEXT("has no password"));
    }
    accounts.words = rows_of(&rows);
}

// Places a menu and the words that say what it is for, on a row of their own.
static void lay_row(struct part *label, struct part *menu, int64_t row) {
    label->x = 16;
    menu->x = 150;
    label->y = menu->y = 16 + 36 * row;
    label->wide = 130;
    menu->wide = 160;
    label->high = menu->high = 28;
}

void panel_lay(void) {
    lay_row(&looks_label, &looks, 0);
    lay_row(&size_label, &size, 1);
    lay_row(&keys_label, &keys, 2);
    desktop.x = accounts_label.x = 340;
    desktop.y = 16;
    desktop.wide = accounts_label.wide = restart.wide = 220;
    desktop.high = accounts_label.high = restart.high = 28;
    restart.x = 340;
    restart.y = 52;
    accounts_label.x = accounts.x = name.x = note.x = 16;
    accounts_label.y = 130;
    accounts.y = 160;
    accounts.wide = note.wide = panel.wide - 32;
    accounts.high = panel.high - 160 - 76;
    name.y = password.y = add.y = panel.high - 68;
    name.wide = password.wide = 170;
    name.high = password.high = add.high = note.high = 28;
    password.x = 194;
    add.x = 372;
    add.wide = 220;
    note.y = panel.high - 34;
}

void panel_act(struct part *part) {
    if (part == &looks) {
        panel_tell(looks.chosen == 1 ? TEXT("DARK") : TEXT("LIGHT"), (struct text){},
                   (struct text){});
    } else if (part == &size) {
        panel_tell(TEXT("SET PARAMETERS DISPLAY.SIZE VALUE TO "), part_row(&size, size.chosen),
                   (struct text){});
    } else if (part == &keys) {
        panel_tell(TEXT("SET PARAMETERS HID.LAYOUT VALUE TO "), part_row(&keys, keys.chosen),
                   (struct text){});
    } else if (part == &desktop) {
        if (panel_tell(desktop.ticked ? TEXT("DESKTOP") : TEXT("TERMINAL"), (struct text){},
                       (struct text){})) {
            panel_say(TEXT("The system starts that way from the next start on."));
        }
    } else if (part == &restart) {
        panel_tell(TEXT("RESTART"), (struct text){}, (struct text){});
    } else if (part == &add || (part == &password && panel.opened)) {
        struct builder ask = {.bytes = request_bytes, .capacity = sizeof request_bytes};
        struct text why = {};
        build_record(&ask, TEXT("WRITE"));
        build_field(&ask, TEXT("ACCOUNTS"));
        build_record(&ask, (struct text){name.typed, name.typed_length});
        build_field(&ask, (struct text){password.typed, password.typed_length});
        struct text answer =
            name.typed_length > 0 ? module_call(TEXT("ACCOUNTS"), built(&ask)) : (struct text){};
        if (name.typed_length == 0) {
            panel_say(TEXT("Type the account's name first."));
        } else if (reply_failed(&answer, &why)) {
            panel_say(why);
            panel.failed = true;
        } else {
            panel_say(TEXT("The account is there, with that password."));
            name.typed_length = name.cursor = password.typed_length = password.cursor = 0;
        }
    } else if (part != nullptr) {
        return; // typing a name, or choosing an account, changes nothing yet
    }
    load();
}

// OPEN: what the verb SETTINGS runs, in a copy of this module made for the call.
void do_open(const struct request *request, struct builder *reply) {
    panel_add(&looks_label, part_words, TEXT("Looks"));
    panel_add(&size_label, part_words, TEXT("Size of text"));
    panel_add(&keys_label, part_words, TEXT("Keyboard"));
    panel_add(&desktop, part_tick, TEXT("Start to the desktop"));
    panel_add(&restart, part_button, TEXT("Restart the system"));
    panel_add(&accounts_label, part_words, TEXT("Accounts"));
    panel_add(&accounts, part_list, (struct text){});
    panel_add(&name, part_line, TEXT("An account's name"));
    panel_add(&password, part_line, TEXT("Its password"));
    panel_add(&add, part_button, TEXT("Add, or set the password"));
    panel_add(&note, part_words,
              text_same(request->account, TEXT("SYSTEM"))
                  ? (struct text){}
                  : TEXT("The system account changes these: at the terminal, ENTER SYSTEM, "
                         "then SETTINGS."));
    panel_add(&looks, part_menu,
              TEXT("Dark\xfe"
                   "Light"));
    panel_add(&size, part_menu,
              TEXT("12\xfe"
                   "14\xfe"
                   "16\xfe"
                   "18\xfe"
                   "20\xfe"
                   "24"));
    panel_add(&keys, part_menu, (struct text){});
    note.quiet = true;
    password.secret = true;
    accounts.tabs[0] = 200;
    if (!panel_open(TEXT("Settings"), 620, 420, reply)) {
        return;
    }
    load();
    panel_show();
}
