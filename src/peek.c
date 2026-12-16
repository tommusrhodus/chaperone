// One agent's screen, as herdr sent it, with the menu or suggested reply
// found on it drawn underneath.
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
	int width = W - 2 * MARGIN - 10;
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

void peek_follow(void)
{
	pager *p = app.pg;
	int i = find_item(app.peek.of);
	const pager_item *it = i >= 0 ? &p->items[i] : NULL;
	if (it && !it->answered && peek_outdated(it)) { peek_open(i); return; }
	if (!peek_loaded() || app.peek.read_serial == p->screen_serial) return;

	// A new screen: the menu on it, for an agent that's blocked, or the
	// suggested reply in its input box, for one that finished.
	app.peek.read_serial = p->screen_serial;
	if (!it || it->finished || !menu_find(p->screen, &app.peek.menu)) app.peek.menu.count = app.peek.menu.cursor = 0;
	if (!it || !it->finished || !menu_find_suggestion(p->screen, app.peek.suggest, sizeof app.peek.suggest, &app.peek.suggest_start))
		app.peek.suggest[0] = 0;
	app.peek.pick = app.peek.menu.cursor;
	app.peek.pick_top = 0;
}

bool peek_has_menu(const pager_item *it)
{
	return it && !it->finished && !it->answered && peek_loaded() && app.peek.menu.count >= 2;
}

bool peek_has_suggestion(const pager_item *it)
{
	return it && it->finished && !it->answered && peek_loaded() && app.peek.suggest[0];
}

// ---------------------------------------------------------------- drawing

// The laid-out lines from app.peek.top, white on a black panel between
// the header and bottom, with a scroll bar when they don't all fit.
static void draw_lines(int bottom)
{
	int pitch = pitch_of(font.mono);
	pd->graphics->fillRect(0, HEAD_H - 2, W, bottom - (HEAD_H - 2), kColorBlack);   // from the header's rule
	int top_y = HEAD_H + 3, shown = (bottom - 2 - top_y) / pitch;
	if (shown < 1) shown = 1;
	int max_top = layout.count > shown ? layout.count - shown : 0;
	if (app.peek.top < 0 || app.peek.top > max_top) app.peek.top = max_top;

	for (int i = 0; i < shown && app.peek.top + i < layout.count; i++) {
		int k = app.peek.top + i, x = MARGIN, y = top_y + i * pitch;
		if (layout.line[k].kind == RULE) {
			pd->graphics->drawLine(x, y + pitch / 2, W - MARGIN - 10, y + pitch / 2, 1, kColorWhite);
			continue;
		}
		if (layout.line[k].kind == BOXED) {
			pd->graphics->fillRect(x, y, 2, pitch, kColorWhite);
			x += 10;
		}
		draw_cps(font.mono, layout.line[k].s, layout.line[k].cps, x, y, kColorWhite);
	}

	int track = bottom - LIST_Y - 8;
	if (max_top > 0) scroll_bar(LIST_Y + 4, track, track * shown / layout.count, app.peek.top, max_top, kColorWhite);
}

#define OPT_H     22
#define OPT_SHOWN 5

// A blocked agent's menu: the question above, the options below.
static void draw_menu(const pager_item *it)
{
	int n = app.peek.menu.count, shown = n < OPT_SHOWN ? n : OPT_SHOWN;
	if (app.peek.pick_top > app.peek.pick) app.peek.pick_top = app.peek.pick;
	if (app.peek.pick >= app.peek.pick_top + shown) app.peek.pick_top = app.peek.pick - shown + 1;
	int oy = LIST_BOTTOM - shown * OPT_H, right = n > shown ? W - 12 : W - 4;

	draw_lines(oy - 3);
	for (int i = 0; i < shown; i++) {
		int k = app.peek.pick_top + i, y = oy + i * OPT_H;
		bool on = k == app.peek.pick;
		LCDColor c = on ? kColorWhite : kColorBlack;
		if (on) pd->graphics->fillRoundRect(4, y + 1, right - 4, OPT_H - 2, 6, kColorBlack);
		char num[12];
		snprintf(num, sizeof num, "%d", k + 1);
		draw_text(font.tiny, num, 22 - width_of(font.tiny, num), y + 4, c);
		draw_line(on ? font.bold : font.small, app.peek.menu.label[k], 30, y + 2, right - 30 - 8, c);
	}
	int track = shown * OPT_H - 6;
	if (n > shown) scroll_bar(oy + 3, track, track * shown / n, app.peek.pick_top, n - shown, kColorBlack);
	hint h[] = { {'A', "Choose"}, {'B', is_question(it) ? "Dismiss" : "Deny"}, {'V', "Move"}, {'L', "Back"} };
	draw_footer(h, 4);
}

// A finished agent's suggested reply, drawn like a highlighted option
// under its screen, in place of its input box. ▶ sends it.
static void draw_suggestion(void)
{
	int oy = LIST_BOTTOM - OPT_H, right = W - 4;
	draw_lines(oy - 3);
	pd->graphics->fillRoundRect(4, oy + 1, right - 4, OPT_H - 2, 6, kColorBlack);
	key_mark('R', 13, oy + 3, kColorWhite);
	draw_line(font.bold, app.peek.suggest, 30, oy + 2, right - 30 - 8, kColorWhite);
	hint h[] = { {'R', "Send"}, {'A', "Yes"}, {'B', "No"}, {'L', "Back"}, {'C', "Scroll"} };
	draw_footer(h, 5);
}

void peek_draw(void)
{
	pager *p = app.pg;
	int i = find_item(app.peek.of);
	const pager_item *it = i >= 0 ? &p->items[i] : NULL;
	draw_header(it ? item_name(it) : app.peek.of, NULL,
	            !it ? "moved on" : it->answered ? "answered" : it->finished ? "finished" : "waiting");

	if (!peek_loaded()) {
		spinner(W / 2, 100, 14);
		draw_centred(font.small, "Reading the screen…", W / 2, 128, kColorBlack);
		draw_footer((hint[]){ {'L', "Back"} }, 1);
		return;
	}
	bool menu = peek_has_menu(it), suggest = peek_has_suggestion(it);
	size_t len = menu ? app.peek.menu.start : suggest ? app.peek.suggest_start : strlen(p->screen);
	if (layout.serial != p->screen_serial || layout.len != len) lay_out(len);
	if (menu) { draw_menu(it); return; }
	if (suggest) { draw_suggestion(); return; }

	draw_lines(FOOT_Y);   // down to the footer's rule
	if (!it || it->answered) {
		hint h[] = { {'L', "Back"}, {'C', "Scroll"} };
		draw_footer(h, 2);
	} else if (it->finished) {
		hint h[] = { {'A', "Yes"}, {'B', "No"}, {'L', "Back"}, {'C', "Scroll"} };
		draw_footer(h, 4);
	} else if (is_question(it)) {
		hint h[] = { {'A', "Pick highlighted"}, {'B', "Dismiss"}, {'L', "Back"} };
		draw_footer(h, 3);
	} else {
		hint h[] = { {'A', "Approve"}, {'B', "Deny"}, {'L', "Back"}, {'C', "Scroll"} };
		draw_footer(h, 4);
	}
}
