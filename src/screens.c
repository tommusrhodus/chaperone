// The screens, all but an agent's own (peek.c): the list, the setup form, the
// fingerprint check, and the ones that only report what's going on.
#include "draw.h"

#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------- status

// A screen with no list: an icon (or a spinner), a headline and a detail,
// centred in the space under the header, with room for `extra` below.
// icon: 's' a spinner, '!' an alert, 'w' Wi-Fi, 'o' Wi-Fi off. Returns the y
// just under the detail.
static int draw_status(int icon, const char *headline, const char *detail, int extra)
{
	int cx = W / 2;
	int n1 = count_lines(font.big, headline, W - 48, 2);
	int n2 = detail && detail[0] ? count_lines(font.small, detail, W - 72, 3) : 0;
	int total = 46 + 12 + n1 * 26 + (n2 ? 4 + n2 * PITCH : 0) + extra - 6;
	int y = HEAD_H + (H - HEAD_H - total) / 2;
	switch (icon) {
	case 's': spinner(cx, y + 22, 20); break;
	case '!': icon_alert(cx, y + 4, kColorBlack); break;
	case 'w': icon_wifi(cx, y, false, kColorBlack); break;
	case 'o': icon_wifi(cx, y, true, kColorBlack); break;
	}
	y += 46 + 12;
	draw_para(font.big, headline, cx, y, W - 48, 2, kColorBlack, kAlignTextCenter);
	y += n1 * 26;
	if (n2) {
		draw_para(font.small, detail, cx, y + 4, W - 72, 3, kColorBlack, kAlignTextCenter);
		y += 4 + n2 * PITCH;
	}
	return y;
}

// ---------------------------------------------------------------- the list

int find_item(const char *address)
{
	for (int i = 0; i < app.pg->count; i++)
		if (strcmp(app.pg->items[i].address, address) == 0) return i;
	return -1;
}

// Terminal titles often start with a spinner or symbol the fonts lack:
// U+2000 to U+2FFF (punctuation, arrows, dingbats, braille), emoji, and
// the emoji variation selector. Those are skipped.
static const char *clean_title(const char *s)
{
	for (;;) {
		const unsigned char *u = (const unsigned char *)s;
		if (u[0] == ' ') s++;
		else if (u[0] == 0xE2 || (u[0] == 0xF0 && u[1] == 0x9F) || (u[0] == 0xEF && u[1] == 0xB8 && u[2] == 0x8F))
			s += byte_at(s, 1);
		else return s;
	}
}

const char *item_name(const pager_item *it)
{
	const char *t = clean_title(it->title);
	return t[0] ? t : it->app[0] ? it->app : it->address;
}

static const char *item_detail(const pager_item *it)
{
	if (it->answered) return "Answered. Waiting for it to move on…";
	if (it->msg[0]) return it->msg;
	if (it->finished) return "Finished its turn. Read it, then say yes or no.";
	if (!strcmp(it->kind, "permission")) return "Wants your permission to go on.";
	if (!strcmp(it->kind, "question")) return "Has a question for you.";
	if (!strcmp(it->kind, "auth")) return "Needs you to sign in.";
	return "Waiting for you.";
}

bool is_question(const pager_item *it) { return !strcmp(it->kind, "question"); }

// An agent's own words are set in the mono font; Chaperone's are not.
static LCDFont *detail_font(const pager_item *it)
{
	return !it->answered && it->msg[0] ? font.mono : font.small;
}

#define ROW_H       46
#define TEXT_X      34
#define DETAIL_W    (W - 22 - TEXT_X)   // fits beside the scroll bar too

// The selected row shows up to three lines of detail.
static int selected_height(const pager_item *it)
{
	LCDFont *f = detail_font(it);
	return 28 + pitch_of(f) * count_lines(f, item_detail(it), DETAIL_W, 3) + 7;
}

// The height of rows a to b, not counting b.
static int rows_height(int a, int b, int sel, int tall)
{
	return (b - a) * ROW_H + (sel >= a && sel < b ? tall - ROW_H : 0);
}

static void draw_row(const pager_item *it, int y, int h, bool selected, int right)
{
	bool solid = selected && !it->answered;   // answered: Ⓐ and Ⓑ do nothing, so an outline
	LCDColor c = solid ? kColorWhite : kColorBlack;
	if (solid) pd->graphics->fillRoundRect(4, y, right - 4, h - 2, 6, kColorBlack);
	else if (selected) pd->graphics->drawRoundRect(4, y, right - 4, h - 2, 6, 2, kColorBlack);
	int t = selected ? 5 : 3;     // the card's top padding
	icon_kind(it, 12, y + t + 3, c);

	int aw = width_of(font.tiny, it->address), tr = right - 10;
	draw_text(font.tiny, it->address, tr - aw, y + t + 3, c);
	draw_line(it->answered && !selected ? font.small : font.bold, item_name(it), TEXT_X, y + t, tr - aw - 10 - TEXT_X, c);

	// Roobert's baseline is 17 px down its cell; put the mono font's there too.
	LCDFont *df = detail_font(it);
	int dy = y + t + 20 + (df == font.mono ? 17 - MONO_ASCENT : 0);
	if (selected) draw_para(df, item_detail(it), TEXT_X, dy, DETAIL_W, 3, c, kAlignTextLeft);
	else draw_line(df, item_detail(it), TEXT_X, dy, tr - TEXT_X, c);
	if (!selected) pd->graphics->drawLine(TEXT_X, y + h - 1, tr, y + h - 1, 1, GRAY);
}

static void draw_list(void)
{
	pager *p = app.pg;
	char label[32], pill[32];
	snprintf(label, sizeof label, "%d agent%s", p->agents, p->agents == 1 ? "" : "s");
	snprintf(pill, sizeof pill, "%d waiting", p->count);
	draw_header("Chaperone", label, p->count ? pill : NULL);

	if (p->count == 0) {
		icon_mug(W / 2, 54, kColorBlack);
		draw_centred(font.big, "Nobody's waiting", W / 2, 112, kColorBlack);
		char detail[96];
		if (p->agents == 0) snprintf(detail, sizeof detail, "No agents are running on the Mac right now.");
		else snprintf(detail, sizeof detail, "Watching %d agent%s. Any that need an answer show up here.",
		              p->agents, p->agents == 1 ? "" : "s");
		draw_para(font.small, detail, W / 2, 146, W - 96, 2, kColorBlack, kAlignTextCenter);
		draw_footer(NULL, 0);
		return;
	}

	int sel = find_item(app.list.selected);
	if (sel < 0) sel = 0;
	pager_item *it = &p->items[sel];

	// Scroll so the selected row, which is taller, fits; then fill the space below.
	int area = LIST_BOTTOM - LIST_Y, tall = selected_height(it), *top = &app.list.top;
	if (*top > sel) *top = sel;
	while (*top < sel && rows_height(*top, sel + 1, sel, tall) > area) ++*top;
	while (*top > 0 && rows_height(*top - 1, p->count, sel, tall) <= area) --*top;
	bool scrolls = rows_height(0, p->count, sel, tall) > area;

	pd->graphics->setClipRect(0, LIST_Y, W, area);
	int y = LIST_Y + 2;
	for (int i = *top; i < p->count && y < LIST_BOTTOM; i++) {
		int h = i == sel ? tall : ROW_H;
		draw_row(&p->items[i], y, h, i == sel, scrolls ? W - 12 : W - 4);
		y += h;
	}
	pd->graphics->clearClipRect();
	if (scrolls) scroll_bar(LIST_Y + 4, area - 8, (area - 8) * 3 / (p->count + 2), sel, p->count - 1, kColorBlack);

	if (it->answered) {
		hint h[] = { {'V', "Move"}, {'R', "Read screen"} };
		draw_footer(h, 2);
	} else if (it->finished) {
		hint h[] = { {'A', "Read and reply"}, {'V', "Move"} };
		draw_footer(h, 2);
	} else if (is_question(it)) {
		hint h[] = { {'A', "See options"}, {'B', "Dismiss"}, {'V', "Move"} };
		draw_footer(h, 3);
	} else {
		hint h[] = { {'A', "Approve"}, {'B', "Deny"}, {'R', "Read screen"} };
		draw_footer(h, 3);
	}
}

// ---------------------------------------------------------------- setup

#define FORM_W   (KB_X - 2 * MARGIN)
#define FIELD_Y(i) (32 + (i) * 46)
#define BUTTON_Y   (FIELD_Y(F_CONNECT) + 2)

#define CARET_MS 500

static bool caret_on(void)
{
#ifdef DEMO
	return true;   // so frame dumps always catch it
#endif
	redraw_in(CARET_MS - now() % CARET_MS);
	return (now() / CARET_MS) % 2 == 0;
}

#define MAX_DOTS ((FORM_W - 24) / 10)

static void draw_dots(int n, int x, int y, LCDColor c)
{
	for (int i = 0; i < n; i++) pd->graphics->fillEllipse(x + i * 10, y, 7, 7, 0, 360, c);
}

// First-time setup: three fields and a button, all left of x = 222 so the
// keyboard, which slides in from the right, never covers them.
static void draw_setup(void)
{
	draw_header("Chaperone", app.form.keyboard ? NULL : "Set up", NULL);
	static const char *labels[] = { "Mac address", "User name on the Mac", "Mac password" };
	const char *values[] = { app.form.host, app.form.user, app.form.password };

	for (int i = 0; i < F_CONNECT; i++) {
		int y = FIELD_Y(i), by = y + 15;
		bool editing = app.form.editing && app.form.edit_field == i;
		bool focused = !app.form.editing && app.form.field == i;
		const char *v = editing ? app.form.draft : values[i];
		draw_text(font.tiny, labels[i], MARGIN, y, kColorBlack);
		LCDColor c = focused ? kColorWhite : kColorBlack;
		if (focused) pd->graphics->fillRoundRect(MARGIN, by, FORM_W, 26, 4, kColorBlack);
		else pd->graphics->drawRoundRect(MARGIN, by, FORM_W, 26, 4, editing ? 2 : 1, kColorBlack);

		int tx = MARGIN + 8, end = tx;
		if (i == F_PASSWORD && v[0]) {
			int n = (int)strlen(v);
			if (n > MAX_DOTS) n = MAX_DOTS;
			draw_dots(n, tx, by + 10, c);
			end = tx + n * 10;
		} else if (v[0]) {
			end = tx + (editing ? draw_line_end(font.small, v, tx, by + 3, FORM_W - 22, c)
			                    : draw_line(font.small, v, tx, by + 3, FORM_W - 16, c));
		} else if (focused) {
			draw_text(font.small, "Press Ⓐ to type", tx, by + 3, kColorWhite);
		}
		if (editing && caret_on()) pd->graphics->fillRect(end + 1, by + 4, 2, 18, kColorBlack);
	}

	bool on = !app.form.editing && app.form.field == F_CONNECT;
	if (on) pd->graphics->fillRoundRect(MARGIN, BUTTON_Y, FORM_W, 28, 14, kColorBlack);
	else pd->graphics->drawRoundRect(MARGIN, BUTTON_Y, FORM_W, 28, 14, 2, kColorBlack);
	draw_centred(font.bold, "Connect", MARGIN + FORM_W / 2, BUTTON_Y + 4, on ? kColorWhite : kColorBlack);

	if (app.form.keyboard || app.form.editing) {   // a short reminder under the form; the help is behind the keyboard
		static const char *short_hints[] = {
			"Like 192.168.1.20",
			"Find it with whoami",
			"Used once, never saved",
		};
		int f = app.form.editing ? app.form.edit_field : app.form.field;
		if (f < F_CONNECT) draw_para(font.small, short_hints[f], MARGIN, BUTTON_Y + 36, FORM_W, 1, kColorBlack, kAlignTextLeft);
		return;
	}

	static const char *hints[] = {
		"Your Mac's IP address, from System Settings > Wi-Fi > Details.\n\nTurn on Remote Login in General > Sharing.",
		"Your short user name on the Mac.\n\nTo check, run whoami in Terminal.",
		"Used once, to add this Playdate's own key to the Mac.\n\nIt isn't saved here.",
		"Next you'll check the Mac's fingerprint.\n\nYour password is sent only after that.",
	};
	int px = KB_X + 6, pw = W - MARGIN - px;
	if (app.form.error[0]) {
		int ey = FIELD_Y(0);
		pd->graphics->fillRoundRect(px, ey, pw, BUTTON_Y + 28 - ey, 6, kColorBlack);
		pd->graphics->fillTriangle(px + 19, ey + 8, px + 30, ey + 27, px + 8, ey + 27, kColorWhite);
		pd->graphics->fillRect(px + 18, ey + 14, 3, 7, kColorBlack);
		pd->graphics->fillRect(px + 18, ey + 23, 3, 2, kColorBlack);
		draw_para(font.bold, app.form.error, px + 10, ey + 36, pw - 20, 6, kColorWhite, kAlignTextLeft);
	} else {
		pd->graphics->fillRect(KB_X - 1, FIELD_Y(0), 2, BUTTON_Y + 28 - FIELD_Y(0), GRAY);
		draw_para(font.small, hints[app.form.field], px + 4, FIELD_Y(0) - 2, pw - 4, 9, kColorBlack, kAlignTextLeft);
	}
	hint edit[] = { {'A', "Edit"}, {'V', "Move"} }, go[] = { {'A', "Connect"}, {'V', "Move"} };
	draw_footer(app.form.field == F_CONNECT ? go : edit, 2);
}

// ---------------------------------------------------------------- fingerprint

// The host key check. The fingerprint is drawn in a monospaced face at
// twice its size, so I, l and 1, and O and 0, can't be mistaken.
static void draw_big_mono(const char *s, size_t cps, int x, int y)
{
	static LCDBitmap *line;
	if (!line) line = pd->graphics->newBitmap(8 * 24, 16, kColorClear);
	if (!line) { draw_cps(font.fp, s, cps, x, y, kColorBlack); return; }
	pd->graphics->clearBitmap(line, kColorClear);
	pd->graphics->pushContext(line);
	draw_cps(font.fp, s, cps, 0, 0, kColorBlack);
	pd->graphics->popContext();
	pd->graphics->drawScaledBitmap(line, x, y, 2.0f, 2.0f);
}

static void draw_fingerprint(void)
{
	char fp[52];
	ssh_fingerprint(app.ssh, fp);
	draw_header("Is this your Mac?", app.cfg.host, NULL);

	int bx = MARGIN, by = 32, bw = W - 2 * MARGIN, bh = 80;
	pd->graphics->drawRoundRect(bx, by, bw, bh, 6, 2, kColorBlack);
	pd->graphics->fillRect(bx + 12, by - 2, width_of(font.tiny, "SHA256:") + 8, 4, kColorWhite);
	draw_text(font.tiny, "SHA256:", bx + 16, by - 7, kColorBlack);
	const char *hash = fp + 7;      // after "SHA256:"
	size_t n = codepoints(hash), first = (n + 1) / 2;
	int lx = bx + (bw - (int)first * 16) / 2;
	draw_big_mono(hash, first, lx, by + 12);
	draw_big_mono(hash + byte_at(hash, first), n - first, lx, by + 42);

	draw_text(font.small, "On the Mac, run this in Terminal and compare:", MARGIN, 118, kColorBlack);
	draw_text(font.fp, "ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub", MARGIN, 140, kColorBlack);
	draw_para(font.bold, "Your password is sent only if you press Ⓐ. If anything differs, press Ⓑ.",
	          MARGIN, 164, W - 2 * MARGIN, 2, kColorBlack, kAlignTextLeft);
	hint h[] = { {'A', "It matches, send password"}, {'B', "Cancel"} };
	draw_footer(h, 2);
}

// ---------------------------------------------------------------- what's going on

static const char WHY_NETWORK[] = "Chaperone needs it to reach your Mac.";

// Not connected: why, and how long until the next try.
static void draw_down(void)
{
	draw_header("Chaperone", "Offline", NULL);
	int by = draw_status('o', "Not connected", app.message, 34) + 12;
	int wait = (int)app.link.retry_wait, left = past(app.link.retry_at) ? 0 : (int)(app.link.retry_at - now());
	int bw = 120, bx = (W - bw) / 2;
	pd->graphics->drawRoundRect(bx, by, bw, 8, 4, 1, kColorBlack);
	pd->graphics->fillRoundRect(bx, by, bw - bw * left / wait, 8, 4, kColorBlack);
	char again[48];
	snprintf(again, sizeof again, "Trying again in %d s. Ⓐ tries now.", (left + 999) / 1000);
	draw_centred(font.small, again, W / 2, by + 11, kColorBlack);
	redraw_in(200);
}

static void draw_pairing(void)
{
	draw_header("Chaperone", "Setting up", NULL);
	if (app.phase == RUNNING && app.ssh->state >= SSH_AUTH)
		draw_status('s', "Adding this Playdate's key…", "Logging in with your password, once.", 0);
	else if (app.phase == ASKING)
		draw_status('w', app.message, WHY_NETWORK, 0);
	else
		draw_status('s', app.message, NULL, 0);
}

void draw_screen(void)
{
	pd->graphics->clear(kColorWhite);
	pd->graphics->setDrawMode(kDrawModeCopy);
	if (app.phase == SETUP) {
		draw_setup();
	} else if (app.phase == BROKEN) {
		draw_header("Chaperone", "Stopped", NULL);
		draw_status('!', "Chaperone stopped", app.message, 0);
	} else if (list_ready()) {
		if (app.peek.open) peek_draw(); else draw_list();
	} else if (app.link.pairing) {
		if (app.phase == RUNNING && app.ssh->state == SSH_HOSTKEY) draw_fingerprint(); else draw_pairing();
	} else if (app.phase == DOWN) {
		draw_down();
	} else if (app.phase == ASKING) {
		draw_header("Chaperone", "Permission", NULL);
		draw_status('w', app.message, WHY_NETWORK, 0);
	} else {
		draw_header("Chaperone", "Connecting", NULL);
		draw_status('s', app.message, NULL, 0);
	}
}
