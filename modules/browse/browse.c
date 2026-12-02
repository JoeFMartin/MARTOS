// Files (spec section 14, "The first programs"): the account's files, then a file's
// records, then a record's fields. The list on the left has the files, or the records
// of the file opened, a portion at a time (the parameter PORTION says about how many); a record
// chosen has its fields shown on the right, each by the name the file's dictionary gives it.
// Opening a record opens the editor on it, by the sentence EDIT, as it would be typed.
#include "declared.h"
#include "parts.h"

static struct part back, open, more, path, left, fields;
static uint8_t account_bytes[32];
static struct text account;
static uint8_t file_bytes[64];
static struct text file; // the file whose records are shown; none while the files are
static uint64_t next;    // where the file's next records begin, if it has more
static uint8_t read_bytes[1 << 17];
static uint8_t names_bytes[1 << 14]; // the file's dictionary
static struct builder names;
static uint8_t left_bytes[1 << 15];
static uint8_t fields_bytes[1 << 15];
static uint8_t path_bytes[96];

// Adds text to a row with its marks put as people read them: so much of it.
static void flat(struct builder *rows, struct text text, uint64_t most) {
    for (uint64_t at = 0; at < text.length && at < most; at++) {
        build_text(rows, text.bytes[at] == field_mark      ? TEXT("    ")
                         : text.bytes[at] == value_mark    ? TEXT(", ")
                         : text.bytes[at] == subvalue_mark ? TEXT(" / ")
                                                           : (struct text){text.bytes + at, 1});
    }
}

// Shows what the top of the window says: the file opened, and what can be done.
static void head(void) {
    struct builder words = {.bytes = path_bytes, .capacity = sizeof path_bytes};
    build_record(&words, file.length > 0 ? file : TEXT("The files of "));
    build_text(&words, file.length > 0 ? (struct text){} : account);
    path.words = rows_of(&words);
    back.hidden = fields.hidden = file.length == 0;
    more.hidden = next == 0;
    open.words = file.length > 0 ? TEXT("Edit") : TEXT("Open");
    left.heads = file.length > 0 ? TEXT("Record\xfd"
                                        "Holds")
                                 : TEXT("File\xfd"
                                        "Kind");
    left.tabs[0] = file.length > 0 ? 90 : 240;
    left.chosen = left.first = 0;
    fields.words = (struct text){};
    panel_lay();
}

// Lists the account's files: the storage engine gives an account its own, each named
// by the account, a space and the file.
static void list_files(void) {
    struct builder kept = {.bytes = read_bytes, .capacity = sizeof read_bytes};
    struct builder rows = {.bytes = left_bytes, .capacity = sizeof left_bytes};
    file.length = 0;
    next = 0;
    if (!records_read(TEXT("FILES"), TEXT("SYSTEM"), &kept, nullptr, 0)) {
        panel_say(TEXT("The files could not be listed."));
    }
    for (struct text record = {}; records_next(built(&kept), &record);) {
        struct text name = record_part(record, 0, 0, 0);
        if (name.length > account.length + 1 && name.bytes[account.length] == ' ' &&
            text_same((struct text){name.bytes, account.length}, account)) {
            rows_add(&rows, (struct text){name.bytes + account.length + 1,
                                          name.length - account.length - 1});
            build_part(&rows, value_mark, record_part(record, 2, 0, 0));
        }
    }
    left.words = rows_of(&rows);
    head();
}

// Lists records of a file: those that begin at a place in it.
static void list_records(struct text name, uint64_t from) {
    struct builder kept = {.bytes = read_bytes, .capacity = sizeof read_bytes};
    struct builder rows = {.bytes = left_bytes, .capacity = sizeof left_bytes};
    uint8_t dictionary[80];
    struct builder named = {.bytes = dictionary, .capacity = sizeof dictionary};
    uint64_t place = from;
    if (!records_read(name, (struct text){}, &kept, &place, parameter_portion)) {
        panel_say(TEXT("That file could not be read."));
        return;
    }
    file = (struct text){file_bytes, name.length < sizeof file_bytes ? name.length : 0};
    if (name.bytes != file_bytes) {
        memcpy(file_bytes, name.bytes, file.length);
    }
    next = place;
    // A file's dictionary is the file DICT. and its name; a dictionary's is DICT.DICT.
    bool dictionary_itself =
        file.length > 5 && text_same((struct text){file.bytes, 5}, TEXT("DICT."));
    build_record(&named, TEXT("DICT."));
    build_text(&named, dictionary_itself ? TEXT("DICT") : file);
    names = (struct builder){.bytes = names_bytes, .capacity = sizeof names_bytes};
    records_read(rows_of(&named), (struct text){}, &names, nullptr, 0);
    for (struct text record = {}; records_next(built(&kept), &record);) {
        rows_add(&rows, record_part(record, 0, 0, 0));
        build_part(&rows, value_mark, (struct text){});
        flat(&rows, record_raw(record), 120);
    }
    left.words = rows_of(&rows);
    head();
    panel_say(next != 0 ? TEXT("There are more records: More shows the next.") : (struct text){});
}

// Shows the fields of the record chosen, read afresh, each by its name if it has one.
static void show_record(void) {
    static uint8_t ask_bytes[256];
    struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};
    struct builder rows = {.bytes = fields_bytes, .capacity = sizeof fields_bytes};
    struct text record = {};
    struct text why = {};
    build_record(&ask, TEXT("READ"));
    build_field(&ask, file);
    build_field(&ask, record_part(part_row(&left, left.chosen), 0, 1, 0));
    struct text answer = module_call(TEXT("STORAGE"), built(&ask));
    if (reply_failed(&answer, &why) || !set_next(&answer, &record)) {
        fields.words = (struct text){};
        return;
    }
    uint64_t count = 0;
    for (uint64_t at = 0; at < record.length; at++) {
        count += record.bytes[at] == field_mark ? 1 : 0;
    }
    for (uint64_t field = 1; field <= count; field++) {
        struct text name = {};
        struct text entry = {};
        for (struct text rest = built(&names); name.length == 0 && set_next(&rest, &entry);) {
            if (record_part(entry, 1, 0, 0).length > 0 &&
                text_number(record_part(entry, 1, 0, 0)) == field) {
                name = record_part(entry, 0, 0, 0);
            }
        }
        rows_add(&rows, name.length > 0 ? name : TEXT("Field "));
        if (name.length == 0) {
            build_number(&rows, 0, field);
        }
        build_part(&rows, value_mark, (struct text){});
        flat(&rows, record_part(record, field, 0, 0), 400);
    }
    fields.words = rows_of(&rows);
    fields.first = fields.chosen = 0;
}

void panel_lay(void) {
    back.x = left.x = 12;
    back.y = path.y = open.y = more.y = 12;
    back.wide = open.wide = more.wide = 80;
    back.high = path.high = open.high = more.high = 28;
    path.x = file.length > 0 ? 104 : 12;
    path.wide = panel.wide - path.x - 196;
    more.x = panel.wide - 184;
    open.x = panel.wide - 92;
    left.y = fields.y = 52;
    left.high = fields.high = panel.high - 64;
    left.wide = file.length > 0 ? 330 : panel.wide - 24;
    fields.x = 354;
    fields.wide = panel.wide - 366;
}

void panel_act(struct part *part) {
    struct text row = record_part(part_row(&left, left.chosen), 0, 1, 0);
    bool opens = part == &open || (part == &left && panel.opened);
    if (part == &back || part == nullptr) {
        list_files();
    } else if (part == &more) {
        list_records(file, next);
    } else if (file.length == 0 && opens && row.length > 0) {
        if (text_same(record_part(part_row(&left, left.chosen), 0, 2, 0), TEXT("RAW"))) {
            panel_say(TEXT("A raw file holds bytes, not fields: its records are not shown."));
        } else {
            list_records(row, 0);
        }
    } else if (file.length > 0 && part == &left) {
        show_record();
    }
    if (file.length > 0 && opens && left.chosen > 0 && part != &more) {
        static uint8_t line_bytes[200];
        struct builder line = {.bytes = line_bytes, .capacity = sizeof line_bytes};
        build_record(&line, TEXT("EDIT "));
        build_text(&line, file);
        panel_tell(rows_of(&line), TEXT(" "), record_part(part_row(&left, left.chosen), 0, 1, 0));
    }
}

// OPEN: what the verb BROWSE runs, in a copy of this module made for the call.
void do_open(const struct request *request, struct builder *reply) {
    account =
        (struct text){account_bytes,
                      request->account.length < sizeof account_bytes ? request->account.length : 0};
    memcpy(account_bytes, request->account.bytes, account.length);
    panel_add(&left, part_list, (struct text){});
    panel_add(&fields, part_list, (struct text){});
    panel_add(&back, part_button, TEXT("Back"));
    panel_add(&path, part_words, (struct text){});
    panel_add(&more, part_button, TEXT("More"));
    panel_add(&open, part_button, TEXT("Open"));
    fields.heads = TEXT("Name\xfd"
                        "Value");
    fields.tabs[0] = 150;
    if (!panel_open(TEXT("Files"), 860, 460, reply)) {
        return;
    }
    list_files();
    panel_show();
}
