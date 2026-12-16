// Talks JSON-RPC to `hc connect` and keeps the list of agents waiting for
// an answer. In order: terminals whose status is "blocked", longest wait
// first; those that need a sign-in at the Mac; agents that finished a turn
// nobody has read yet (status "done" or "idle", turn ahead of herdr's
// `herdr.seen` label), newest first; and the ones answered from here.
//
// An answer is held for a moment before it's sent, so it can be undone.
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
	char     tool[16];    // for a permission: what it wants to use, like "Bash", or ""
	char     msg[512];    // the command or path for a tool, or the question
	bool     cut;         // msg isn't all of it
	int      options;     // a question's answers, if it listed them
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
	int        count;
	int        agents;       // live terminals that report a status
	bool       have_list;
	int        arrivals;     // goes up when an agent starts waiting for an answer
	uint64_t   newest_ms;    // the latest status_ms seen on any agent
	int        news;         // goes up when that changes after the first list

	uint32_t now_ms;         // pager_tick's clock
	int  next_id;
	int      list_id;        // terminal.list in flight, or 0
	uint32_t list_asked_ms;  // when it last asked
	bool     watching;       // events arrive, so it asks only when told to
	bool     list_wanted;    // an event said the list changed
	bool     watch_refused;  // events.subscribe answered with an error
	int  keys_id;            // an answer in flight, or 0
	char keys_to[48];        // and the agent it's for
	char keys_name[96];
	bool keys_dismiss;       // it was a pager_dismiss
	int  read_id;

	struct {                 // the answer that waits to be sent, if on
		bool        on;
		uint32_t    until;
		char        to[48];      // the agent, and what it was asking
		uint64_t    status_ms;
		const char *method;
		char        params[1000];
	} held;

	char note[200];          // last result to show briefly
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
// Sends the held answer once its time is up.
void pager_tick(pager *p, uint32_t now_ms, bool watching);

#define PAGER_UNDO_MS 2000

// Every answer below waits PAGER_UNDO_MS, or until the next one, before it's
// sent. pager_undo drops it; pager_flush sends it now.
void pager_undo(pager *p);
void pager_flush(pager *p);
bool pager_holds(const pager *p, const pager_item *it);   // this agent's answer is waiting

// What to call an agent.
const char *pager_name(const pager_item *it);

// Whether it waits for an answer that can be given from here.
bool pager_needs_answer(const pager_item *it);

// Reads a status message as Claude Code writes it into tool, msg, cut and
// options: "approve Bash: ls -la", "answer: Which one? (This · That)", or
// anything else as it is. cwd, where the agent runs, is left off paths.
void pager_read_msg(pager_item *it, const char *text, const char *cwd);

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

// Marks the finished agent's turn as read, so it leaves the list here and in
// herdr's other apps. Nothing is typed into the agent.
void pager_dismiss(pager *p, int index);

// Like pager_reply, with any text.
void pager_type(pager *p, int index, const char *text);

// Sends what's in the finished agent's input box, its suggested reply
// (shown as text, for the note): Right to accept it, then Enter.
void pager_accept(pager *p, int index, const char *text);

// Asks for the screen text of the agent at index (arrives in screen).
void pager_read_screen(pager *p, int index);

#endif
