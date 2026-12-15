// Talks JSON-RPC to `hc connect` and keeps the list of agents waiting for
// an answer: terminals whose status is "blocked".
//
// It reads terminal.list every couple of seconds. (events.subscribe would
// be quicker, but on a plain connection it stops the connection answering
// anything else.) Approve presses Enter in the agent's terminal and deny
// presses Esc, through terminal.keys.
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

typedef struct {
	char     address[48];
	char     title[96];
	char     app[32];
	char     kind[16];
	char     msg[192];
	uint64_t status_ms;   // when this status began
	bool     answered;    // answered from here; waiting for the status to change
} pager_item;

typedef void (*pager_send_fn)(void *ctx, const char *data, size_t size);

typedef struct {
	pager_send_fn send;
	void         *send_ctx;

	pager_item items[PAGER_MAX_ITEMS];
	int        count;        // waiting agents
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

// Asks for the screen text of the agent at index (arrives in screen).
void pager_read_screen(pager *p, int index);

#endif
