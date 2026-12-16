#include "draw.h"

#include <stdio.h>
#include <string.h>

font_set font;

LCDPattern gray50 = {
	0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};

static LCDFont *load(const char *path, LCDFont *instead)
{
	const char *err;
	LCDFont *f = pd->graphics->loadFont(path, &err);
	return f ? f : instead;
}

void load_fonts(void)
{
	font.small = load("/System/Fonts/Roobert-11-Medium.pft", NULL);
	font.bold = load("/System/Fonts/Roobert-11-Bold.pft", font.small);
	font.tiny = load("/System/Fonts/Roobert-10-Bold.pft", font.small);
	font.big = load("/System/Fonts/Roobert-20-Medium.pft", font.bold);
	font.mono = load("fonts/chaperone-mono-18b", font.small);       // bundled: Terminus Font, SIL OFL
	font.fp = load("fonts/Roobert-11-Mono-Condensed", font.mono);   // bundled: not a system font
}

// ---------------------------------------------------------------- text

size_t codepoints(const char *s)
{
	size_t n = 0;
	for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
	return n;
}

size_t byte_at(const char *s, size_t n)
{
	size_t i = 0;
	while (s[i] && n > 0) {
		i++;
		while (((unsigned char)s[i] & 0xC0) == 0x80) i++;
		n--;
	}
	return i;
}

uint32_t utf8_next(const char **p)
{
	const unsigned char *s = (const unsigned char *)*p;
	uint32_t c = s[0];
	int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
	if (n > 1) {
		c &= 0x3F >> (n - 1);
		for (int i = 1; i < n; i++) {
			if ((s[i] & 0xC0) != 0x80) { n = i; break; }
			c = (c << 6) | (s[i] & 0x3F);
		}
	}
	*p += n;
	return c;
}

bool has_glyph(LCDFont *f, uint32_t c)
{
	LCDFontPage *page = pd->graphics->getFontPage(f, c);
	return page && pd->graphics->getPageGlyph(page, c, NULL, NULL);
}

// Agent text is set in the mono font, and a character it lacks falls back
// to Roobert. A run: characters from s that the mono font all has, or all
// lacks, up to cps of them.
static bool in_mono(const char *s)
{
	if ((unsigned char)*s < 0x80) return true;
	const char *q = s;
	return has_glyph(font.mono, utf8_next(&q));
}

static size_t run_of(const char *s, size_t cps, bool *mono)
{
	*mono = in_mono(s);
	size_t n = 0;
	for (const char *q = s; n < cps && in_mono(q) == *mono; n++) q += byte_at(q, 1);
	return n;
}

static int text_width(LCDFont *f, const char *s, size_t cps)
{
	if (f != font.mono) return pd->graphics->getTextWidth(f, s, cps, kUTF8Encoding, 0);
	int w = 0;
	while (cps > 0) {
		bool mono;
		size_t n = run_of(s, cps, &mono);
		w += pd->graphics->getTextWidth(mono ? font.mono : font.small, s, n, kUTF8Encoding, 0);
		s += byte_at(s, n);
		cps -= n;
	}
	return w;
}

int width_of(LCDFont *f, const char *s)
{
	return text_width(f, s, codepoints(s));
}

// Most codepoints of s (up to max) that fit in width.
static size_t fit(LCDFont *f, const char *s, size_t max, int width)
{
	if (text_width(f, s, max) <= width) return max;
	size_t lo = 0, hi = max;
	while (lo + 1 < hi) {
		size_t mid = (lo + hi) / 2;
		if (text_width(f, s, mid) <= width) lo = mid; else hi = mid;
	}
	return lo;
}

static void ink(LCDColor c)
{
	pd->graphics->setDrawMode(c == kColorWhite ? kDrawModeFillWhite : kDrawModeFillBlack);
}

void draw_cps(LCDFont *f, const char *s, size_t cps, int x, int y, LCDColor c)
{
	ink(c);
	while (cps > 0) {
		bool mono = true;
		size_t n = f == font.mono ? run_of(s, cps, &mono) : cps;
		LCDFont *run = mono ? f : font.small;
		pd->graphics->setFont(run);
		pd->graphics->drawText(s, n, kUTF8Encoding, x, y);
		x += pd->graphics->getTextWidth(run, s, n, kUTF8Encoding, 0);
		s += byte_at(s, n);
		cps -= n;
	}
	pd->graphics->setDrawMode(kDrawModeCopy);
}

void draw_text(LCDFont *f, const char *s, int x, int y, LCDColor c)
{
	draw_cps(f, s, codepoints(s), x, y, c);
}

void draw_centred(LCDFont *f, const char *s, int cx, int y, LCDColor c)
{
	draw_text(f, s, (2 * cx - width_of(f, s)) / 2, y, c);
}

int draw_line(LCDFont *f, const char *text, int x, int y, int width, LCDColor c)
{
	char s[256];
	snprintf(s, sizeof s, "%s", text);
	for (char *p = s; *p; p++) if (*p == '\n' || *p == '\t' || *p == '\r') *p = ' ';
	size_t cps = codepoints(s);
	int w = text_width(f, s, cps);
	if (w <= width) {
		draw_cps(f, s, cps, x, y, c);
		return w;
	}
	int dots = text_width(f, "…", 1);
	size_t n = fit(f, s, cps, width - dots);
	w = text_width(f, s, n);
	draw_cps(f, s, n, x, y, c);
	draw_cps(f, "…", 1, x + w, y, c);
	return w + dots;
}

// For a field that's being typed into.
int draw_line_end(LCDFont *f, const char *s, int x, int y, int width, LCDColor c)
{
	size_t cps = codepoints(s);
	int w = text_width(f, s, cps);
	if (w <= width) {
		draw_cps(f, s, cps, x, y, c);
		return w;
	}
	int dots = text_width(f, "…", 1);
	size_t skip = 0;
	while (skip < cps && text_width(f, s + byte_at(s, skip), cps - skip) > width - dots) skip++;
	draw_cps(f, "…", 1, x, y, c);
	draw_cps(f, s + byte_at(s, skip), cps - skip, x + dots, y, c);
	return dots + text_width(f, s + byte_at(s, skip), cps - skip);
}

// How many of the first max codepoints of s go on a line of width w: up to
// the last space if there is one, and always at least one.
size_t line_break(LCDFont *f, const char *s, size_t max, int w)
{
	size_t n = fit(f, s, max, w);
	if (n < max && s[byte_at(s, n)] != ' ') {
		size_t space = 0;
		const char *p = s;
		for (size_t i = 0; i < n; i++) { if (*p == ' ') space = i; p += byte_at(p, 1); }
		if (space > 0) n = space;
	}
	return n == 0 && max > 0 ? 1 : n;
}

typedef struct { const char *s; size_t cps; } span;

// Word-wraps s into at most max lines of width w; *cut says text was left over.
static int wrap(LCDFont *f, const char *s, int w, span *out, int max, bool *cut)
{
	int n = 0;
	*cut = false;
	while (*s) {
		while (*s == ' ') s++;
		if (!*s) break;
		const char *nl = strchr(s, '\n');
		size_t bytes = nl ? (size_t)(nl - s) : strlen(s), seg = 0;
		for (size_t i = 0; i < bytes; i++) if (((unsigned char)s[i] & 0xC0) != 0x80) seg++;
		size_t k = line_break(f, s, seg, w);
		if (n == max) { *cut = true; break; }
		out[n].s = s;
		out[n].cps = k;
		n++;
		s += byte_at(s, k);
		if (k == seg && nl) s = nl + 1;
	}
	return n;
}

#define PARA_MAX 12   // the most lines draw_para and count_lines handle

int count_lines(LCDFont *f, const char *s, int w, int max)
{
	span lines[PARA_MAX];
	bool cut;
	return wrap(f, s, w, lines, max < PARA_MAX ? max : PARA_MAX, &cut);
}

bool fits_lines(LCDFont *f, const char *s, int w, int max)
{
	span lines[PARA_MAX];
	bool cut;
	wrap(f, s, w, lines, max < PARA_MAX ? max : PARA_MAX, &cut);
	return !cut;
}

int pitch_of(LCDFont *f)
{
	// The mono font's cell is trimmed to its ink: 1 px between lines.
	return f == font.big ? 26 : f == font.tiny ? 15 : f == font.mono ? pd->graphics->getFontHeight(f) + 1 : PITCH;
}

// The last line gets an ellipsis if text was cut.
void draw_para(LCDFont *f, const char *s, int x, int y, int w, int max, LCDColor c, PDTextAlignment align)
{
	span lines[PARA_MAX];
	bool cut;
	int n = wrap(f, s, w, lines, max < PARA_MAX ? max : PARA_MAX, &cut);
	for (int i = 0; i < n; i++) {
		char buf[256];
		size_t b = byte_at(lines[i].s, lines[i].cps);
		if (b >= sizeof buf - 4) b = sizeof buf - 4;
		memcpy(buf, lines[i].s, b);
		buf[b] = 0;
		if (cut && i == n - 1) {
			size_t len = strlen(buf);
			while (len > 0 && buf[len - 1] == ' ') buf[--len] = 0;
			size_t k = fit(f, buf, codepoints(buf), w - width_of(f, "…"));
			buf[byte_at(buf, k)] = 0;
			strcat(buf, "…");
		}
		int lx = align == kAlignTextCenter ? x - width_of(f, buf) / 2 : x;
		draw_text(f, buf, lx, y + i * pitch_of(f), c);
	}
}

// ---------------------------------------------------------------- icons

LCDColor other(LCDColor c) { return c == kColorWhite ? kColorBlack : kColorWhite; }

void icon_kind(const pager_item *it, int x, int y, LCDColor c)
{
	if (it->answered) {
		icon_tick(x, y, c);
	} else if (it->finished || is_question(it)) {         // a speech bubble with "..." or "?"
		pd->graphics->fillRoundRect(x, y, 16, 13, 4, c);
		pd->graphics->fillTriangle(x + 3, y + 11, x + 9, y + 11, x + 3, y + 16, c);
		if (!it->finished) draw_text(font.tiny, "?", x + 5, y - 1, other(c));
		else for (int i = 0; i < 3; i++) pd->graphics->fillRect(x + 3 + i * 4, y + 5, 2, 2, other(c));
	} else if (!strcmp(it->kind, "auth")) {               // a key
		pd->graphics->fillEllipse(x, y + 3, 10, 10, 0, 360, c);
		pd->graphics->fillEllipse(x + 3, y + 6, 4, 4, 0, 360, other(c));
		pd->graphics->fillRect(x + 9, y + 7, 7, 3, c);
		pd->graphics->fillRect(x + 12, y + 10, 2, 3, c);
		pd->graphics->fillRect(x + 15, y + 10, 1, 2, c);
	} else {                                              // a command prompt: > in a solid window
		pd->graphics->fillRoundRect(x, y + 1, 16, 14, 3, c);
		pd->graphics->drawLine(x + 4, y + 5, x + 7, y + 8, 2, other(c));
		pd->graphics->drawLine(x + 7, y + 8, x + 4, y + 11, 2, other(c));
		pd->graphics->fillRect(x + 9, y + 11, 4, 2, other(c));
	}
}

void icon_tick(int x, int y, LCDColor c)
{
	pd->graphics->drawLine(x + 2, y + 8, x + 6, y + 12, 3, c);
	pd->graphics->drawLine(x + 6, y + 12, x + 14, y + 3, 3, c);
}

void icon_cross(int x, int y, LCDColor c)
{
	pd->graphics->drawLine(x + 3, y + 3, x + 13, y + 13, 3, c);
	pd->graphics->drawLine(x + 13, y + 3, x + 3, y + 13, 3, c);
}

void icon_warn(int x, int y, LCDColor c)
{
	pd->graphics->fillTriangle(x + 8, y, x + 16, y + 15, x, y + 15, c);
	pd->graphics->fillRect(x + 7, y + 5, 3, 5, other(c));
	pd->graphics->fillRect(x + 7, y + 11, 3, 2, other(c));
}

void icon_alert(int cx, int y, LCDColor c)
{
	pd->graphics->fillTriangle(cx, y, cx + 22, y + 38, cx - 22, y + 38, c);
	pd->graphics->fillRect(cx - 2, y + 12, 5, 14, other(c));
	pd->graphics->fillRect(cx - 2, y + 29, 5, 5, other(c));
}

void icon_mug(int cx, int y, LCDColor c)
{
	for (int i = 0; i < 3; i++) {                       // steam
		int x = cx - 12 + i * 9;
		pd->graphics->drawLine(x, y + 13, x + 3, y + 9, 2, c);
		pd->graphics->drawLine(x + 3, y + 9, x, y + 5, 2, c);
		pd->graphics->drawLine(x, y + 5, x + 3, y + 1, 2, c);
	}
	pd->graphics->fillRoundRect(cx - 19, y + 18, 32, 24, 5, c);
	pd->graphics->drawEllipse(cx + 5, y + 22, 16, 15, 5, 0, 360, c);
	pd->graphics->fillRect(cx - 24, y + 42, 42, 3, c);
}

#define SPIN_MS 110   // a spinner's step

// Eight dots chasing round: something is in progress.
void spinner(int cx, int cy, int r)
{
	static const int8_t ring[8][2] = { {0,-10},{7,-7},{10,0},{7,7},{0,10},{-7,7},{-10,0},{-7,-7} };
	int head = (int)(now() / SPIN_MS) % 8;
	redraw_in(SPIN_MS - now() % SPIN_MS);
	static const uint8_t size[8] = { 10, 9, 8, 7, 6, 5, 4, 4 };
	for (int i = 0; i < 8; i++) {
		int d = size[(head - i + 8) % 8];
		int x = cx + ring[i][0] * r / 10, y = cy + ring[i][1] * r / 10;
		pd->graphics->fillEllipse(x - d / 2, y - d / 2, d, d, 0, 360, kColorBlack);
	}
}

int key_mark(char key, int x, int y, LCDColor c)
{
	switch (key) {
	case 'A': return draw_line(font.bold, "Ⓐ", x, y - 1, W, c);
	case 'B': return draw_line(font.bold, "Ⓑ", x, y - 1, W, c);
	case 'R': pd->graphics->fillTriangle(x, y + 2, x + 8, y + 8, x, y + 14, c); return 9;
	case 'L': pd->graphics->fillTriangle(x + 8, y + 2, x, y + 8, x + 8, y + 14, c); return 9;
	case 'C':   // the crank: a turning arrow
		pd->graphics->drawEllipse(x, y + 2, 14, 14, 2, 60, 360, c);
		pd->graphics->fillTriangle(x + 7, y - 1, x + 14, y + 3, x + 7, y + 7, c);
		return 15;
	}
	return 0;
}

// ---------------------------------------------------------------- chrome

#define BATTERY_W 23
#define BATTERY_MS 60000   // how often to look again

static void draw_battery(int x, int y)
{
	enum { INSIDE = BATTERY_W - 7 };
	int percent = (int)(pd->system->getBatteryPercentage() + 0.5f);
#ifdef DEMO
	percent = 60;   // the Simulator's is always 100
#endif
	percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
	pd->graphics->drawRoundRect(x, y, BATTERY_W - 3, 12, 3, 1, kColorBlack);
	pd->graphics->fillRect(x + BATTERY_W - 3, y + 4, 2, 4, kColorBlack);
	int fill = (INSIDE * percent + 99) / 100;   // empty only at 0
	if (fill > 0) pd->graphics->fillRect(x + 2, y + 2, fill, 8, kColorBlack);
	redraw_in(BATTERY_MS);
}

// The battery and the title on the left; on the right, the label and the pill.
void draw_header(const char *title, const char *label, const char *pill, pill_kind kind)
{
	int right = W - MARGIN;
	if (pill && pill[0]) {
		int w = width_of(font.tiny, pill) + 12;
		if (kind == PILL_BLACK) pd->graphics->fillRoundRect(right - w, 5, w, 16, 8, kColorBlack);
		else pd->graphics->drawRoundRect(right - w, 5, w, 16, 8, 1, kColorBlack);
		draw_text(font.tiny, pill, right - w + 6, 5, kind == PILL_BLACK ? kColorWhite : kColorBlack);
		right -= w + 6;
	}
	int lw = 0;
	if (label && label[0]) {
		lw = width_of(font.tiny, label);
		if (lw > 150) lw = 150;
		draw_line(font.tiny, label, right - lw, 6, lw, kColorBlack);
		lw += 10;
	}
	draw_battery(MARGIN, 7);
	int x = MARGIN + BATTERY_W + 5;
	draw_line(font.bold, title, x, 3, right - lw - x, kColorBlack);
	pd->graphics->fillRect(0, HEAD_H - 2, W, 2, kColorBlack);
}

#define NOTE_MS 3000

// True while the pager's latest note should show: for a moment, or as long
// as the answer it's about can be undone.
static bool note_showing(void)
{
	if (app.pg->note_serial != app.note_serial) {
		app.note_serial = app.pg->note_serial;
		app.note_until = now() + NOTE_MS;
	}
	if (!app.pg->note[0]) return false;
	if (app.pg->held.on) return true;
	if (past(app.note_until)) return false;
	redraw_in(app.note_until - now());
	return true;
}

static void draw_toast(void)
{
	pd->graphics->fillRect(0, FOOT_Y, W, H - FOOT_Y, kColorBlack);
	int right = W - MARGIN;
	if (app.pg->held.on) {   // Undo, over a line that drains
		int w = key_mark('B', -W, 0, kColorWhite) + 4 + width_of(font.bold, "Undo"), x = right - w;
		draw_text(font.bold, "Undo", x + key_mark('B', x, FOOT_Y + 2, kColorWhite) + 4, FOOT_Y + 1, kColorWhite);
		int left = past(app.pg->held.until) ? 0 : (int)(app.pg->held.until - now());
		pd->graphics->fillRect(x, H - 3, w * left / PAGER_UNDO_MS, 2, kColorWhite);
		redraw_in(50);
		right = x - 12;
	}
	switch (app.pg->note_kind) {
	case NOTE_BAD: icon_warn(MARGIN, FOOT_Y + 4, kColorWhite); break;
	case NOTE_NO:  icon_cross(MARGIN, FOOT_Y + 4, kColorWhite); break;
	case NOTE_YES: icon_tick(MARGIN, FOOT_Y + 4, kColorWhite); break;
	}
	draw_line(font.bold, app.pg->note, MARGIN + 22, FOOT_Y + 2, right - MARGIN - 22, kColorWhite);
}

void draw_footer(legend l)
{
	if (note_showing()) { draw_toast(); return; }
	if (!l.a && !l.b && !l.text && !l.arrow) return;
	pd->graphics->drawLine(0, FOOT_Y, W, FOOT_Y, 1, kColorBlack);
	int x = MARGIN, y = FOOT_Y + 2;
	if (l.text) draw_text(font.small, l.text, x, y, kColorBlack);
	if (l.a) {
		x += key_mark('A', x, y + 2, kColorBlack) + 4;
		x += draw_line(font.small, l.a, x, y, W, kColorBlack) + 14;
	}
	if (l.b) {
		x += key_mark('B', x, y + 2, kColorBlack) + 4;
		draw_line(font.small, l.b, x, y, W, kColorBlack);
	}
	if (l.arrow) {
		int tx = W - MARGIN - width_of(font.small, l.arrow_does);
		draw_text(font.small, l.arrow_does, tx, y, kColorBlack);
		key_mark(l.arrow, tx - 13, y + 2, kColorBlack);
	}
}

void scroll_bar(int x, int y, int track, int thumb, int at, int last, LCDColor c)
{
	if (thumb < 12) thumb = 12;
	if (thumb > track) thumb = track;
	pd->graphics->fillRoundRect(x, y + (last > 0 ? (track - thumb) * at / last : 0), 3, thumb, 1, c);
}

int chip_width(const char *label) { return width_of(font.tiny, label) + 8; }

void draw_chip(const char *label, int x, int y, LCDColor c)
{
	pd->graphics->drawRoundRect(x, y, chip_width(label), 15, 4, 1, c);
	draw_text(font.tiny, label, x + 4, y, c);
}

void draw_progress(int x, int y, int w, int done, int of)
{
	if (done > of) done = of;
	pd->graphics->drawRoundRect(x, y, w, 7, 3, 1, kColorBlack);
	if (of > 0 && w * done / of >= 4) pd->graphics->fillRoundRect(x, y, w * done / of, 7, 3, kColorBlack);
}

#define CARET_MS 500

static bool caret_on(void)
{
#ifdef DEMO
	return true;   // so frame dumps always catch it
#endif
	redraw_in(CARET_MS - now() % CARET_MS);
	return (now() / CARET_MS) % 2 == 0;
}

// A box with text in it, and a caret while it's typed into.
void draw_field(int x, int y, int w, const char *text, bool secret, bool focused, bool editing)
{
	LCDColor c = focused ? kColorWhite : kColorBlack;
	if (focused) pd->graphics->fillRoundRect(x, y, w, 26, 4, kColorBlack);
	else pd->graphics->drawRoundRect(x, y, w, 26, 4, editing ? 2 : 1, kColorBlack);
	int tx = x + 8, end = tx;
	if (secret) {
		int n = (int)strlen(text), most = (w - 24) / 10;
		if (n > most) n = most;
		for (int i = 0; i < n; i++) pd->graphics->fillEllipse(tx + i * 10, y + 10, 7, 7, 0, 360, c);
		end = tx + n * 10;
	} else if (text[0]) {
		end = tx + (editing ? draw_line_end(font.small, text, tx, y + 3, w - 22, c)
		                    : draw_line(font.small, text, tx, y + 3, w - 16, c));
	}
	if (editing && caret_on()) pd->graphics->fillRect(end + 1, y + 4, 2, 18, kColorBlack);
}
