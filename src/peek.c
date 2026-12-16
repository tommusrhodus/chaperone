// One agent's screen, as herdr sent it, with its answers underneath: the
// options on the agent's own menu, or replies to one that has finished.
#include "draw.h"

#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------- layout

// The screen text, tidied for these fonts: trailing blanks go, box borders
// become ruled lines or a bar on the left, and the symbols agents use (but
// the fonts lack) become plain ones.
// It's worked out once for each screen.
typedef enum { TEXT, RULE, BOXED } line_kind;
#define MAX_LINES 900
#define TEXT_LEFT 12                        // the panel is 4 px in, and its text 8 px more
#define TEXT_W    (W - 2 * TEXT_LEFT - 6)   // clear of the scroll bar
static struct {
	int    serial;      // which screen this is, or -1 (opening one sets that)
	size_t len;         // and how much of it
	char   text[PAGER_SCREEN_SIZE];
	struct { const char *s; size_t cps; line_kind kind; } line[MAX_LINES];
	int    count;
} layout;

void peek_forget_layout(void) { layout.serial = -1; }

static void add_line(const char *s, size_t cps, line_kind kind)
{
	if (layout.count == MAX_LINES) return;
	layout.line[layout.count].s = s;
	layout.line[layout.count].cps = cps;
	layout.line[layout.count].kind = kind;
	layout.count++;
}

static bool is_box(uint32_t c) { return c >= 0x2500 && c <= 0x259F; }
static bool is_vbar(uint32_t c) { return c == 0x2502 || c == 0x2503 || c == 0x2551; }

static const char *plain(uint32_t c)
{
	switch (c) {
	case 0x23FA: case 0x25CF: case 0x2733: case 0x273B: case 0x2722: case 0x2736: case 0x273D: return "*";
	case 0x2022: case 0x00B7: case 0x2013: case 0x2014: return "-";
	case 0x276F: case 0x25B6: case 0x25BA: case 0x23F5: case 0x203A: return ">";
	case 0x25C0: case 0x2039: return "<";
	case 0x2192: return "->";
	case 0x2190: return "<-";
	case 0x2191: return "^";
	case 0x2193: return "v";
	case 0x2713: case 0x2714: return "v";
	case 0x2717: case 0x2718: case 0x00D7: return "x";
	case 0x26A0: return "!";
	case 0x23BF: case 0x00A0: return " ";
	case 0x2550: return "=";
	}
	if (c >= 0x2800 && c <= 0x28FF) return "*";      // braille spinners
	if (c >= 0x2580 && c <= 0x259F) return " ";      // block art
	if (is_vbar(c)) return "|";
	if (is_box(c)) return (c == 0x2500 || c == 0x2501) ? "-" : "+";
	return NULL;
}

static bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

// Copies a line's text to out, swapping the symbols the mono font lacks for
// plain ones. Returns where the copy ends.
static char *copy_plain(char *out, const char *end, const char *a, const char *b)
{
	while (a < b && out < end) {
		const char *from = a;
		uint32_t c = utf8_next(&a);
		const char *sub = c == '\t' ? " " : c < 0x80 || (c != 0xA0 && has_glyph(font.mono, c)) ? NULL : plain(c);
		const char *s = sub ? sub : from;
		size_t n = sub ? strlen(sub) : (size_t)(a - from);
		if (out + n < end) { memcpy(out, s, n); out += n; }
	}
	*out++ = 0;
	return out;
}

// A line with no text: what its box-drawing characters make of it.
static bool no_text(const char *a, const char *b, line_kind *kind)
{
	bool across = false, down = false;
	while (a < b) {
		uint32_t c = utf8_next(&a);
		if (is_vbar(c)) down = true;
		else if (is_box(c)) across = true;
		else if (c != ' ' && c != '\t' && c != '\r') return false;
	}
	*kind = across ? RULE : down ? BOXED : TEXT;
	return true;
}

// Takes the blanks and a box's side borders off a line. True if it had one.
static bool unbox(const char **a, const char **b)
{
	while (*a < *b && is_blank(**a)) ++*a;
	const char *q = *a;
	bool boxed = is_vbar(utf8_next(&q));
	if (boxed) { *a = q; if (*a < *b && **a == ' ') ++*a; }
	while (*b > *a && is_blank((*b)[-1])) --*b;
	if (boxed && *b - *a >= 3 && ((unsigned char)(*b)[-3] & 0xF0) == 0xE0) {
		q = *b - 3;
		if (is_vbar(utf8_next(&q))) *b -= 3;
	}
	while (*b > *a && is_blank((*b)[-1])) --*b;
	return boxed;
}

// Lays out the first len bytes of the screen (all of it, or what's above a menu).
static void lay_out(size_t len)
{
	const char *s = app.pg->screen, *limit = s + len;
	char *out = layout.text;
	const char *end = layout.text + sizeof layout.text - 8;
	int width = TEXT_W;
	layout.count = 0;
	while (s < limit && *s && layout.count < MAX_LINES) {
		const char *nl = memchr(s, '\n', (size_t)(limit - s));
		const char *a = s, *b = nl ? nl : limit;
		s = nl ? nl + 1 : limit;

		line_kind kind;
		if (no_text(a, b, &kind)) { add_line(out, 0, kind); continue; }
		kind = unbox(&a, &b) ? BOXED : TEXT;
		const char *at = out;
		out = copy_plain(out, end, a, b);
		for (size_t left = codepoints(at); left > 0 && layout.count < MAX_LINES; ) {
			size_t n = line_break(font.mono, at, left, kind == BOXED ? width - 10 : width);
			add_line(at, n, kind);
			at += byte_at(at, n);
			left -= n;
			if (left > 0 && *at == ' ') { at++; left--; }
		}
	}
	while (layout.count > 0 && layout.line[layout.count - 1].kind == TEXT && layout.line[layout.count - 1].cps == 0) layout.count--;
	layout.serial = app.pg->screen_serial;
	layout.len = len;
}

// ---------------------------------------------------------------- what's open

void peek_open(int index)
{
	const pager_item *it = &app.pg->items[index];
	snprintf(app.peek.of, sizeof app.peek.of, "%s", it->address);
	snprintf(app.peek.name, sizeof app.peek.name, "%s", pager_name(it));   // it may leave the list
	app.peek.serial = app.pg->screen_serial;
	app.peek.finished = it->finished;
	app.peek.turn = it->turn;
	app.peek.status_ms = it->status_ms;
	app.peek.top = -1;   // start at the end, where the question is
	app.peek.read_serial = -1;
	app.peek.crank = 0;
	app.peek.open = true;
	peek_forget_layout();   // serials restart after a reconnect
	pager_read_screen(app.pg, index);
}

bool peek_loaded(void)
{
	return app.pg->screen_serial != app.peek.serial;
}

// Whether the agent has moved on to something its open screen doesn't show:
// another request, or another reply. (Reading a finished agent's reply on the
// Mac changes its status too, so only a new turn counts for those.)
static bool peek_outdated(const pager_item *it)
{
	return it->finished != app.peek.finished ||
	       (it->finished ? it->turn != app.peek.turn : it->status_ms != app.peek.status_ms);
}

// The replies to an agent that has finished a turn.
static void offer_replies(void)
{
	menu *m = &app.peek.menu;
	memset(m, 0, sizeof *m);
	app.peek.suggested = -1;
	bool suggests = menu_find_suggestion(app.pg->screen, app.peek.suggest, sizeof app.peek.suggest, &m->start);
	snprintf(m->label[m->count++], MENU_LABEL_SIZE, "Yes");
	snprintf(m->label[m->count++], MENU_LABEL_SIZE, "No");
	if (suggests) {
		app.peek.suggested = m->count;
		snprintf(m->label[m->count++], MENU_LABEL_SIZE, "%s", app.peek.suggest);
	}
	app.peek.type = m->count;
	snprintf(m->label[m->count++], MENU_LABEL_SIZE, "Type something");
}

#define HINT_MS 4000   // it covers some of the text, so not for long

void peek_follow(void)
{
	pager *p = app.pg;
	if (app.form.editing) return;   // a reply is being typed: peek_typed checks what it's for
	int i = find_item(app.peek.of);
	const pager_item *it = i >= 0 ? &p->items[i] : NULL;
	if (it && !it->answered && peek_outdated(it)) { peek_open(i); return; }
	if (!peek_loaded() || app.peek.read_serial == p->screen_serial) return;

	app.peek.read_serial = p->screen_serial;
	app.peek.hint_until = now() + HINT_MS;
	app.peek.suggested = app.peek.type = -1;
	if (it && it->finished) offer_replies();
	else if (!it || !menu_find(p->screen, &app.peek.menu)) app.peek.menu.count = 0;
	app.peek.pick = app.peek.menu.count ? app.peek.menu.cursor : 0;
	app.peek.pick_top = 0;
}

bool peek_has_menu(const pager_item *it)
{
	return it && !it->answered && !is_auth(it) && peek_loaded() && app.peek.menu.count >= 2;
}

void peek_typed(const char *text)
{
	if (!text || !text[0] || !app.peek.open || !list_ready()) return;
	int i = find_item(app.peek.of);
	if (i < 0 || app.pg->items[i].answered || peek_outdated(&app.pg->items[i])) return;   // the screen shows what's new
	pager_type(app.pg, i, text);
	app.peek.open = false;
}

// ---------------------------------------------------------------- drawing

#define PANEL_Y (HEAD_H + 3)

// The laid-out lines from app.peek.top, white on a black panel that ends at
// bottom, with a scroll bar when they don't all fit.
static void draw_panel(int bottom)
{
	int pitch = pitch_of(font.mono), top_y = PANEL_Y + 4, shown = (bottom - 3 - top_y) / pitch;
	pd->graphics->fillRoundRect(4, PANEL_Y, W - 8, bottom - PANEL_Y, 6, kColorBlack);
	if (shown < 1) shown = 1;
	int max_top = layout.count > shown ? layout.count - shown : 0;
	if (app.peek.top < 0 || app.peek.top > max_top) app.peek.top = max_top;
	app.peek.more = max_top > 0;
	// The hint to use the crank is 50 px tall, in the panel's corner.
	app.peek.crank_y = app.peek.more && bottom - PANEL_Y > 100 ? bottom - 6 : 0;

	for (int i = 0; i < shown && app.peek.top + i < layout.count; i++) {
		int k = app.peek.top + i, x = TEXT_LEFT, y = top_y + i * pitch;
		if (layout.line[k].kind == RULE) {
			pd->graphics->drawLine(x, y + pitch / 2, x + TEXT_W, y + pitch / 2, 1, kColorWhite);
			continue;
		}
		if (layout.line[k].kind == BOXED) {
			pd->graphics->fillRect(x, y, 2, pitch, kColorWhite);
			x += 10;
		}
		draw_cps(font.mono, layout.line[k].s, layout.line[k].cps, x, y, kColorWhite);
	}
	int track = bottom - PANEL_Y - 12;
	if (app.peek.more) scroll_bar(W - 11, PANEL_Y + 6, track, track * shown / layout.count, app.peek.top, max_top, kColorWhite);
}

#define OPT_H     23
#define OPT_SHOWN 5
#define OPT_X     30

// The options, with the highlighted one over two lines if it needs them. The
// panel gets the height that's left.
static void draw_options(void)
{
	const menu *m = &app.peek.menu;
	int n = m->count, shown = n < OPT_SHOWN ? n : OPT_SHOWN, pick = app.peek.pick;
	if (app.peek.pick_top > pick) app.peek.pick_top = pick;
	if (pick >= app.peek.pick_top + shown) app.peek.pick_top = pick - shown + 1;
	int right = n > shown ? W - 10 : W - 4, text_w = right - OPT_X - 8;
	int tag_w = width_of(font.tiny, "suggested") + 10;
	int wide = pick == app.peek.suggested ? text_w - tag_w : text_w;
	int pick_h = OPT_H + (count_lines(font.small, m->label[pick], wide, 2) - 1) * PITCH;
	int oy = FOOT_Y - 2 - (shown - 1) * OPT_H - pick_h;

	draw_panel(oy - 3);
	for (int i = 0, y = oy; i < shown; i++) {
		int k = app.peek.pick_top + i, h = k == pick ? pick_h : OPT_H;
		bool on = k == pick, tagged = k == app.peek.suggested;
		LCDColor c = on ? kColorWhite : kColorBlack;
		if (on) pd->graphics->fillRoundRect(4, y, right - 4, h - 1, 10, kColorBlack);
		char num[12];
		snprintf(num, sizeof num, "%d", k + 1);
		draw_text(font.tiny, num, 22 - width_of(font.tiny, num), y + 4, c);
		int w = tagged ? text_w - tag_w : text_w;
		if (on) draw_para(font.small, m->label[k], OPT_X, y + 1, w, 2, c, kAlignTextLeft);
		else draw_line(font.small, m->label[k], OPT_X, y + 1, w, c);
		if (tagged) draw_text(font.tiny, "suggested", right - 8 - tag_w + 10, y + 4, c);
		y += h;
	}
	int track = FOOT_Y - 6 - oy;
	if (n > shown) scroll_bar(W - 6, oy + 2, track, track * shown / n, app.peek.pick_top, n - shown, kColorBlack);
}

// A reply being typed. The keyboard covers the right of the screen.
static void draw_typing(void)
{
	draw_panel(FOOT_Y - 40);
	draw_field(4, FOOT_Y - 34, KB_X - 12, app.form.draft, false, false, true);
	draw_line(font.small, "Reply, then OK to send", MARGIN, FOOT_Y - 4, KB_X - 2 * MARGIN, kColorBlack);
}

void peek_draw(void)
{
	pager *p = app.pg;
	int i = find_item(app.peek.of);
	const pager_item *it = i >= 0 ? &p->items[i] : NULL;
	const char *state = !it ? "moved on" : it->answered ? "answered" : it->finished ? "finished" : "waiting";
	draw_header(app.peek.name, NULL, app.form.keyboard ? NULL : state,
	            it && pager_needs_answer(it) ? PILL_BLACK : PILL_OUTLINE);
	app.peek.crank_y = 0;

	legend l = { .arrow = 'L', .arrow_does = "Back" };
	if (!peek_loaded()) {
		spinner(W / 2, 100, 14);
		draw_centred(font.small, "Reading the screen…", W / 2, 128, kColorBlack);
		draw_footer(l);
		return;
	}
	bool options = peek_has_menu(it);
	size_t len = options ? app.peek.menu.start : strlen(p->screen);
	if (layout.serial != p->screen_serial || layout.len != len) lay_out(len);
	if (app.form.editing && app.form.edit_field == F_REPLY) { draw_typing(); return; }

	if (options) {
		draw_options();
		l.a = it->finished ? "Send" : "Choose";
		l.b = it->finished ? "No" : is_question(it) ? "Dismiss" : "Deny";
	} else if (!it) {
		draw_panel(FOOT_Y - 24);
		draw_text(font.small, "Answered somewhere else.", MARGIN, FOOT_Y - 22, kColorBlack);
	} else {
		draw_panel(FOOT_Y - 3);
		if (it->answered || is_auth(it)) l.text = "Nothing to answer here";
		else { l.a = is_question(it) ? "Pick highlighted" : "Approve"; l.b = is_question(it) ? "Dismiss" : "Deny"; }
	}
	draw_footer(l);
}
