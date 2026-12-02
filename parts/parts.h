// The parts programs are made of (spec section 14, "Parts"), so that they look and
// behave alike: a button, a list that scrolls, a line to type in, a tick box and a
// menu, and plain words beside them. This library is compiled only into modules whose
// declarations say "with: PARTS".
//
// A program built from parts has one window, the panel. It says what its parts are
// and where, and is told when one is acted on; the library draws them, with the
// drawing instructions the display module has for anything, at the sizes the display
// module's settings give, and takes the pointer and the keyboard for them. For that it has the
// module's operations POINTER, KEY, RESIZED, CLOSED and CLOSING, which the module's declaration
// lists as any other's does; and SHOWN, which says what the window shows, a record to a part, for
// whoever would read a window and not look at it: a test does. Along the window's foot the library
// shows what the system last said to a sentence the program had carried out, and asks there for a
// yes when one is needed.
#ifndef PARTS_H
#define PARTS_H

#include "module.h"

enum part_kind { part_words, part_button, part_tick, part_line, part_list, part_menu };

constexpr uint64_t part_typed_room = 96; // the most bytes a line to type in holds
constexpr uint64_t part_tabs = 6;        // the most columns a list has after its first

struct part {
    enum part_kind kind;
    int64_t x, y, wide, high; // where it is in the window: the program says, in panel_lay
    // What it says. For words, a button and a tick box, just that; for a line, what it
    // shows while nothing is typed; for a list or a menu, its rows, a field to a row
    // (see rows_add), and a list's row may have values, which are its columns.
    struct text words;
    struct text heads;       // a list's headings, a value to a column; none if empty
    int64_t tabs[part_tabs]; // where a list's columns after the first begin, from its left
    bool mono;               // a list's rows are in the fixed-width font, and closer
    bool quiet;              // words are shown dimmer
    bool secret;             // a line shows a star for each character typed
    bool hidden;             // it is not shown, and nothing acts on it
    bool ticked;             // a tick box's tick
    uint64_t chosen;         // the row of a list or a menu that is chosen, from 1; 0 for none
    uint64_t first;          // how many of a list's rows are above the first one shown
    uint8_t typed[part_typed_room]; // what has been typed into a line,
    uint64_t typed_length;
    uint64_t cursor; // and where in it the next character goes
};

constexpr uint64_t panel_parts = 24;

struct panel {
    uint64_t window;
    int64_t wide, high; // the room the parts have: the window's, less its foot
    struct part *parts[panel_parts];
    uint64_t count;
    struct part *keys; // the line or the list the keyboard is for
    struct part *held; // the button the pointer is pressed on
    struct part *open; // the menu that is open
    bool opened;       // what was acted on was a list's chosen row pressed again, or Enter
    bool asking;       // the foot asks for a yes, to a sentence that destroys something
    bool failed;       // the last sentence carried out did not work
};
extern struct panel panel;

// What the program itself has. panel_lay places its parts for the room there is now.
// panel_act is called when a part has been acted on: a button pressed and let go, a
// tick changed, a row chosen, a line typed in; or, with no part, when a sentence the
// foot asked about has been agreed to and carried out. The window is drawn after it.
void panel_lay(void);
void panel_act(struct part *part);

// Makes a part of the panel one of a kind, saying what it says.
void panel_add(struct part *part, enum part_kind kind, struct text words);
// Opens the panel's window, with room of about this size for the parts. If it cannot
// be opened, the reply to the request in hand says why, this copy of the module is
// ended, and false is returned.
bool panel_open(struct text title, int64_t wide, int64_t high, struct builder *reply);
// Sends the display module everything the window shows.
void panel_show(void);
// Has the shared reader carry out a sentence, as if it were typed at the terminal,
// and shows at the foot what came of it. The sentence is given as pieces, put one
// after another as they are. Returns whether it worked. If the sentence must be agreed
// to first, the foot asks, and nothing has happened yet.
bool panel_tell(struct text first, struct text second, struct text third);
// Shows words at the foot.
void panel_say(struct text words);

// Rows, for a list or a menu, written into memory the program owns: rows_add begins
// the next row with its first column, and build_part with a value mark adds each
// further column. rows_of is what a part's words are then set to.
void rows_add(struct builder *rows, struct text column);
struct text rows_of(const struct builder *rows);
uint64_t part_rows(const struct part *part);
struct text part_row(const struct part *part, uint64_t row);

// Reads records of a file the storage engine keeps, the account's own or, if owner
// says, another account's, onto the end of a set in memory the program owns; a record
// whose identifier the set has already is left out. With no place, every record is
// read. With one, the records are read a portion at a time, of about as many records
// as portion says: those that begin at the place, which is 0 for the first, and the
// place is left where the next begin, or 0 if there are no more. Returns false if the
// file could not be read.
bool records_read(struct text file, struct text owner, struct builder *kept, uint64_t *place,
                  uint64_t portion);
// Goes through a set's records in the order of their identifiers: numbers by their
// size, anything else by its letters. Given no record, it gives the first; given one,
// the one that comes after it. Returns false when there is none.
bool records_next(struct text set, struct text *record);

#endif
