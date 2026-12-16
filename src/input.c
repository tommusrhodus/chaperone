// The buttons and the crank.
#include "app.h"

#include <stdio.h>

static void input_setup(PDButtons pushed)
{
	if ((pushed & kButtonDown) && app.form.field < F_CONNECT) app.form.field++;
	if ((pushed & kButtonUp) && app.form.field > 0) app.form.field--;
	if (pushed & kButtonA) {
		if (app.form.field == F_CONNECT) link_pair();
		else {
			app.form.want_text = app.form.edit_field = app.form.field;
			app.form.draft[0] = 0;
			app.form.editing = true;
		}
	}
}

#ifdef FRAME_DUMP
PDButtons test_pushed;
#endif

static void input_fingerprint(PDButtons pushed)
{
	if (pushed & kButtonA) {
		ssh_accept_host_key(app.ssh);           // sends the password
		crypto_wipe(app.form.password, sizeof app.form.password);
	}
	if (pushed & kButtonB) link_cancel_pairing("Cancelled: the key didn't match.");
}

#define CRANK_LINE 20   // degrees for each line

static void input_peek(PDButtons pushed, float crank)
{
	pager *p = app.pg;
	if (pushed & kButtonLeft) { app.peek.open = false; return; }
	if (!peek_loaded()) return;   // read it before answering

	int sel = find_item(app.peek.of);
	const pager_item *it = sel >= 0 ? &p->items[sel] : NULL;
	bool menu = peek_has_menu(it);
	int lines = 0;
	app.peek.crank += crank;
	for (; app.peek.crank > CRANK_LINE; app.peek.crank -= CRANK_LINE) lines++;
	for (; app.peek.crank < -CRANK_LINE; app.peek.crank += CRANK_LINE) lines--;
	if (menu) {
		if ((pushed & kButtonDown) && app.peek.pick < app.peek.menu.count - 1) app.peek.pick++;
		if ((pushed & kButtonUp) && app.peek.pick > 0) app.peek.pick--;
	} else {
		if (pushed & kButtonDown) lines += 3;
		if (pushed & kButtonUp) lines -= 3;
	}
	if (lines != 0 && app.peek.top >= 0) {   // -1: not drawn yet, so it's at the end
		app.peek.top += lines;               // drawing stops it at the end
		if (app.peek.top < 0) app.peek.top = 0;
	}

	if (!it || it->answered) return;
	if ((pushed & kButtonRight) && peek_has_suggestion(it)) {
		pager_accept(p, sel, app.peek.suggest);
	} else if (pushed & kButtonA) {
		if (menu) pager_pick(p, sel, app.peek.menu.cursor, app.peek.pick, app.peek.menu.label[app.peek.pick]);
		else if (it->finished) pager_reply(p, sel, true);
		else pager_answer(p, sel, true);
	} else if (pushed & kButtonB) {
		if (it->finished) pager_reply(p, sel, false);
		else pager_answer(p, sel, false);
	} else {
		return;
	}
	app.peek.open = false;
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
	snprintf(app.list.selected, sizeof app.list.selected, "%s", it->address);
	if (pushed & kButtonRight) peek_open(sel);
	else if (it->answered) return;
	else if (pushed & kButtonA) {
		// A menu or a reply needs reading first; a permission is approved here.
		if (it->finished || is_question(it)) peek_open(sel);
		else pager_answer(p, sel, true);
	} else if ((pushed & kButtonB) && !it->finished) {
		pager_answer(p, sel, false);
	}
}

void input(void)
{
	PDButtons held, pushed, released;
	pd->system->getButtonState(&held, &pushed, &released);
#ifdef FRAME_DUMP
	pushed |= test_pushed;
	test_pushed = 0;
#endif
	float crank = pd->system->getCrankChange();
	if (held || pushed || released || crank != 0) {
		app.pace.last_input = now();
		redraw();
	}
	if (app.form.keyboard || app.form.editing) return;   // the keyboard has the buttons
	if (list_ready() && !as_drawn()) pushed &= ~(kButtonA | kButtonB | kButtonRight);

	if (app.phase == SETUP) input_setup(pushed);
	else if (app.phase == DOWN) { if (pushed & kButtonA) link_retry_now(); }
	else if (app.phase == RUNNING && app.link.pairing && app.ssh->state == SSH_HOSTKEY) input_fingerprint(pushed);
	else if (!list_ready()) return;
	else if (app.peek.open) input_peek(pushed, crank);
	else input_list(pushed);
}
