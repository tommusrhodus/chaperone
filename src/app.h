// What the app's files share: its state, and the functions they call in each
// other. Each frame, main.c steps the connection, handles input, sends what
// that led to, then draws if something changed.
#ifndef APP_H
#define APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pd_api.h"

#include "config.h"
#include "menu.h"
#include "monocypher.h"
#include "pager.h"
#include "pair.h"
#include "rng.h"
#include "ssh.h"

typedef enum {
	SETUP,      // the setup form
	BROKEN,     // can't go on; message says why
	STARTING,   // about to connect, at link.retry_at
	ASKING,     // waiting for network permission
	OPENING,    // waiting for the TCP connection
	RUNNING,    // SSH is up, or on its way
	DOWN,       // not connected; tries again at link.retry_at, if retry_wait isn't 0
} phase;

// The setup form's fields and button, and a reply to an agent: what the
// keyboard can be typing into.
enum { F_HOST, F_USER, F_PASSWORD, F_CONNECT, F_REPLY };

// Getting to the list, as the connection checklist shows it.
enum { STEP_NETWORK, STEP_FIND, STEP_SIGN_IN, STEP_HERDR, STEP_COUNT };

// What Ⓐ and Ⓑ act on: an agent, its request, the screen that's showing, and
// whether there's an answer to undo.
typedef struct {
	char     agent[48];
	uint64_t status_ms;
	int      screen;        // pg->screen_serial, or -1 while it loads or with none open
	bool     undo;
} target;

typedef struct {
	app_config  cfg;
	phase       phase;          // change it with set_phase
	char        message[200];   // why, for BROKEN and DOWN
	char        headline[160];  // and for DOWN, what went wrong
	ssh_client *ssh;
	pager      *pg;

	struct {                    // device.c, and link.c's start_rng
		crypto_blake2b_ctx pool;   // device noise
		bool      gathering;       // the accelerometer is on and the pool is being stirred
		bool      ready;           // rng is seeded
		rng_state rng;
	} random;

	struct {                    // link.c
		bool           access_answered, access_allowed;
		TCPConnection *conn;
		bool           open_done, closed;
		PDNetErr       open_err;
		uint32_t       last_rx, last_tx;
		bool           pager_started;
		int            failed;                 // in DOWN: the step that did
		uint32_t       retry_at, retry_wait;   // retry_wait: how long this wait is, or 0 to wait for Ⓐ
		uint32_t       next_wait;              // how long the next one will be
		bool           pairing;                // this connection installs our key
		pairing        pr;
		char           command[2048];          // the setup script
	} link;

	struct {                    // the setup form
		char host[128], user[64], password[128];
		char error_title[40], error[200];
		int  field;
		bool intro;             // "First, on your Mac" is showing
		bool can_cancel;        // there's a saved connection to go back to
		int  want_text;         // field to ask main.lua to edit, or -1
		bool editing;           // the keyboard is up for edit_field
		int  edit_field;
		char draft[128];        // what's typed so far
		bool keyboard;          // main.lua says the keyboard is showing
		struct {                // the Mac's address, as four numbers
			bool  open;
			int   part, value[4];
			float crank;
		} dial;
	} form;

	struct {                    // the list
		char selected[48];      // address of the picked agent
		int  top;               // first row shown
		int64_t clock_ahead;    // how far this clock is ahead of the Mac's, in ms
		int  news, arrivals;    // the pager's, as of the last frame
	} list;

	struct {                    // the switches in the Playdate's menu, kept in prefs.txt
		bool sounds, awake;
	} prefs;

	struct {                    // peek.c: one agent's screen
		bool     open;
		char     of[48], name[96];
		int      serial;        // pg->screen_serial when it was asked for
		bool     finished;      // what the agent was doing then: see peek_outdated
		uint64_t turn, status_ms;
		int      top;           // first line shown, or -1 for the end
		float    crank;
		int      read_serial;   // the screen the rest was read from
		menu     menu;          // the options: the agent's menu, or replies to a finished one
		int      pick;          // the highlighted option
		int      pick_top;      // first option shown
		int      suggested, type;            // which reply is the suggested one, and "Type something"; or -1
		char     suggest[MENU_SUGGESTION];   // the suggested reply
		bool     more;          // there's more text than fits
		int      crank_y;       // where the crank hint goes, or 0 for none
		uint32_t hint_until;
	} peek;

	struct {                    // when to draw, and how often to look: see main.c
		bool     redraw;        // something changed
		bool     timed;         // the screen changes by itself, at redraw_at
		uint32_t redraw_at;
		uint32_t last_input;    // the last press or turn of the crank
		float    fps;
		target   drawn;         // what was on the screen at the last drawing
		uint32_t changed_at;    // when drawn last changed by itself
	} pace;

	int      note_serial;       // the pager note being shown, and until when
	uint32_t note_until;
} app_state;

extern app_state    app;
extern PlaydateAPI *pd;

static inline uint32_t now(void) { return pd->system->getCurrentTimeMilliseconds(); }
static inline bool     past(uint32_t t) { return (int32_t)(now() - t) >= 0; }

#define EPOCH_2000 946684800   // the Playdate counts from 2000, the Mac from 1970: in seconds

// main.c
void set_phase(phase p);
void redraw(void);               // something on the screen changed
void redraw_in(uint32_t ms);     // while drawing: this will look different in ms
bool list_ready(void);           // connected, and the agents are known
bool as_drawn(void);             // what the buttons act on has been on the screen for a moment
void go_to_setup(void);          // the form, keeping what's known
void cancel_setup(void);         // back to the saved connection

// device.c: files, the log, and noise for random numbers
int  read_file(const char *name, void *buf, int cap);
bool write_file(const char *name, const void *buf, int len);
void say(const char *fmt, ...);  // never pass it secrets
void gather_noise(void);         // call every frame
void stir(void);
void pool_add(const void *data, size_t size);
void pool_digest(uint8_t out[32]);

// link.c: the connection to the Mac
void link_step(void);            // call every frame
void link_send(void);            // and this after input: sends what's queued
void link_start(void);           // connect shortly
void link_retry_now(void);       // in DOWN: don't wait
void link_close(void);
void link_lock(void);            // the Playdate is about to sleep
void link_pair(void);            // the setup form's Connect button
void link_cancel_pairing(const char *title, const char *why);   // back to the form; both may be NULL

// screens.c
void draw_screen(void);
LCDBitmap *draw_menu_image(void);      // what the buttons do, beside the Playdate's menu
int  find_item(const char *address);   // its place in the list, or -1
bool is_question(const pager_item *it);
bool is_auth(const pager_item *it);
bool needs_review(const pager_item *it);   // its request isn't all on its row

// setup.c
void draw_setup(void);           // the form, the address dial or "First, on your Mac"
void draw_fingerprint(void);
void input_setup(PDButtons pushed, PDButtons held, float crank);
void form_typed(int field, const char *text);   // the keyboard closed; text is NULL if cancelled

// peek.c
void peek_open(int index);       // shows the agent at index and asks for its screen
void peek_follow(void);          // after new data: keeps the open screen up to date
bool peek_loaded(void);
bool peek_has_menu(const pager_item *it);   // there are options to pick from
void peek_typed(const char *text);           // the keyboard closed on a reply
void peek_draw(void);
void peek_forget_layout(void);

// input.c
void input(void);

#ifdef DEMO
void demo_start(void);
void demo_update(void);
#endif
#ifdef FRAME_DUMP
extern PDButtons test_pushed;    // buttons pressed by a script
void dump_frame(const char *name);
#endif

#endif
