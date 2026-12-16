// Demo mode, for DEMO builds only. It steps through every screen with made-up data and never touches the
// network, so the Simulator can show them all. With FRAME_DUMP as well, it
// saves each screen as demo-NN-name.pbm in the data folder, and writes
// demo-done after the first pass. Build it with
//   make demo
// It also draws the launcher art (card, icon, launch image) from the same
// drawing code, for Source/launcher.

#ifdef DEMO
#include "draw.h"

#include <stdio.h>
#include <string.h>

#define DEMO_HOLD_MS 900

static bool demo_keyboard;

static const char demo_screen[] =
	"╭──────────────────────────────────────────────────────────╮\n"
	"│ ✻ Welcome to Claude Code!                                │\n"
	"╰──────────────────────────────────────────────────────────╯\n"
	"\n"
	"> Run the login tests and fix whatever fails.\n"
	"\n"
	"⏺ I'll start by running the auth tests to see what's failing.\n"
	"\n"
	"⏺ Bash(npm test -- auth/login.spec.ts)\n"
	"  ⎿  FAIL auth/login.spec.ts\n"
	"       ✗ rejects an expired session token (12 ms)\n"
	"       ✓ accepts a valid token (4 ms)\n"
	"\n"
	"⏺ The expiry check compares seconds with milliseconds. I'll fix that in src/auth/session.ts, then run the tests again.\n"
	"\n"
	"⏺ Update(src/auth/session.ts)\n"
	"  ⎿  Updated src/auth/session.ts with 1 addition and 1 removal\n"
	"\n"
	"╭──────────────────────────────────────────────────────────╮\n"
	"│ Bash command                                             │\n"
	"│                                                          │\n"
	"│   npm test -- auth/login.spec.ts                         │\n"
	"│   Run the login tests again after the fix                │\n"
	"│                                                          │\n"
	"│ Do you want to proceed?                                  │\n"
	"│ ❯ 1. Yes                                                 │\n"
	"│   2. Yes, and don't ask again for npm test commands      │\n"
	"│   3. No, and tell Claude what to do differently (esc)    │\n"
	"╰──────────────────────────────────────────────────────────╯\n";

static const char demo_question_screen[] =
	"⏺ The client retries failed charges, but the delay is hard-coded.\n"
	"\n"
	"────────────────────────────────────────────────────────────\n"
	" ☐ Retries\n"
	"\n"
	"Which retry strategy should the payment client use?\n"
	"\n"
	"❯ 1. Exponential backoff with jitter (Recommended)\n"
	"     Spreads retries out so a busy server can recover.\n"
	"  2. A fixed 5 second interval\n"
	"     Simple and predictable.\n"
	"  3. No retries: fail fast and let the caller decide\n"
	"  4. Type something\n"
	"────────────────────────────────────────────────────────────\n"
	"  5. Chat about this\n"
	"\n"
	"Enter to select · ↑/↓ to navigate · Esc to cancel\n";

static const char demo_finished_screen[] =
	"❯ Add a dark mode toggle to the settings page.\n"
	"\n"
	"⏺ I'll add the toggle beside the other display settings.\n"
	"\n"
	"⏺ Write(src/settings/ThemeToggle.tsx)\n"
	"  ⎿  Wrote 48 lines to src/settings/ThemeToggle.tsx\n"
	"\n"
	"⏺ Bash(npm test -- settings)\n"
	"  ⎿  42 passed\n"
	"\n"
	"⏺ The toggle is in and saves the choice to the theme store. The settings tests pass.\n"
	"\n"
	"  Want me to commit this and open a pull request?\n"
	"\n"
	"────────────────────────────────────────────────────────────\n"
	"❯ \n"
	"────────────────────────────────────────────────────────────\n"
	"  ⏵⏵ auto mode on (shift+tab to cycle)\n";

static const char demo_suggest_screen[] =
	"⏺ The toggle’s in and saves the choice to the theme store — café-safe. The settings tests pass.\n"
	"\n"
	"  Want me to commit this and open a pull request?\n"
	"\n"
	"────────────────────────────────────────────────────────────\n"
	"❯\u00a0commit it and open the pull request\n"
	"────────────────────────────────────────────────────────────\n"
	"  ⏵⏵ auto mode on (shift+tab to cycle)\n";

static void demo_reset(void)
{
	app.phase = SETUP;
	app.link.pairing = false;
	app.form.editing = false;
	app.form.field = F_HOST;
	app.form.error[0] = app.form.error_title[0] = 0;
	app.form.intro = app.form.dial.open = app.form.can_cancel = false;
	app.form.host[0] = app.form.user[0] = app.form.password[0] = app.form.draft[0] = 0;
	app.message[0] = app.headline[0] = 0;
	app.peek.open = false;
	peek_forget_layout();
	app.peek.read_serial = -1;
	app.list.top = 0;
	app.list.selected[0] = 0;
	app.link.pager_started = false;
	app.link.failed = STEP_FIND;
	app.link.retry_at = now() + 3400;
	app.link.retry_wait = 5000;
	pager_init(app.pg, NULL, NULL);
	app.note_serial = 0;   // so each toast gets its full time
	memset(app.ssh, 0, sizeof *app.ssh);
	memset(&app.cfg, 0, sizeof app.cfg);
	snprintf(app.cfg.host, sizeof app.cfg.host, "192.168.1.20");
	demo_keyboard = false;
}

static void demo_filled(void)
{
	snprintf(app.form.host, sizeof app.form.host, "192.168.1.20");
	snprintf(app.form.user, sizeof app.form.user, "jdoe");
	snprintf(app.form.password, sizeof app.form.password, "correct-horse");
}

// waited: in seconds. msg is as herdr sends it.
static pager_item *demo_item(const char *address, const char *title, const char *kind, const char *msg, int waited)
{
	pager_item *it = &app.pg->items[app.pg->count++];
	memset(it, 0, sizeof *it);
	snprintf(it->address, sizeof it->address, "%s", address);
	snprintf(it->title, sizeof it->title, "%s", title);
	snprintf(it->app, sizeof it->app, "claude-code");
	snprintf(it->kind, sizeof it->kind, "%s", kind);
	pager_read_msg(it, msg, "/Users/jdoe/shop");
	it->status_ms = ((uint64_t)pd->system->getSecondsSinceEpoch(NULL) + EPOCH_2000 - (uint64_t)waited) * 1000;
	return it;
}

static void demo_running(int agents)
{
	app.phase = RUNNING;
	app.link.pager_started = true;
	app.pg->have_list = true;
	app.pg->agents = agents;
}

static void demo_many(void)
{
	demo_running(7);
	demo_item("t5", "add-dark-mode-toggle-to-the-settings-page", "permission",
	          "approve Write: /Users/jdoe/shop/src/settings/ThemeToggle.tsx", 400);
	demo_item("t1", "fix-login-bug", "permission", "approve Bash: npm test -- auth/login.spec.ts", 130);
	demo_item("t2", "refactor-payments-module-for-the-new-billing-api", "question",
	          "answer: Which retry strategy should the payment client use? (Exponential backoff with jitter · "
	          "A fixed 5 second interval · No retries)", 70);
	demo_item("t6", "bump-deps", "permission",
	          "approve Bash: npm install --save-dev typescript@latest eslint@latest prettier@latest vitest@latest "
	          "@types/node@latest && npm test", 40);
	demo_item("t4", "migrate-db", "auth", "", 900);
	pager_item *it = demo_item("t7", "add-search-filters", "", "", 300);
	it->finished = true;
	it->turn = 3;
	demo_item("t3", "update-readme", "permission", "approve Update: /Users/jdoe/shop/README.md", 500)->answered = true;
}

static void demo_select(const char *address)
{
	demo_many();
	snprintf(app.list.selected, sizeof app.list.selected, "%s", address);
}

static void demo_note(pager_note_kind kind, const char *text)
{
	app.pg->note_kind = kind;
	snprintf(app.pg->note, sizeof app.pg->note, "%s", text);
	app.pg->note_serial++;
}

static void demo_peek_of(const char *of, const char *screen, int top)
{
	demo_many();
	const pager_item *it = find_item(of) >= 0 ? &app.pg->items[find_item(of)] : NULL;
	app.peek.open = true;
	snprintf(app.peek.name, sizeof app.peek.name, "%s", it ? pager_name(it) : "fix-login-bug");
	app.peek.status_ms = it ? it->status_ms : 0;
	app.peek.finished = !strcmp(of, "t7");
	snprintf(app.peek.of, sizeof app.peek.of, "%s", of);
	snprintf(app.pg->screen, sizeof app.pg->screen, "%s", screen);
	app.pg->screen_serial = 2;
	app.peek.serial = 1;
	app.peek.turn = 3;
	app.peek.top = top;
}

static void demo_peek(int top, bool gone) { demo_peek_of(gone ? "t9" : "t1", demo_screen, top); }

// ---- launcher art, drawn with the app's own pieces

// The Chaperone mark: a terminal window, answered with a button.
static void icon_mark(int x, int y, int s, LCDColor c)   // s: 1 = 16 px, 2 = 32 px
{
	int w = 13 * s, h = 11 * s;
	pd->graphics->fillRoundRect(x, y + s, w, h, 2 * s, c);
	pd->graphics->fillRect(x + s, y + 4 * s, w - 2 * s, h - 4 * s, other(c));
	pd->graphics->fillRect(x + 2 * s, y + 6 * s, s, s, c);           // > prompt
	pd->graphics->fillRect(x + 3 * s, y + 7 * s, s, s, c);
	pd->graphics->fillRect(x + 2 * s, y + 8 * s, s, s, c);
	pd->graphics->fillRect(x + 5 * s, y + 8 * s, 3 * s, s, c);       // _
	pd->graphics->fillEllipse(x + 8 * s - 1, y + 8 * s - 1, 8 * s + 2, 8 * s + 2, 0, 360, other(c));
	pd->graphics->fillEllipse(x + 8 * s, y + 8 * s, 8 * s, 8 * s, 0, 360, c);
	if (s >= 2) draw_text(font.tiny, "A", x + 8 * s + (8 * s - width_of(font.tiny, "A")) / 2, y + 8 * s + 1, other(c));
	else pd->graphics->fillRect(x + 11, y + 11, 2, 2, other(c));
}

static void demo_card(int x0, int y0)   // 350 x 155
{
	pd->graphics->fillRect(x0, y0, 350, 155, kColorWhite);
	icon_mark(x0 + 20, y0 + 22, 2, kColorBlack);
	draw_text(font.big, "Chaperone", x0 + 20, y0 + 60, kColorBlack);
	draw_para(font.small, "Answer your coding agents from your Playdate.", x0 + 20, y0 + 94, 166, 3,
	          kColorBlack, kAlignTextLeft);

	// The two buttons that do the work.
	static const char *labels[] = { "Approve", "Deny" };
	static const char *letters[] = { "A", "B" };
	pd->graphics->fillRect(x0 + 198, y0, 152, 155, GRAY);
	pd->graphics->fillRoundRect(x0 + 208, y0 + 22, 132, 111, 12, kColorWhite);
	pd->graphics->drawRoundRect(x0 + 208, y0 + 22, 132, 111, 12, 2, kColorBlack);
	for (int i = 0; i < 2; i++) {
		int cx = x0 + 232, cy = y0 + 51 + i * 53;
		pd->graphics->fillEllipse(cx - 18, cy - 18, 36, 36, 0, 360, kColorBlack);
		draw_text(font.big, letters[i], cx - width_of(font.big, letters[i]) / 2 + 1, cy - 16, kColorWhite);
		draw_text(font.bold, labels[i], cx + 26, cy - 10, kColorBlack);
	}
}

static void demo_launch(void)            // 400 x 240
{
	pd->graphics->clear(kColorWhite);
	icon_mark(W / 2 - 16, 72, 2, kColorBlack);
	draw_text(font.big, "Chaperone", (W - width_of(font.big, "Chaperone")) / 2, 116, kColorBlack);
}

// ---- the steps

static void s_setup_empty(void) { }
static void s_setup_user(void) { snprintf(app.form.host, sizeof app.form.host, "192.168.1.20"); app.form.field = F_USER; }
static void s_setup_filled(void) { demo_filled(); app.form.field = F_CONNECT; }
static void s_setup_error(void)
{
	demo_filled();
	app.form.field = F_CONNECT;
	snprintf(app.form.error_title, sizeof app.form.error_title, "Timed out");
	snprintf(app.form.error, sizeof app.form.error, "Your Mac waits 2 minutes for the check.");
}
static void s_intro(void) { app.form.intro = true; }
static void s_dial(void)
{
	app.form.dial.open = true;
	app.form.dial.part = 3;
	const int v[4] = { 192, 168, 1, 20 };
	memcpy(app.form.dial.value, v, sizeof v);
}
static void s_dial_part(void) { s_dial(); app.form.dial.part = 1; }
static void s_kb(int f, const char *draft)
{
	demo_filled();
	if (f == F_HOST) app.form.host[0] = 0;
	if (f == F_USER) app.form.user[0] = 0;
	if (f == F_PASSWORD) app.form.password[0] = 0;
	demo_keyboard = true;
	app.form.editing = true;
	app.form.field = app.form.edit_field = f;
	snprintf(app.form.draft, sizeof app.form.draft, "%s", draft);
}
static void s_kb_host(void) { s_kb(F_HOST, "192.168.1.2"); }
static void s_kb_host_long(void) { s_kb(F_HOST, "studio-mac-mini.office.example.com"); }
static void s_kb_user(void) { s_kb(F_USER, "jdo"); }
static void s_kb_password(void) { s_kb(F_PASSWORD, "correct-hor"); }
static void s_fingerprint(void)
{
	app.phase = RUNNING;
	app.link.pairing = true;
	app.ssh->state = SSH_HOSTKEY;
	for (int i = 0; i < 32; i++) app.ssh->server_key_hash[i] = (uint8_t)(i * 73 + 41);
}
static void s_asking(void) { app.phase = ASKING; }
static void s_connecting(void) { app.phase = OPENING; }
static void s_installing(void)
{
	app.phase = RUNNING;
	app.link.pairing = true;
	app.ssh->state = SSH_AUTH;
}
static void s_talking(void) { app.phase = RUNNING; app.ssh->state = SSH_OPEN; }
static void s_offline(void)
{
	app.phase = DOWN;
	snprintf(app.headline, sizeof app.headline, "Can't find %s", app.cfg.host);
	snprintf(app.message, sizeof app.message, "Timed out. Is the Mac awake?");
}
static void s_refused(void)
{
	app.phase = DOWN;
	app.link.failed = STEP_NETWORK;
	app.link.retry_wait = 0;
	snprintf(app.headline, sizeof app.headline, "Network access is off");
	snprintf(app.message, sizeof app.message, "Allow Chaperone in Settings > Permissions.");
}
static void s_signin_failed(void)
{
	app.phase = DOWN;
	app.link.failed = STEP_SIGN_IN;
	snprintf(app.headline, sizeof app.headline, "Couldn't sign in");
	snprintf(app.message, sizeof app.message, "The Mac didn't accept this Playdate's key. Choose Change Mac to set it up again.");
}
static void s_broken(void)
{
	app.phase = BROKEN;
	snprintf(app.message, sizeof app.message, "Couldn't save rng.seed, so it isn't safe to connect.");
}
static void s_empty(void) { demo_running(4); }
static void s_none(void) { demo_running(0); }
static void s_one(void)
{
	demo_running(3);
	demo_item("t1", "fix-login-bug", "permission", "approve Bash: npm test -- auth/login.spec.ts", 40);
}
static void s_trust(void)
{
	demo_running(3);
	demo_item("t8", "new-project", "permission", "trust this folder", 20);
}
static void s_many(void) { demo_many(); }
static void s_permission(void) { demo_select("t1"); }
static void s_question(void) { demo_select("t2"); }
static void s_review(void) { demo_select("t6"); }
static void s_auth(void) { demo_select("t4"); }
static void s_finished(void) { demo_select("t7"); }
static void s_answered(void) { demo_select("t3"); }

// An answer to address, as it looks left ms before it's sent.
static void demo_held(const char *address, pager_note_kind kind, const char *note, int left)
{
	demo_select(address);
	app.pg->items[find_item(address)].answered = true;
	app.pg->held.on = true;
	app.pg->held.until = now() + (uint32_t)left;
	snprintf(app.pg->held.to, sizeof app.pg->held.to, "%s", address);
	demo_note(kind, note);
}
static void s_toast(void) { demo_held("t1", NOTE_YES, "Approving fix-login-bug", 1600); }
static void s_toast_deny(void) { demo_held("t5", NOTE_NO, "Denying add-dark-mode-toggle-to-the-settings-page", 1200); }
static void s_toast_bad(void) { demo_select("t1"); demo_note(NOTE_BAD, "Not sent. fix-login-bug has gone."); }
static void s_peek_loading(void) { demo_peek(-1, false); app.pg->screen_serial = app.peek.serial; }
static void s_peek_auth(void) { demo_peek_of("t4", demo_suggest_screen, -1); }
static void s_peek_plain(void) { demo_peek_of("t1", "Rename the config file?\n\nPress Enter to allow it, or Esc to refuse.\n", -1); }
static void s_peek_bottom(void) { demo_peek(-1, false); }
static void s_peek_top(void) { demo_peek(0, false); }
static void s_peek_question(void) { demo_peek_of("t2", demo_question_screen, -1); }
static void s_peek_question_moved(void)
{
	demo_peek_of("t2", demo_question_screen, -1);
	menu_find(app.pg->screen, &app.peek.menu);
	app.peek.read_serial = app.pg->screen_serial;
	app.peek.pick = 2;
}
static void s_peek_finished(void) { demo_peek_of("t7", demo_finished_screen, -1); }
static void s_peek_finished_top(void) { demo_peek_of("t7", demo_finished_screen, 0); }
static void s_peek_suggestion(void) { demo_peek_of("t7", demo_suggest_screen, -1); }
static void s_peek_suggestion_picked(void)
{
	demo_peek_of("t7", demo_suggest_screen, -1);
	peek_follow();
	app.peek.pick = 2;
}
static void s_peek_typing(void)
{
	demo_peek_of("t7", demo_suggest_screen, -1);
	peek_follow();
	demo_keyboard = app.form.editing = true;
	app.form.edit_field = F_REPLY;
	snprintf(app.form.draft, sizeof app.form.draft, "yes, but squash it fi");
}
static void s_toast_send(void) { demo_held("t7", NOTE_YES, "Sending: commit it and open the pull request", 1800); }
static void s_toast_yes(void) { demo_held("t7", NOTE_YES, "Saying yes: add-search-filters", 600); }
static void s_peek_gone(void) { demo_peek(-1, true); }
static void s_menu(void) { demo_running(7); }
static void s_card(void) { }
static void s_icon(void) { }
static void s_launch(void) { }

static const struct { const char *name; void (*set)(void); } demo_steps[] = {
	{ "before-you-start", s_intro },
	{ "setup-empty", s_setup_empty },
	{ "setup-user", s_setup_user },
	{ "setup-filled", s_setup_filled },
	{ "setup-error", s_setup_error },
	{ "address-dial", s_dial },
	{ "address-dial-part", s_dial_part },
	{ "keyboard-host", s_kb_host },
	{ "keyboard-host-long", s_kb_host_long },
	{ "keyboard-user", s_kb_user },
	{ "keyboard-password", s_kb_password },
	{ "fingerprint", s_fingerprint },
	{ "checklist-permission", s_asking },
	{ "checklist-connecting", s_connecting },
	{ "checklist-adding-key", s_installing },
	{ "checklist-herdr", s_talking },
	{ "checklist-failed", s_offline },
	{ "checklist-refused", s_refused },
	{ "checklist-signin-failed", s_signin_failed },
	{ "stopped", s_broken },
	{ "list-empty", s_empty },
	{ "list-no-agents", s_none },
	{ "list-one", s_one },
	{ "list-trust", s_trust },
	{ "list-many", s_many },
	{ "list-permission", s_permission },
	{ "list-question", s_question },
	{ "list-review", s_review },
	{ "list-auth", s_auth },
	{ "list-finished", s_finished },
	{ "list-answered", s_answered },
	{ "toast-approve", s_toast },
	{ "toast-deny", s_toast_deny },
	{ "toast-not-sent", s_toast_bad },
	{ "toast-yes", s_toast_yes },
	{ "toast-send", s_toast_send },
	{ "peek-loading", s_peek_loading },
	{ "peek-bottom", s_peek_bottom },
	{ "peek-top", s_peek_top },
	{ "peek-question", s_peek_question },
	{ "peek-question-moved", s_peek_question_moved },
	{ "peek-finished", s_peek_finished },
	{ "peek-finished-top", s_peek_finished_top },
	{ "peek-suggestion", s_peek_suggestion },
	{ "peek-suggestion-picked", s_peek_suggestion_picked },
	{ "peek-typing", s_peek_typing },
	{ "peek-no-options", s_peek_plain },
	{ "peek-auth", s_peek_auth },
	{ "peek-moved-on", s_peek_gone },
	{ "menu-image", s_menu },
	{ "launcher-card", s_card },
	{ "launcher-icon", s_icon },
	{ "launcher-launch", s_launch },
};
#define DEMO_STEPS ((int)(sizeof demo_steps / sizeof demo_steps[0]))

static int demo_step = -1, demo_frames;
static uint32_t demo_since;

void demo_start(void)
{
	demo_reset();
	demo_step = -1;
}

void demo_update(void)
{
	if (demo_step < 0 || (int32_t)(now() - demo_since) > DEMO_HOLD_MS) {
		demo_step++;
		if (demo_step == DEMO_STEPS) {
#ifdef FRAME_DUMP
			char done[16];
			int n = snprintf(done, sizeof done, "%u\n", pd->system->getSecondsSinceEpoch(NULL));
			write_file("demo-done", done, n);
#endif
			demo_step = 0;
		}
		demo_reset();
		demo_steps[demo_step].set();
		demo_since = now();
		demo_frames = 0;
	}
	app.form.keyboard = demo_keyboard;

	const char *name = demo_steps[demo_step].name;
#ifdef FRAME_DUMP
	// Frame 6: the screen as it is after frame 5, with what Lua drew on top.
	char file[64];
	demo_frames++;
	if (demo_frames == 6) {
		snprintf(file, sizeof file, "demo-%02d-%s.pbm", demo_step + 1, name);
		dump_frame(file);
	}
#endif
	if (!strcmp(name, "launcher-card")) {
		pd->graphics->clear(kColorBlack);
		demo_card(25, 43);
	} else if (!strcmp(name, "launcher-icon")) {
		pd->graphics->clear(kColorWhite);
		icon_mark(0, 0, 2, kColorBlack);
	} else if (!strcmp(name, "menu-image")) {
		pd->graphics->drawBitmap(draw_menu_image(), 0, 0, kBitmapUnflipped);
	} else if (!strcmp(name, "launcher-launch")) {
		demo_launch();
	} else {
		if (app.peek.open) peek_follow();
		draw_screen();
	}
#ifdef FRAME_DUMP
	// Frame 7: the keyboard's area marked, for the contact sheet (the demo
	// doesn't open the real one). Frame 8: a caption for it.
	if (demo_frames == 7 && app.form.keyboard) {
		pd->graphics->fillRect(KB_X, 0, W - KB_X, H, GRAY);
		pd->graphics->fillRoundRect(KB_X + 14, H / 2 - 22, W - KB_X - 28, 44, 6, kColorWhite);
		pd->graphics->drawRoundRect(KB_X + 14, H / 2 - 22, W - KB_X - 28, 44, 6, 2, kColorBlack);
		draw_text(font.bold, "Keyboard", (KB_X + W - width_of(font.bold, "Keyboard")) / 2, H / 2 - 18, kColorBlack);
		draw_text(font.tiny, "x 222-400", (KB_X + W - width_of(font.tiny, "x 222-400")) / 2, H / 2 + 2, kColorBlack);
		snprintf(file, sizeof file, "kbmark-%02d.pbm", demo_step + 1);
		dump_frame(file);
	} else if (demo_frames == 8) {
		pd->graphics->clear(kColorWhite);
		char caption[64];
		snprintf(caption, sizeof caption, "%02d  %s", demo_step + 1, name);
		draw_text(font.bold, caption, 2, -1, kColorBlack);
		snprintf(file, sizeof file, "caption-%02d.pbm", demo_step + 1);
		dump_frame(file);
	}
#endif
}
#endif
