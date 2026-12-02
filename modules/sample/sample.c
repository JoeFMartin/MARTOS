// A sample of the parts programs are made of (spec section 14, "Parts"): one of each,
// in a window, to try them and to test the library with. Pressing the button counts,
// the words at the top say what was acted on last, and Ask shows how the foot asks
// for a yes to a sentence that destroys something: here, a file made for the purpose.
#include "declared.h"
#include "parts.h"

static struct part said, button, tick, line, list, menu, ask;
static uint8_t said_bytes[160];
static uint64_t presses;

void panel_lay(void) {
    said.x = button.x = tick.x = line.x = list.x = 12;
    said.y = 12;
    said.wide = panel.wide - 24;
    said.high = button.high = tick.high = line.high = menu.high = 28;
    button.y = tick.y = menu.y = 48;
    button.wide = 110;
    tick.x = 134;
    tick.wide = 130;
    menu.x = 276;
    menu.wide = 100;
    ask.x = 388;
    ask.y = 48;
    ask.wide = 60;
    ask.high = 28;
    line.y = 84;
    line.wide = panel.wide - 24;
    list.y = 120;
    list.wide = panel.wide - 24;
    list.high = panel.high - 132;
}

void panel_act(struct part *part) {
    struct builder words = {.bytes = said_bytes, .capacity = sizeof said_bytes};
    if (part == &button) {
        build_record(&words, TEXT("The button has been pressed "));
        build_count(&words, ++presses, TEXT("time"), (struct text){});
    } else if (part == &tick) {
        build_record(&words, tick.ticked ? TEXT("The box is ticked") : TEXT("The box is clear"));
    } else if (part == &line) {
        build_record(&words, panel.opened ? TEXT("Entered: ") : TEXT("Typed: "));
        build_text(&words, (struct text){line.typed, line.typed_length});
    } else if (part == &list) {
        build_record(&words, panel.opened ? TEXT("Opened: ") : TEXT("Chosen: "));
        build_text(&words, record_part(part_row(&list, list.chosen), 0, 1, 0));
    } else if (part == &menu) {
        build_record(&words, TEXT("The menu says "));
        build_text(&words, part_row(&menu, menu.chosen));
    } else if (part == &ask) {
        // A file is made, and the sentence that deletes it must be agreed to: the foot asks.
        build_record(&words, TEXT("Asked"));
        panel_tell(TEXT("CREATE SAMPLED"), (struct text){}, (struct text){});
        panel_tell(TEXT("DELETE SAMPLED"), (struct text){}, (struct text){});
    } else {
        build_record(&words, TEXT("Agreed, and carried out"));
    }
    said.words = rows_of(&words);
}

// OPEN: what the verb SAMPLE runs, in a copy of this module made for the call.
void do_open(const struct request *request, struct builder *reply) {
    static uint8_t rows_bytes[1 << 10];
    struct builder rows = {.bytes = rows_bytes, .capacity = sizeof rows_bytes};
    (void)request;
    panel_add(&said, part_words, TEXT("Press, tick, type and choose."));
    panel_add(&button, part_button, TEXT("Press"));
    panel_add(&tick, part_tick, TEXT("A tick box"));
    panel_add(&line, part_line, TEXT("A line to type in"));
    panel_add(&list, part_list, (struct text){});
    panel_add(&menu, part_menu,
              TEXT("First\xfe"
                   "Second\xfe"
                   "Third"));
    panel_add(&ask, part_button, TEXT("Ask"));
    menu.chosen = 1;
    list.heads = TEXT("Row\xfd"
                      "Its square");
    list.tabs[0] = 120;
    for (uint64_t row = 1; row <= 40; row++) {
        uint8_t digits[16];
        struct builder number = {.bytes = digits, .capacity = sizeof digits};
        build_record(&number, TEXT("Row "));
        build_number(&number, 0, row);
        rows_add(&rows, rows_of(&number));
        build_number(&rows, value_mark, row * row);
    }
    list.words = rows_of(&rows);
    if (!panel_open(TEXT("Sample"), 460, 360, reply)) {
        return;
    }
    panel_show();
}
