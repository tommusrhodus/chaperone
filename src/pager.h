// Talks JSON-RPC to `hc connect` and keeps the list of agents waiting for
// an answer: terminals whose status is "blocked", then agents that finished
// a turn nobody has read yet (status "done" or "idle", turn ahead of
// herdr's `herdr.seen` label), newest first.
//
// It reads terminal.list every couple of seconds. (events.subscribe would
// be quicker, but on a plain connection it stops the connection answering
// anything else.) Approve presses Enter in the agent's terminal and deny
// presses Esc, through terminal.keys; picking from a menu presses arrow
// keys and Enter; a reply to a finished agent goes through terminal.send.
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
	uint32_t list_due_ms;    // when to ask again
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
	jsmntok_t tokens[PAGER_MAX_TOKENS];
} pager;

void pager_init(pager *p, pager_send_fn send, void *ctx);

// Call once `hc connect` is running.
void pager_start(pager *p);

// Call every frame with a millisecond clock: asks for the list when due.
void pager_tick(pager *p, uint32_t now_ms);

// Bytes from `hc connect`.
void pager_data(pager *p, const uint8_t *data, size_t size);

// Answers the waiting agent at index: Enter to approve, Esc to deny.
void pager_answer(pager *p, int index, bool approve);

// Picks option `to` in the menu of the waiting agent at index, whose cursor
// is on `from`: up or down arrows, then Enter, in one request.
void pager_pick(pager *p, int index, int from, int to, const char *label);

// Types text into the finished agent at index and presses Enter.
void pager_reply(pager *p, int index, const char *text);

// Finds the menu nearest the bottom of a screen: a line "❯ N. label" (or
// › or >, inside a box or not) and its numbered neighbours from 1 up.
// Returns false when there's no cursor line or fewer than two options.
bool pager_find_options(const char *screen, pager_options *o);

// Asks for the screen text of the agent at index (arrives in screen).
void pager_read_screen(pager *p, int index);

#endif
