// First-time setup: what the Mac needs, the form, the address dial, and the
// host key check. link.c does the connecting.
#include "draw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "randomart.h"

#define FORM_W     (KB_X - 2 * MARGIN)   // all left of the keyboard, which slides in from the right
#define FIELD_Y(i) (32 + (i) * 46)
#define BUTTON_Y   (FIELD_Y(F_CONNECT) + 2)

static char *value_of(int field, size_t *cap)
{
	switch (field) {
	case F_HOST:     *cap = sizeof app.form.host; return app.form.host;
	case F_USER:     *cap = sizeof app.form.user; return app.form.user;
	case F_PASSWORD: *cap = sizeof app.form.password; return app.form.password;
	}
	*cap = 0;
	return NULL;
}

static bool all_filled(void) { return app.form.host[0] && app.form.user[0] && app.form.password[0]; }

static void clear_error(void) { app.form.error[0] = app.form.error_title[0] = 0; }

// ---------------------------------------------------------------- the dial

// Reads "192.168.1.20" into the dial. False if it isn't that.
static bool read_address(const char *s, int value[4])
{
	for (int i = 0; i < 4; i++) {
		char *end;
		long v = *s >= '0' && *s <= '9' ? strtol(s, &end, 10) : -1;
		if (v < 0 || v > 255 || *end != (i < 3 ? '.' : 0)) return false;
		value[i] = (int)v;
		s = end + 1;
	}
	return true;
}

static void open_dial(void)
{
	int value[4] = { 192, 168, 1, 1 };
	if (app.form.host[0] && !read_address(app.form.host, value)) return;
	memcpy(app.form.dial.value, value, sizeof value);
	app.form.dial.part = 3;
	app.form.dial.crank = 0;
	app.form.dial.open = true;
}

static void keep_address(void)
{
	const int *v = app.form.dial.value;
	snprintf(app.form.host, sizeof app.form.host, "%d.%d.%d.%d", v[0], v[1], v[2], v[3]);
}

static void type_into(int field)
{
	app.form.want_text = app.form.edit_field = field;
	app.form.draft[0] = 0;
	app.form.editing = true;
	clear_error();
}

#define CRANK_STEP   30     // degrees for one number: 12 a turn
#define REPEAT_AFTER 400    // ms a button is held before it repeats
#define REPEAT_EVERY 60

static void input_dial(PDButtons pushed, PDButtons held, float crank)
{
	static uint32_t repeat_at;
	int step = 0;
	PDButtons up_down = kButtonUp | kButtonDown;
	if (pushed & up_down) {
		step = pushed & kButtonUp ? 1 : -1;
		repeat_at = now() + REPEAT_AFTER;
	} else if ((held & up_down) && past(repeat_at)) {
		step = held & kButtonUp ? 1 : -1;
		repeat_at = now() + REPEAT_EVERY;
	}
	app.form.dial.crank += crank;
	for (; app.form.dial.crank >= CRANK_STEP; app.form.dial.crank -= CRANK_STEP) step++;
	for (; app.form.dial.crank <= -CRANK_STEP; app.form.dial.crank += CRANK_STEP) step--;

	if (step) redraw();
	int *v = &app.form.dial.value[app.form.dial.part];
	*v += step;
	if (*v < 0) *v = 0;
	if (*v > 255) *v = 255;
	if ((pushed & kButtonRight) && app.form.dial.part < 3) { app.form.dial.part++; app.form.dial.crank = 0; }
	if ((pushed & kButtonLeft) && app.form.dial.part > 0) { app.form.dial.part--; app.form.dial.crank = 0; }
	if (pushed & kButtonA) {
		keep_address();
		app.form.dial.open = false;
		app.form.field = F_USER;
	} else if (pushed & kButtonB) {
		keep_address();
		app.form.dial.open = false;
		type_into(F_HOST);
	}
}

// Digits at twice the mono font's size.
static void draw_big_digits(const char *s, int cx, int y, LCDColor c)
{
	static LCDBitmap *line;
	if (!line) line = pd->graphics->newBitmap(8 * 3, 16, kColorClear);
	if (!line) { draw_centred(font.fp, s, cx, y + 8, c); return; }
	pd->graphics->clearBitmap(line, kColorClear);
	pd->graphics->pushContext(line);
	draw_text(font.fp, s, 0, 0, kColorBlack);
	pd->graphics->popContext();
	pd->graphics->setDrawMode(c == kColorWhite ? kDrawModeFillWhite : kDrawModeCopy);
	pd->graphics->drawScaledBitmap(line, cx - (int)strlen(s) * 8, y, 2.0f, 2.0f);
	pd->graphics->setDrawMode(kDrawModeCopy);
}

static void draw_dial(void)
{
	draw_header("Your Mac's address", "Set up", NULL, PILL_BLACK);
	enum { BOX_W = 72, BOX_H = 52, GAP = 16, TOP = 78 };
	int x = (W - 4 * BOX_W - 3 * GAP) / 2;
	for (int i = 0; i < 4; i++, x += BOX_W + GAP) {
		bool on = i == app.form.dial.part;
		char text[8];
		snprintf(text, sizeof text, "%d", app.form.dial.value[i]);
		int cx = x + BOX_W / 2;
		if (on) {
			pd->graphics->fillRoundRect(x, TOP, BOX_W, BOX_H, 8, kColorBlack);
			pd->graphics->fillTriangle(cx, TOP - 12, cx + 6, TOP - 5, cx - 6, TOP - 5, kColorBlack);
			pd->graphics->fillTriangle(cx - 6, TOP + BOX_H + 5, cx + 6, TOP + BOX_H + 5, cx, TOP + BOX_H + 12, kColorBlack);
		} else {
			pd->graphics->drawRoundRect(x, TOP, BOX_W, BOX_H, 8, 2, kColorBlack);
		}
		draw_big_digits(text, cx, TOP + 10, on ? kColorWhite : kColorBlack);
		if (i < 3) pd->graphics->fillEllipse(x + BOX_W + GAP / 2 - 2, TOP + BOX_H - 8, 5, 5, 0, 360, kColorBlack);
	}
	const char *hint = "Crank to change the black part";
	int hx = (W - width_of(font.small, hint) - 20) / 2;
	key_mark('C', hx, 160, kColorBlack);
	draw_text(font.small, hint, hx + 20, 158, kColorBlack);
	legend l = { .a = "Done", .b = "Keyboard" };
	if (app.form.dial.part < 3) { l.arrow = 'R'; l.arrow_does = "Next part"; }
	else { l.arrow = 'L'; l.arrow_does = "Previous"; }
	draw_footer(l);
}

// ---------------------------------------------------------------- what the Mac needs

static void draw_intro(void)
{
	draw_header("Chaperone", "Set up", NULL, PILL_BLACK);
	draw_text(font.big, "First, on your Mac", 12, 36, kColorBlack);
	static const struct { const char *what, *where; } need[] = {
		{ "Join the same Wi-Fi as this Playdate", NULL },
		{ "Turn on Remote Login", "System Settings > General > Sharing" },
		{ "Have Herdr running", NULL },
	};
	int y = 74;
	for (int i = 0; i < 3; i++) {
		char n[4];
		snprintf(n, sizeof n, "%d", i + 1);
		pd->graphics->drawEllipse(12, y, 20, 20, 1, 0, 360, kColorBlack);
		draw_centred(font.tiny, n, 22, y + 2, kColorBlack);
		draw_text(font.small, need[i].what, 42, y, kColorBlack);
		y += 22;
		if (need[i].where) { draw_text(font.tiny, need[i].where, 42, y - 2, kColorBlack); y += 16; }
		y += 10;
	}
	draw_footer((legend){ .a = "All set" });
}

// ---------------------------------------------------------------- the form

static void draw_error_card(int x, int y, int w)
{
	int lines = count_lines(font.small, app.form.error, w - 20, 7);
	pd->graphics->drawRoundRect(x, y, w, 36 + lines * PITCH, 8, 3, kColorBlack);
	icon_warn(x + 10, y + 9, kColorBlack);
	draw_line(font.bold, app.form.error_title, x + 32, y + 7, w - 40, kColorBlack);
	draw_para(font.small, app.form.error, x + 10, y + 28, w - 20, 7, kColorBlack, kAlignTextLeft);
}

static void draw_form(void)
{
	draw_header("Chaperone", app.form.keyboard ? NULL : "Set up", NULL, PILL_BLACK);
	static const char *labels[] = { "Your Mac", "Mac user name", "Password" };
	for (int i = 0; i < F_CONNECT; i++) {
		size_t cap;
		bool editing = app.form.editing && app.form.edit_field == i, focused = !app.form.editing && app.form.field == i;
		const char *text = editing ? app.form.draft : value_of(i, &cap);
		draw_text(font.tiny, labels[i], MARGIN, FIELD_Y(i), kColorBlack);
		if (i == F_HOST && focused && !text[0]) text = "IP or name";
		draw_field(MARGIN, FIELD_Y(i) + 15, FORM_W, text, i == F_PASSWORD, focused, editing);
	}
	bool on = !app.form.editing && app.form.field == F_CONNECT;
	if (on) pd->graphics->fillRoundRect(MARGIN, BUTTON_Y, FORM_W, 28, 14, kColorBlack);
	else pd->graphics->drawRoundRect(MARGIN, BUTTON_Y, FORM_W, 28, 14, all_filled() ? 2 : 1, all_filled() ? kColorBlack : GRAY);
	draw_centred(font.bold, "Connect", MARGIN + FORM_W / 2, BUTTON_Y + 4, on ? kColorWhite : kColorBlack);

	if (app.form.keyboard || app.form.editing) {   // a short reminder under the form; the help is behind the keyboard
		static const char *short_hints[] = { "Like 192.168.1.20", "Find it with whoami", "Used once, never saved" };
		int f = app.form.editing ? app.form.edit_field : app.form.field;
		if (f < F_CONNECT) draw_line(font.small, short_hints[f], MARGIN, BUTTON_Y + 36, FORM_W, kColorBlack);
		return;
	}

	static const char *help[] = {
		"Find the IP in System Settings > Wi-Fi > Details.\n\nRemote Login must be on.",
		"Your short user name on the Mac.\n\nTo check, run whoami in Terminal.",
		"Used once, to add this Playdate's own key to the Mac.\n\nIt isn't saved here.",
		"Next you check the Mac's fingerprint.\n\nYour password waits until then.",
	};
	int px = KB_X + 6, pw = W - MARGIN - px;
	pd->graphics->fillRect(KB_X - 1, FIELD_Y(0), 2, BUTTON_Y + 28 - FIELD_Y(0), GRAY);
	if (app.form.error[0]) draw_error_card(px, FIELD_Y(0), pw);
	else draw_para(font.small, help[app.form.field], px + 4, FIELD_Y(0) - 2, pw - 4, 9, kColorBlack, kAlignTextLeft);
	draw_footer((legend){ .a = !on ? "Type" : app.form.error[0] ? "Try again" : "Connect",
	                      .b = app.form.can_cancel ? "Cancel" : NULL });
}

void draw_setup(void)
{
	if (app.form.intro) draw_intro();
	else if (app.form.dial.open) draw_dial();
	else draw_form();
}

void input_setup(PDButtons pushed, PDButtons held, float crank)
{
	if (app.form.intro) {
		if (pushed & kButtonA) {
			app.form.intro = false;
			write_file("seen", "1", 1);
		}
		return;
	}
	if (app.form.dial.open) { input_dial(pushed, held, crank); return; }

	int last = all_filled() ? F_CONNECT : F_PASSWORD;   // Connect can't be reached until then
	if (app.form.field > last) app.form.field = last;
	if ((pushed & kButtonDown) && app.form.field < last) app.form.field++;
	if ((pushed & kButtonUp) && app.form.field > 0) app.form.field--;
	if ((pushed & kButtonB) && app.form.can_cancel) { cancel_setup(); return; }
	if (!(pushed & kButtonA)) return;
	if (app.form.field == F_CONNECT) { link_pair(); return; }
	if (app.form.field == F_HOST) open_dial();   // unless the address is a name
	if (!app.form.dial.open) type_into(app.form.field);
}

void form_typed(int field, const char *text)
{
	size_t cap;
	char *value = value_of(field, &cap);
	if (!text || !value) return;
	snprintf(value, cap, "%s", text);
	app.form.field = field < F_PASSWORD || all_filled() ? field + 1 : field;
}

// ---------------------------------------------------------------- the host key check

#define ART_X     MARGIN
#define ART_Y     27
#define ART_PITCH 13   // tighter than the font's 16, but any tighter and an O looks like a Q

void draw_fingerprint(void)
{
	char fp[52], art[ART_H][ART_W + 1];
	ssh_fingerprint(app.ssh, fp);
	randomart(art, app.ssh->server_key_hash);
	draw_header("Is this your Mac?", app.cfg.host, NULL, PILL_BLACK);
	for (int i = 0; i < ART_H; i++) draw_text(font.fp, art[i], ART_X, ART_Y + i * ART_PITCH, kColorBlack);

	// "It starts KXK7 and ends twA": the first four letters and the last
	// group of the code, which is in fours.
	const char *code = fp + 7;   // after "SHA256:"
	size_t n = strlen(code), tail = n % 4 ? n % 4 : 4;
	char first[8];
	snprintf(first, sizeof first, "%.4s", code);
	int x = ART_X + ART_W * 8 + 14, y = 36;
	draw_para(font.bold, "Same picture on your Mac?", x, y, W - MARGIN - x, 2, kColorBlack, kAlignTextLeft);
	y += 2 * PITCH + 8;
	int at = x;
	at += draw_line(font.small, "It starts ", at, y, W, kColorBlack);
	draw_text(font.fp, first, at, y + 3, kColorBlack);
	at = x;
	y += PITCH + 2;
	at += draw_line(font.small, "and ends ", at, y, W, kColorBlack);
	draw_text(font.fp, code + n - tail, at, y + 3, kColorBlack);

	draw_text(font.tiny, "Run on the Mac:", x, 154, kColorBlack);
	draw_text(font.fp, "ssh-keygen -lvf /etc/ssh/ssh_host_ed25519_key.pub", 4, 171, kColorBlack);
	draw_text(font.bold, "Password is sent only after Ⓐ", MARGIN, 192, kColorBlack);
	draw_footer((legend){ .a = "It matches", .b = "It doesn't" });
}
