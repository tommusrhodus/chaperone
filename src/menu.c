#include "menu.h"

#include <string.h>

static bool is_vbar3(const char *s)   // │ ┃ ║
{
	return !memcmp(s, "\xE2\x94\x82", 3) || !memcmp(s, "\xE2\x94\x83", 3) || !memcmp(s, "\xE2\x95\x91", 3);
}

// If the line [s, end) is "N. label", after blanks, a box's left border and
// an optional cursor (❯ › >), returns N and sets the label; otherwise 0.
static int option_line(const char *s, const char *end, bool *cursor, const char **label, const char **label_end)
{
	*cursor = false;
	while (s < end && (*s == ' ' || *s == '\t')) s++;
	if (end - s >= 3 && is_vbar3(s)) { s += 3; while (s < end && *s == ' ') s++; }
	if (end - s >= 3 && (!memcmp(s, "\xE2\x9D\xAF", 3) || !memcmp(s, "\xE2\x80\xBA", 3))) { *cursor = true; s += 3; }
	else if (s < end && *s == '>') { *cursor = true; s++; }
	if (*cursor) {
		if (s >= end || *s != ' ') return 0;
		while (s < end && *s == ' ') s++;
	}
	int n = 0, digits = 0;
	while (s < end && *s >= '0' && *s <= '9' && digits < 2) { n = n * 10 + (*s++ - '0'); digits++; }
	if (!digits || end - s < 2 || s[0] != '.' || s[1] != ' ') return 0;
	s += 2;
	while (s < end && *s == ' ') s++;
	const char *e = end;
	while (e > s && (e[-1] == ' ' || e[-1] == '\r' || e[-1] == '\t')) e--;
	if (e - s >= 3 && is_vbar3(e - 3)) { e -= 3; while (e > s && e[-1] == ' ') e--; }
	if (e == s) return 0;
	*label = s;
	*label_end = e;
	return n;
}

static void copy_label(char *out, size_t cap, const char *s, const char *e)
{
	size_t n = 0;
	while (s < e) {
		unsigned char c = (unsigned char)*s;
		size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
		if (s + len > e || n + len >= cap) break;
		memcpy(out + n, s, len);
		n += len;
		s += len;
	}
	out[n] = 0;
}

#define MENU_LINES 400   // the last lines of the screen that are searched
#define MENU_GAP   6     // most lines between options (descriptions, rules)

// An unnumbered menu: "❯ label" and the lines next to it indented to match.
static bool plain_menu(const char *screen, const char **at, int lines, menu *m)
{
	int cursor = -1, column = 0;
	for (int i = lines - 1; i >= 0 && cursor < 0; i--) {
		const char *s = at[i], *end = at[i + 1];
		while (s < end && *s == ' ') s++;
		if (end - s > 5 && !memcmp(s, "\xE2\x9D\xAF ", 4) && s[4] != ' ') {
			cursor = i;
			column = (int)(s - at[i]) + 2;
		}
	}
	if (cursor < 0) return false;

	int top = cursor, bottom = cursor;
#define IN_MENU(i) ((int)strspn(at[i], " ") == column && at[i] + column < at[(i) + 1] && at[i][column] != '\n' && at[i][column] != '\r')
	while (top > 0 && IN_MENU(top - 1)) top--;
	while (bottom + 1 < lines && IN_MENU(bottom + 1)) bottom++;
#undef IN_MENU
	// A prompt further up, wrapped onto a second line, looks the same. Only a
	// menu has "enter to confirm" (or the like) just under it.
	bool keys = false;
	for (int i = bottom + 1; i < lines && i <= bottom + 3 && !keys; i++)
		for (const char *s = at[i]; at[i + 1] - s >= 8 && !keys; s++) keys = !memcmp(s, "nter to ", 8);
	if (!keys) return false;
	m->count = bottom - top + 1;
	if (m->count < 2 || m->count > MENU_MAX_OPTIONS) { m->count = 0; return false; }
	for (int i = top; i <= bottom; i++) {
		const char *s = at[i] + column + (i == cursor ? 2 : 0), *e = at[i + 1];   // ❯ is 3 bytes, 1 column
		while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) e--;
		copy_label(m->label[i - top], MENU_LABEL_SIZE, s, e);
	}
	m->cursor = cursor - top;
	m->start = (size_t)(at[top] - screen);
	return true;
}

bool menu_find(const char *screen, menu *m)
{
	static const char *at[MENU_LINES + 1];   // line starts; static: big
	memset(m, 0, sizeof *m);
	size_t total = strlen(screen);
	const char *end = screen + total;

	// The last MENU_LINES lines.
	const char *first = end;
	int lines = 0;
	while (first > screen && lines < MENU_LINES) {
		first--;
		if (first > screen && first[-1] == '\n') lines++;
	}
	lines = 0;
	for (const char *s = first; s < end && lines < MENU_LINES; ) {
		at[lines++] = s;
		const char *nl = memchr(s, '\n', (size_t)(end - s));
		s = nl ? nl + 1 : end;
	}
	at[lines] = end;
#define LINE_END(i) (at[(i) + 1] > at[(i)] && at[(i) + 1][-1] == '\n' ? at[(i) + 1] - 1 : at[(i) + 1])

	// The cursor: the lowest "❯ N." line.
	bool cur;
	const char *l, *le;
	int c_line = -1, c_num = 0;
	for (int i = lines - 1; i >= 0 && c_line < 0; i--) {
		int n = option_line(at[i], LINE_END(i), &cur, &l, &le);
		if (n && cur) { c_line = i; c_num = n; }
	}
	if (c_line < 0) return plain_menu(screen, at, lines, m);
	if (c_num < 1 || c_num > MENU_MAX_OPTIONS) return false;
	option_line(at[c_line], LINE_END(c_line), &cur, &l, &le);
	copy_label(m->label[c_num - 1], MENU_LABEL_SIZE, l, le);

	// Up to option 1.
	int want = c_num - 1, gap = 0, top = c_line;
	for (int i = c_line - 1; i >= 0 && want >= 1; i--) {
		int n = option_line(at[i], LINE_END(i), &cur, &l, &le);
		if (n == want && !cur) {
			copy_label(m->label[n - 1], MENU_LABEL_SIZE, l, le);
			top = i;
			want--;
			gap = 0;
		} else if (n) {
			break;
		} else if (++gap > MENU_GAP) {
			break;
		}
	}
	if (want != 0) return false;

	// Down from the cursor.
	want = c_num + 1;
	gap = 0;
	for (int i = c_line + 1; i < lines && want <= MENU_MAX_OPTIONS; i++) {
		int n = option_line(at[i], LINE_END(i), &cur, &l, &le);
		if (n == want && !cur) {
			copy_label(m->label[n - 1], MENU_LABEL_SIZE, l, le);
			want++;
			gap = 0;
		} else if (n) {
			break;
		} else if (++gap > MENU_GAP) {
			break;
		}
	}
#undef LINE_END
	if (want - 1 < 2) { memset(m, 0, sizeof *m); return false; }
	m->count = want - 1;
	m->cursor = c_num - 1;
	m->start = (size_t)(at[top] - screen);
	return true;
}

// A line of nothing but box-drawing ─ (ten or more), blanks aside.
static bool rule_line(const char *s, const char *e)
{
	while (s < e && *s == ' ') s++;
	while (e > s && (e[-1] == ' ' || e[-1] == '\r')) e--;
	int n = 0;
	for (; e - s >= 3; s += 3, n++)
		if (memcmp(s, "\xE2\x94\x80", 3) != 0) return false;
	return s == e && n >= 10;
}

static const char *skip_blanks(const char *s, const char *e)   // spaces, tabs, no-break spaces
{
	for (;;) {
		if (s < e && (*s == ' ' || *s == '\t')) s++;
		else if (e - s >= 2 && (unsigned char)s[0] == 0xC2 && (unsigned char)s[1] == 0xA0) s += 2;
		else return s;
	}
}

#define BOX_BELOW 8    // most lines under the input box (status lines)
#define BOX_LINES 12   // most lines inside it

bool menu_find_suggestion(const char *screen, char *out, size_t cap, size_t *start)
{
	out[0] = 0;
	*start = strlen(screen);

	// The bottom lines, bottom first.
	enum { N = BOX_BELOW + BOX_LINES + 2 };
	const char *ls[N], *le[N];
	int n = 0;
	const char *e = screen + strlen(screen);
	if (e > screen && e[-1] == '\n') e--;
	while (n < N) {
		const char *s = e;
		while (s > screen && s[-1] != '\n') s--;
		ls[n] = s;
		le[n] = e;
		n++;
		if (s == screen) break;
		e = s - 1;
	}

	// The box: a rule near the bottom, and the rule above it.
	int bottom = -1, top = -1;
	for (int i = 0; i < n && i <= BOX_BELOW && bottom < 0; i++)
		if (rule_line(ls[i], le[i])) bottom = i;
	for (int i = bottom + 1; bottom >= 0 && i < n && i <= bottom + BOX_LINES + 1 && top < 0; i++)
		if (rule_line(ls[i], le[i])) top = i;
	if (top < 0 || top == bottom + 1) return false;

	// Its first line starts with the prompt.
	const char *s = skip_blanks(ls[top - 1], le[top - 1]);
	if (le[top - 1] - s >= 3 && !memcmp(s, "\xE2\x9D\xAF", 3)) s += 3;
	else if (s < le[top - 1] && *s == '>') s++;
	else return false;
	*start = (size_t)(ls[top] - screen);

	// The text, with wrapped lines joined by a space.
	size_t o = 0;
	for (int i = top - 1; i > bottom && o + 1 < cap; i--) {
		const char *a = skip_blanks(i == top - 1 ? s : ls[i], le[i]), *b = le[i];
		while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\r')) b--;
		if (a == b) continue;
		if (o > 0) out[o++] = ' ';
		copy_label(out + o, cap - o, a, b);
		o += strlen(out + o);
	}
	out[o] = 0;
	return o > 0;
}

