// The buttons and the crank.
#include "app.h"

#include <stdio.h>

#ifdef FRAME_DUMP
PDButtons test_pushed;
#endif

static void input_connecting(PDButtons pushed)
{
	if (pushed & kButtonA) link_retry_now();   // if it's waiting to try again
	if (!(pushed & kButtonB)) return;
	if (app.link.pairing) link_cancel_pairing(NULL, NULL);
	else { link_close(); go_to_setup(); }
}

static void input_fingerprint(PDButtons pushed)
{
	if (pushed & kButtonA) {
		ssh_accept_host_key(app.ssh);           // sends the password
		crypto_wipe(app.form.password, sizeof app.form.password);
	}
	if (pushed & kButtonB) link_cancel_pairing("Not your Mac?", "The picture didn't match. Check the address.");
}

#define CRANK_LINE 20   // degrees for each line

static void input_peek(PDButtons pushed, float crank)
{
	pager *p = app.pg;
	if (pushed & kButtonLeft) { app.peek.open = false; return; }
	if (!peek_loaded()) return;   // read it before answering

	int sel = find_item(app.peek.of);
	const pager_item *it = sel >= 0 ? &p->items[sel] : NULL;
	bool options = peek_has_menu(it);
	int lines = 0;
	app.peek.crank += crank;
	for (; app.peek.crank > CRANK_LINE; app.peek.crank -= CRANK_LINE) lines++;
	for (; app.peek.crank < -CRANK_LINE; app.peek.crank += CRANK_LINE) lines--;
	if (options) {
		if ((pushed & kButtonDown) && app.peek.pick < app.peek.menu.count - 1) app.peek.pick++;
		if ((pushed & kButtonUp) && app.peek.pick > 0) app.peek.pick--;
	} else {
		if (pushed & kButtonDown) lines += 3;
		if (pushed & kButtonUp) lines -= 3;
	}
	if (lines != 0 && app.peek.top >= 0) {   // -1: not drawn yet, so it's at the end
		app.peek.top += lines;               // drawing stops it at the end
		if (app.peek.top < 0) app.peek.top = 0;
		redraw();
	}

	if (!it || it->answered || is_auth(it)) return;
	int pick = app.peek.pick;
	if (pushed & kButtonA) {
		if (!options) pager_answer(p, sel, true);
		else if (!it->finished) pager_pick(p, sel, app.peek.menu.cursor, pick, app.peek.menu.label[pick]);
		else if (pick == app.peek.type) {
			app.form.want_text = app.form.edit_field = F_REPLY;
			app.form.draft[0] = 0;
			app.form.editing = true;
			return;
		}
		else if (pick == app.peek.suggested) pager_accept(p, sel, app.peek.suggest);
		else pager_reply(p, sel, pick == 0);
	} else if (pushed & kButtonB) {
		if (it->finished) pager_dismiss(p, sel);
		else pager_answer(p, sel, false);
	} else {
		return;
	}
	app.peek.open = false;
}

// Sends any answer that could still be undone first.
static void open_screen(int sel)
{
	char address[sizeof app.list.selected];
	snprintf(address, sizeof address, "%s", app.pg->items[sel].address);
	pager_flush(app.pg);   // this can move it
	sel = find_item(address);
	if (sel >= 0) peek_open(sel);
}

static void input_list(PDButtons pushed)
{
	pager *p = app.pg;
	if (p->count == 0) return;
	int sel = find_item(app.list.selected);
	if (sel < 0) sel = 0;
	if ((pushed & kButtonDown) && sel < p->count - 1) sel++;
	if ((pushed & kButtonUp) && sel > 0) sel--;
	const pager_item *it = &p->items[sel];
	if (p->held.on && (pushed & kButtonB)) { pager_undo(p); return; }
	snprintf(app.list.selected, sizeof app.list.selected, "%s", it->address);
	if (pushed & kButtonRight) open_screen(sel);
	else if (it->answered || is_auth(it)) return;
	else if (pushed & kButtonA) {
		// A permission is approved here if all of it is on its row.
		if (it->finished || is_question(it) || needs_review(it)) open_screen(sel);
		else pager_answer(p, sel, true);
	} else if (pushed & kButtonB) {
		if (it->finished) pager_dismiss(p, sel);
		else pager_answer(p, sel, false);
	}
}

#define CRANK_MOVED 4   // degrees

void input(void)
{
	PDButtons held, pushed, released;
	pd->system->getButtonState(&held, &pushed, &released);
#ifdef FRAME_DUMP
	pushed |= test_pushed;
	test_pushed = 0;
#endif
	float crank = pd->system->getCrankChange();
	// Out of its dock, the crank's reading wavers by itself. That mustn't keep
	// the app awake, so only a real turn counts as input.
	static float turned;
	turned += crank;
	bool cranked = turned >= CRANK_MOVED || turned <= -CRANK_MOVED;
	if (cranked) turned = 0;
	if (held || pushed || released || cranked) {
		app.pace.last_input = now();
		redraw();
	}
	if (app.form.keyboard || app.form.editing) return;   // the keyboard has the buttons
	if (list_ready() && !as_drawn()) pushed &= ~(kButtonA | kButtonB | kButtonRight);

	if (app.phase == SETUP) input_setup(pushed, held, crank);
	else if (app.phase == RUNNING && app.link.pairing && app.ssh->state == SSH_HOSTKEY) input_fingerprint(pushed);
	else if (app.phase == BROKEN) return;
	else if (!list_ready()) input_connecting(pushed);
	else if (app.peek.open) input_peek(pushed, crank);
	else input_list(pushed);
}
