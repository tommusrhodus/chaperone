#include "jsmn.h"    // the parser itself, compiled here once
#include "pager.h"

#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------- JSON helpers

typedef struct {
	const char      *js;
	const jsmntok_t *t;
	int              count;
} doc;

// Index of the token after t[i] and everything inside it.
static int skip(const doc *d, int i)
{
	if (i >= d->count) return d->count;
	int j = i + 1;
	if (d->t[i].type == JSMN_OBJECT) {
		for (int k = 0; k < d->t[i].size && j < d->count; k++) j = skip(d, skip(d, j));
	} else if (d->t[i].type == JSMN_ARRAY) {
		for (int k = 0; k < d->t[i].size && j < d->count; k++) j = skip(d, j);
	}
	return j;
}

static bool tok_is(const doc *d, int i, const char *s)
{
	const jsmntok_t *t = &d->t[i];
	size_t n = (size_t)(t->end - t->start);
	return t->type == JSMN_STRING && n == strlen(s) && memcmp(d->js + t->start, s, n) == 0;
}

// Value of key in the object at obj, or -1.
static int get(const doc *d, int obj, const char *key)
{
	if (obj < 0 || obj >= d->count || d->t[obj].type != JSMN_OBJECT) return -1;
	int j = obj + 1;
	for (int k = 0; k < d->t[obj].size && j + 1 < d->count; k++) {
		if (tok_is(d, j, key)) return j + 1;
		j = skip(d, j + 1);
	}
	return -1;
}

static void put_utf8(char *out, size_t cap, size_t *n, uint32_t cp)
{
	char b[4];
	size_t len;
	if (cp < 0x80) { b[0] = (char)cp; len = 1; }
	else if (cp < 0x800) { b[0] = (char)(0xC0 | cp >> 6); b[1] = (char)(0x80 | (cp & 0x3F)); len = 2; }
	else if (cp < 0x10000) { b[0] = (char)(0xE0 | cp >> 12); b[1] = (char)(0x80 | (cp >> 6 & 0x3F)); b[2] = (char)(0x80 | (cp & 0x3F)); len = 3; }
	else { b[0] = (char)(0xF0 | cp >> 18); b[1] = (char)(0x80 | (cp >> 12 & 0x3F)); b[2] = (char)(0x80 | (cp >> 6 & 0x3F)); b[3] = (char)(0x80 | (cp & 0x3F)); len = 4; }
	if (*n + len >= cap) return;
	memcpy(out + *n, b, len);
	*n += len;
}

static int hex4(const char *s)
{
	int v = 0;
	for (int i = 0; i < 4; i++) {
		char c = s[i];
		v <<= 4;
		if (c >= '0' && c <= '9') v |= c - '0';
		else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
		else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
		else return -1;
	}
	return v;
}

// Copies the string at token i into out, unescaped and cut to fit whole
// characters. Anything that isn't a string gives "".
static void get_text(const doc *d, int i, char *out, size_t cap)
{
	size_t n = 0;
	out[0] = 0;
	if (i < 0 || d->t[i].type != JSMN_STRING) return;
	const char *s = d->js + d->t[i].start, *end = d->js + d->t[i].end;
	while (s < end && n + 1 < cap) {
		if (*s != '\\') {
			// copy one whole UTF-8 character, or stop
			size_t len = 1;
			unsigned char c = (unsigned char)*s;
			if (c >= 0xF0) len = 4; else if (c >= 0xE0) len = 3; else if (c >= 0xC0) len = 2;
			if (s + len > end || n + len >= cap) break;
			memcpy(out + n, s, len);
			n += len;
			s += len;
			continue;
		}
		if (++s >= end) break;
		char e = *s++;
		switch (e) {
		case 'n': out[n++] = '\n'; break;
		case 't': out[n++] = '\t'; break;
		case 'r': case 'b': case 'f': break;
		case 'u': {
			if (end - s < 4) { s = end; break; }
			int cp = hex4(s);
			s += 4;
			if (cp >= 0xD800 && cp < 0xDC00 && end - s >= 6 && s[0] == '\\' && s[1] == 'u') {
				int lo = hex4(s + 2);
				if (lo >= 0xDC00 && lo < 0xE000) {
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
					s += 6;
				}
			}
			if (cp >= 0) put_utf8(out, cap, &n, (uint32_t)cp);
			break;
		}
		default: out[n++] = e; break;   // \" \\ \/
		}
	}
	out[n] = 0;
}

static uint64_t get_u64(const doc *d, int i)
{
	if (i < 0 || d->t[i].type != JSMN_PRIMITIVE) return 0;
	uint64_t v = 0;
	for (int k = d->t[i].start; k < d->t[i].end && d->js[k] >= '0' && d->js[k] <= '9'; k++)
		v = v * 10 + (uint64_t)(d->js[k] - '0');
	return v;
}

// Writes s as a JSON string body (no quotes) into out.
static void escape(char *out, size_t cap, const char *s)
{
	size_t n = 0;
	for (; *s && n + 7 < cap; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') { out[n++] = '\\'; out[n++] = (char)c; }
		else if (c < 0x20) n += (size_t)snprintf(out + n, cap - n, "\\u%04x", c);
		else out[n++] = (char)c;
	}
	out[n] = 0;
}

// ---------------------------------------------------------------- requests

static void set_note(pager *p, const char *text)
{
	snprintf(p->note, sizeof p->note, "%.*s", (int)sizeof p->note - 1, text);
	p->note_serial++;
}

static int request(pager *p, const char *method, const char *params)
{
	char buf[512];
	int id = p->next_id++;
	int n = snprintf(buf, sizeof buf, "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"%s\",\"params\":%s}\n",
	                 id, method, params);
	if (n > 0 && (size_t)n < sizeof buf) p->send(p->send_ctx, buf, (size_t)n);
	return id;
}

#define LIST_EVERY_MS 2000   // without events: how often to ask
#define LIST_GAP_MS   1000   // with events: the least time between two asks

void pager_tick(pager *p, uint32_t now_ms, bool watching)
{
	watching = watching && !p->watch_refused;
	if (watching != p->watching) p->list_wanted = true;   // catch up whenever events start or stop
	p->watching = watching;
	if (p->list_id || (int32_t)(now_ms - p->list_due_ms) < 0) return;
	if (watching && !p->list_wanted) return;
	p->list_wanted = false;
	p->list_id = request(p, "terminal.list", "{}");
	p->list_due_ms = now_ms + (watching ? LIST_GAP_MS : LIST_EVERY_MS);
}

void pager_init(pager *p, pager_send_fn send, void *ctx)
{
	memset(p, 0, sizeof *p);
	p->send = send;
	p->send_ctx = ctx;
	p->next_id = 1;
}

void pager_start(pager *p)
{
	p->list_id = request(p, "terminal.list", "{}");
}

void pager_answer(pager *p, int index, bool approve)
{
	if (index < 0 || index >= p->count) return;
	pager_item *it = &p->items[index];
	if (it->answered) return;
	char addr[100], params[200];
	escape(addr, sizeof addr, it->address);
	snprintf(params, sizeof params, "{\"terminal\":\"%s\",\"keys\":[\"%s\"]}", addr, approve ? "enter" : "esc");
	p->keys_id = request(p, "terminal.keys", params);
	it->answered = true;
	char note[200];
	snprintf(note, sizeof note, "%s: %s", approve ? "Approving" : "Denying", it->title[0] ? it->title : it->address);
	set_note(p, note);
}

void pager_pick(pager *p, int index, int from, int to, const char *label)
{
	if (index < 0 || index >= p->count || from < 0 || to < 0 ||
	    from >= PAGER_MAX_OPTIONS || to >= PAGER_MAX_OPTIONS) return;
	pager_item *it = &p->items[index];
	if (it->answered || it->finished) return;
	char addr[100], params[300];
	escape(addr, sizeof addr, it->address);
	int n = snprintf(params, sizeof params, "{\"terminal\":\"%s\",\"keys\":[", addr);
	for (int i = from; i != to; i += to > from ? 1 : -1)
		n += snprintf(params + n, sizeof params - (size_t)n, "\"%s\",", to > from ? "down" : "up");
	snprintf(params + n, sizeof params - (size_t)n, "\"enter\"]}");
	p->keys_id = request(p, "terminal.keys", params);
	it->answered = true;
	char note[200];
	snprintf(note, sizeof note, "Picking: %s", label);
	set_note(p, note);
}

void pager_reply(pager *p, int index, const char *text)
{
	if (index < 0 || index >= p->count) return;
	pager_item *it = &p->items[index];
	if (it->answered || !it->finished) return;
	char addr[100], body[100], params[300];
	escape(addr, sizeof addr, it->address);
	escape(body, sizeof body, text);
	snprintf(params, sizeof params, "{\"terminal\":\"%s\",\"text\":\"%s\"}", addr, body);
	p->keys_id = request(p, "terminal.send", params);
	it->answered = true;
	char note[200];
	snprintf(note, sizeof note, "Saying %s: %s", text, it->title[0] ? it->title : it->address);
	set_note(p, note);
}

void pager_accept(pager *p, int index, const char *text)
{
	if (index < 0 || index >= p->count) return;
	pager_item *it = &p->items[index];
	if (it->answered || !it->finished) return;
	char addr[100], params[200];
	escape(addr, sizeof addr, it->address);
	snprintf(params, sizeof params, "{\"terminal\":\"%s\",\"keys\":[\"right\",\"enter\"]}", addr);
	p->keys_id = request(p, "terminal.keys", params);
	it->answered = true;
	char note[200];
	snprintf(note, sizeof note, "Sending: %s", text);
	set_note(p, note);
}

// ---------------------------------------------------------------- menus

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

bool pager_find_options(const char *screen, pager_options *o)
{
	static const char *at[MENU_LINES + 1];   // line starts; static: big
	memset(o, 0, sizeof *o);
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
	if (c_line < 0 || c_num < 1 || c_num > PAGER_MAX_OPTIONS) return false;
	option_line(at[c_line], LINE_END(c_line), &cur, &l, &le);
	copy_label(o->label[c_num - 1], PAGER_OPTION_SIZE, l, le);

	// Up to option 1.
	int want = c_num - 1, gap = 0, top = c_line;
	for (int i = c_line - 1; i >= 0 && want >= 1; i--) {
		int n = option_line(at[i], LINE_END(i), &cur, &l, &le);
		if (n == want && !cur) {
			copy_label(o->label[n - 1], PAGER_OPTION_SIZE, l, le);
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
	for (int i = c_line + 1; i < lines && want <= PAGER_MAX_OPTIONS; i++) {
		int n = option_line(at[i], LINE_END(i), &cur, &l, &le);
		if (n == want && !cur) {
			copy_label(o->label[n - 1], PAGER_OPTION_SIZE, l, le);
			want++;
			gap = 0;
		} else if (n) {
			break;
		} else if (++gap > MENU_GAP) {
			break;
		}
	}
#undef LINE_END
	if (want - 1 < 2) { memset(o, 0, sizeof *o); return false; }
	o->count = want - 1;
	o->cursor = c_num - 1;
	o->start = (size_t)(at[top] - screen);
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

bool pager_find_suggestion(const char *screen, char *out, size_t cap, size_t *start)
{
	out[0] = 0;
	*start = 0;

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
	if (o == 0) return false;
	*start = (size_t)(ls[top] - screen);
	return true;
}

void pager_read_screen(pager *p, int index)
{
	if (index < 0 || index >= p->count) return;
	char addr[100], params[160];
	escape(addr, sizeof addr, p->items[index].address);
	snprintf(params, sizeof params, "{\"terminal\":\"%s\"}", addr);
	snprintf(p->screen_of, sizeof p->screen_of, "%s", p->items[index].address);
	p->read_id = request(p, "terminal.read", params);
}

// ---------------------------------------------------------------- replies

static void take_list(pager *p, const doc *d, int terminals)
{
	static pager_item old[PAGER_MAX_ITEMS];   // static: too big for the stack
	int old_count = p->count;
	memcpy(old, p->items, sizeof old);

	p->count = 0;
	p->agents = 0;
	int finished_from = 0;
	for (int pass = 0; pass < 2; pass++) {   // blocked ones, then finished ones
		if (pass == 1) finished_from = p->count;
		int j = terminals + 1;
		for (int k = 0; k < d->t[terminals].size && j < d->count; k++, j = skip(d, j)) {
			if (!tok_is(d, get(d, j, "state"), "live")) continue;
			int status = get(d, j, "status");
			if (status < 0 || d->t[status].type != JSMN_OBJECT) continue;
			if (pass == 0) p->agents++;
			int state = get(d, status, "state");
			uint64_t turn = get_u64(d, get(d, j, "turn"));
			if (pass == 0 && !tok_is(d, state, "blocked")) continue;
			if (pass == 1) {
				if (!tok_is(d, state, "done") && !tok_is(d, state, "idle")) continue;
				int parent = get(d, j, "parent");   // a helper: the agent that started it answers it
				if (parent >= 0 && d->t[parent].type == JSMN_STRING) continue;
				char seen[24];
				get_text(d, get(d, get(d, j, "labels"), "herdr.seen"), seen, sizeof seen);
				uint64_t read = 0;
				for (const char *c = seen; *c >= '0' && *c <= '9'; c++) read = read * 10 + (uint64_t)(*c - '0');
				if (turn <= read) continue;
			}
			if (p->count == PAGER_MAX_ITEMS) continue;

			pager_item *it = &p->items[p->count++];
			memset(it, 0, sizeof *it);
			get_text(d, get(d, j, "address"), it->address, sizeof it->address);
			get_text(d, get(d, j, "title"), it->title, sizeof it->title);
			get_text(d, get(d, status, "app"), it->app, sizeof it->app);
			get_text(d, get(d, status, "kind"), it->kind, sizeof it->kind);
			get_text(d, get(d, status, "msg"), it->msg, sizeof it->msg);
			it->status_ms = get_u64(d, get(d, j, "status_ms"));
			it->turn = turn;
			it->finished = pass == 1;
			for (int o = 0; o < old_count; o++) {
				if (old[o].answered && old[o].status_ms == it->status_ms &&
				    strcmp(old[o].address, it->address) == 0) it->answered = true;
			}
		}
	}
	// Finished ones: newest first.
	for (int a = finished_from + 1; a < p->count; a++) {
		pager_item t = p->items[a];
		int b = a;
		for (; b > finished_from && p->items[b - 1].status_ms < t.status_ms; b--) p->items[b] = p->items[b - 1];
		p->items[b] = t;
	}
	p->have_list = true;
}

static void on_line(pager *p, const char *js, size_t len)
{
	jsmn_parser jp;
	jsmn_init(&jp);
	int count = jsmn_parse(&jp, js, len, p->tokens, PAGER_MAX_TOKENS);
	if (count < 1) {
		if (count == JSMN_ERROR_NOMEM) set_note(p, "Too many terminals to read");
		return;
	}
	doc d = { js, p->tokens, count };
	if (d.t[0].type != JSMN_OBJECT) return;

	if (get(&d, 0, "method") >= 0) return;   // a notification: none expected

	int id = (int)get_u64(&d, get(&d, 0, "id"));
	int result = get(&d, 0, "result");
	int error = get(&d, 0, "error");
	char text[128];

	if (id == p->list_id) {
		p->list_id = 0;
		int terminals = get(&d, result, "terminals");
		if (terminals >= 0 && d.t[terminals].type == JSMN_ARRAY) take_list(p, &d, terminals);
	} else if (id == p->keys_id) {
		p->keys_id = 0;
		if (error >= 0) {
			get_text(&d, get(&d, error, "message"), text, sizeof text);
			char note[200];
			snprintf(note, sizeof note, "Not sent: %s", text);
			set_note(p, note);
		} else {
			set_note(p, "Sent");
		}
	} else if (id == p->read_id) {
		p->read_id = 0;
		if (error >= 0) {
			get_text(&d, get(&d, error, "message"), text, sizeof text);
			snprintf(p->screen, sizeof p->screen, "Couldn't read the screen: %s", text);
		} else {
			get_text(&d, get(&d, result, "text"), p->screen, sizeof p->screen);
		}
		p->screen_serial++;
	} else if (error >= 0) {
		get_text(&d, get(&d, error, "message"), text, sizeof text);
		set_note(p, text);
	}
}

// Whether the terminal named by the string at token i is in the list.
static bool listed(const pager *p, const doc *d, int i)
{
	if (i < 0 || d->t[i].type != JSMN_STRING) return false;
	size_t n = (size_t)(d->t[i].end - d->t[i].start);
	for (int k = 0; k < p->count; k++)
		if (strlen(p->items[k].address) == n && !memcmp(p->items[k].address, d->js + d->t[i].start, n)) return true;
	return false;
}

// One line from the watch channel: the subscription's answer, an event, a
// heartbeat, or `missed`. Anything that may change the list asks for it.
static void on_watch_line(pager *p, const char *js, size_t len)
{
	jsmn_parser jp;
	jsmn_init(&jp);
	int count = jsmn_parse(&jp, js, len, p->tokens, PAGER_MAX_TOKENS);
	if (count < 1) { p->list_wanted = true; return; }
	doc d = { js, p->tokens, count };
	if (d.t[0].type != JSMN_OBJECT) return;

	int method = get(&d, 0, "method");
	if (method < 0) {   // the answer to events.subscribe
		if (get(&d, 0, "error") >= 0) p->watch_refused = true;
		p->list_wanted = true;
		return;
	}
	if (tok_is(&d, method, "heartbeat")) return;
	if (tok_is(&d, method, "event")) {
		int params = get(&d, 0, "params");
		int type = get(&d, params, "type"), term = get(&d, params, "terminal");
		if (tok_is(&d, type, "size") || tok_is(&d, type, "doc") || tok_is(&d, type, "keep")) return;
		// A working agent that isn't listed stays off the list; so does a
		// new title for one that isn't listed.
		if (tok_is(&d, type, "status")) {
			int state = get(&d, get(&d, get(&d, params, "data"), "status"), "state");
			if (tok_is(&d, state, "working") && !listed(p, &d, term)) return;
		}
		if (tok_is(&d, type, "title") && !listed(p, &d, term)) return;
	}
	p->list_wanted = true;   // `missed`, or an event that matters
}

void pager_watch_data(pager *p, const uint8_t *data, size_t size)
{
	for (size_t i = 0; i < size; i++) {
		char c = (char)data[i];
		if (c == '\n') {
			if (p->watch_too_long) p->list_wanted = true;   // too long to read: ask anyway
			else if (p->watch_len > 0) on_watch_line(p, p->watch_line, p->watch_len);
			p->watch_len = 0;
			p->watch_too_long = false;
		} else if (p->watch_len < sizeof p->watch_line) {
			p->watch_line[p->watch_len++] = c;
		} else {
			p->watch_too_long = true;
		}
	}
}

void pager_data(pager *p, const uint8_t *data, size_t size)
{
	for (size_t i = 0; i < size; i++) {
		char c = (char)data[i];
		if (c == '\n') {
			if (!p->line_too_long && p->line_len > 0) on_line(p, p->line, p->line_len);
			p->line_len = 0;
			p->line_too_long = false;
		} else if (p->line_len < sizeof p->line) {
			p->line[p->line_len++] = c;
		} else if (!p->line_too_long) {
			p->line_too_long = true;
			set_note(p, "A reply was too long to read");
		}
	}
}
