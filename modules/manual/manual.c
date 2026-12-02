// Help (spec section 14, "The first programs"): the topics of the guide, to read and
// to search. The topics are the records of the file GUIDE: the account's own, and the
// system's that the account has none of its own for, as the verb HELP has them. The
// list on the left has the topics that hold what is typed in the line above it, all
// of them while nothing is; the one chosen is shown on the right, a line to a line.
#include "declared.h"
#include "parts.h"

static struct part search, topics, lines;
static uint8_t guide_bytes[1 << 16];
static struct builder guide;
static uint8_t rows_bytes[1 << 12];

// Says whether text has these words somewhere in it, capitals or not.
static bool has(struct text text, struct text words) {
    for (uint64_t at = 0; at + words.length <= text.length; at++) {
        uint64_t same = 0;
        while (same < words.length &&
               (text.bytes[at + same] | 0x20) == (words.bytes[same] | 0x20)) {
            same++;
        }
        if (same == words.length) {
            return true;
        }
    }
    return false;
}

// Shows the topic chosen.
static void show(void) {
    lines.words = record_raw(set_find(built(&guide), part_row(&topics, topics.chosen)));
    lines.first = 0;
    lines.chosen = 0;
}

// Lists the topics that hold what is typed in the search line, and shows the first.
static void find(void) {
    struct builder rows = {.bytes = rows_bytes, .capacity = sizeof rows_bytes};
    uint64_t count = 0;
    topics.chosen = 0;
    for (struct text record = {}; records_next(built(&guide), &record);) {
        if (has(record, (struct text){search.typed, search.typed_length})) {
            rows_add(&rows, record_part(record, 0, 0, 0));
            count++;
            // The topic to begin with is START, where it is among them.
            if (text_same(record_part(record, 0, 0, 0), TEXT("START"))) {
                topics.chosen = count;
            }
        }
    }
    topics.words = rows_of(&rows);
    topics.chosen = topics.chosen > 0 ? topics.chosen : count > 0 ? 1 : 0;
    topics.first = 0;
    show();
}

void panel_lay(void) {
    search.x = topics.x = 12;
    search.y = 12;
    search.wide = topics.wide = 150;
    search.high = 28;
    topics.y = 48;
    topics.high = panel.high - 60;
    lines.x = 174;
    lines.y = 12;
    lines.wide = panel.wide - 186;
    lines.high = panel.high - 24;
}

void panel_act(struct part *part) {
    if (part == &search) {
        find();
    } else if (part == &topics) {
        show();
    }
}

// OPEN: what the verb MANUAL runs, in a copy of this module made for the call.
void do_open(const struct request *request, struct builder *reply) {
    (void)request;
    panel_add(&topics, part_list, (struct text){});
    panel_add(&search, part_line, TEXT("Search"));
    panel_add(&lines, part_list, (struct text){});
    lines.mono = true;
    if (!panel_open(TEXT("Help"), 940, 480, reply)) {
        return;
    }
    guide = (struct builder){.bytes = guide_bytes, .capacity = sizeof guide_bytes};
    records_read(TEXT("GUIDE"), (struct text){}, &guide, nullptr, 0);
    if (!records_read(TEXT("GUIDE"), TEXT("SYSTEM"), &guide, nullptr, 0)) {
        panel_say(TEXT("The guide could not be read."));
    }
    find();
    panel_show();
}
