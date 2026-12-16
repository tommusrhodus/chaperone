// Talks JSON-RPC to `hc connect` and keeps the list of agents waiting for
// an answer: terminals whose status is "blocked", then agents that finished
// a turn nobody has read yet (status "done" or "idle", turn ahead of
// herdr's `herdr.seen` label), newest first.
//
// A second `hc connect`, on the SSH watch channel, runs events.subscribe
// (which leaves that connection carrying nothing else), and terminal.list
// is read on the first connection only when an event says something that
// matters changed. Without the watch channel it reads terminal.list every
// couple of seconds instead. Approve presses Enter in the agent's terminal
// and deny presses Esc, through terminal.keys; picking from a menu presses
// arrow keys and Enter; a reply to a finished agent goes through
// terminal.send; accepting its suggested reply presses Right, then Enter.
#ifndef PAGER_H
#define PAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef JSMN_H
#define JSMN_HEADER   // declarations only; pager.c holds the parser
#include "jsmn.h"
#endif

#define PAGER_MAX_ITEMS  32
#define PAGER_LINE_SIZE  (256 * 1024)
#define PAGER_MAX_TOKENS 16384
#define PAGER_SCREEN_SIZE (32 * 1024)
#define PAGER_WATCH_LINE  (8 * 1024)   // longer event lines just mean "ask again"

// What the watch channel sends once its `hc connect` runs.
#define PAGER_WATCH_REQUEST "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"events.subscribe\",\"params\":{}}\n"

typedef struct {
	char     address[48];
	char     title[96];
	char     app[32];
	char     kind[16];
	char     msg[192];
	uint64_t status_ms;   // when this status began
	uint64_t turn;        // goes up each time the status leaves "working"
	bool     finished;    // finished a turn and waits for a reply; not blocked
	bool     answered;    // answered from here; waiting for the status to change
} pager_item;

typedef enum { NOTE_YES, NOTE_NO, NOTE_BAD } pager_note_kind;

typedef struct { size_t len; bool too_long; } pager_line;   // a line that's still arriving

typedef void (*pager_send_fn)(void *ctx, const char *data, size_t size);

typedef struct {
	pager_send_fn send;
	void         *send_ctx;

	pager_item items[PAGER_MAX_ITEMS];
	int        count;        // listed agents: blocked ones first, then finished ones
	int        agents;       // live terminals that report a status
	bool       have_list;

	int  next_id;
	int      list_id;        // terminal.list in flight, or 0
	uint32_t list_asked_ms;  // when it last asked
	bool     watching;       // events arrive, so it asks only when told to
	bool     list_wanted;    // an event said the list changed
	bool     watch_refused;  // events.subscribe answered with an error
	int  keys_id;            // an answer in flight, or 0
	char keys_to[48];        // and the agent it's for
	int  read_id;

	char note[128];          // last result to show briefly
	pager_note_kind note_kind;
	int  note_serial;        // goes up with each new note

	char screen[PAGER_SCREEN_SIZE];  // terminal.read text for the peek view
	char screen_of[48];              // whose screen it is
	int  screen_serial;              // goes up with each new screen

	pager_line got, watch_got;

	// pager_init doesn't clear these.
	char      line[PAGER_LINE_SIZE];
	char      watch_line[PAGER_WATCH_LINE];
	jsmntok_t tokens[PAGER_MAX_TOKENS];
} pager;

void pager_init(pager *p, pager_send_fn send, void *ctx);

// Call once `hc connect` is running.
void pager_start(pager *p, uint32_t now_ms);

// Call every frame with a millisecond clock: asks for the list when due.
// watching: the watch channel runs (ssh_watching), so ask only on events.
void pager_tick(pager *p, uint32_t now_ms, bool watching);

// Bytes from `hc connect`.
void pager_data(pager *p, const uint8_t *data, size_t size);

// Bytes from the watch channel's `hc connect`.
void pager_watch_data(pager *p, const uint8_t *data, size_t size);

// Answers the waiting agent at index: Enter to approve, Esc to deny.
void pager_answer(pager *p, int index, bool approve);

// Picks option `to` in the menu of the waiting agent at index, whose cursor
// is on `from`: up or down arrows, then Enter, in one request.
void pager_pick(pager *p, int index, int from, int to, const char *label);

// Types "yes" or "no" into the finished agent at index and presses Enter.
void pager_reply(pager *p, int index, bool yes);

// Sends what's in the finished agent's input box, its suggested reply
// (shown as text, for the note): Right to accept it, then Enter.
void pager_accept(pager *p, int index, const char *text);

// Asks for the screen text of the agent at index (arrives in screen).
void pager_read_screen(pager *p, int index);

#endif
