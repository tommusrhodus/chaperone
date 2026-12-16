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
#define PAGER_MAX_OPTIONS 9
#define PAGER_OPTION_SIZE 96
#define PAGER_WATCH_LINE  (8 * 1024)   // longer event lines just mean "ask again"
#define PAGER_SUGGESTION  160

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

// A numbered menu on an agent's screen, like Claude Code's
// "❯ 1. Yes / 2. No": the options, and the one the cursor is on.
typedef struct {
	int    count;       // 0: none found
	int    cursor;      // 0-based
	size_t start;       // where the menu's first line starts in the screen text
	char   label[PAGER_MAX_OPTIONS][PAGER_OPTION_SIZE];
} pager_options;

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
	uint32_t list_due_ms;    // the soonest it asks again
	bool     watching;       // events arrive, so it asks only when told to
	bool     list_wanted;    // an event said the list changed
	bool     watch_refused;  // events.subscribe answered with an error
	int  keys_id;
	int  read_id;

	char note[128];          // last result to show briefly
	int  note_serial;        // goes up with each new note

	char screen[PAGER_SCREEN_SIZE];  // terminal.read text for the peek view
	char screen_of[48];              // whose screen it is
	int  screen_serial;              // goes up with each new screen

	char      line[PAGER_LINE_SIZE];
	size_t    line_len;
	bool      line_too_long;
	char      watch_line[PAGER_WATCH_LINE];
	size_t    watch_len;
	bool      watch_too_long;
	jsmntok_t tokens[PAGER_MAX_TOKENS];
} pager;

void pager_init(pager *p, pager_send_fn send, void *ctx);

// Call once `hc connect` is running.
void pager_start(pager *p);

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

// Types text into the finished agent at index and presses Enter.
void pager_reply(pager *p, int index, const char *text);

// Sends what's in the finished agent's input box, its suggested reply
// (shown as text, for the note): Right to accept it, then Enter.
void pager_accept(pager *p, int index, const char *text);

// The text in Claude Code's input box at the bottom of a screen: what
// follows "❯ " between the last two rules. A suggested reply and a draft
// typed at the Mac read the same here. Returns false when the box is empty
// or missing; start is where the box's top rule starts in the screen.
bool pager_find_suggestion(const char *screen, char *out, size_t cap, size_t *start);

// Finds the menu nearest the bottom of a screen: a line "❯ N. label" (or
// › or >, inside a box or not) and its numbered neighbours from 1 up.
// Returns false when there's no cursor line or fewer than two options.
bool pager_find_options(const char *screen, pager_options *o);

// Asks for the screen text of the agent at index (arrives in screen).
void pager_read_screen(pager *p, int index);

#endif
