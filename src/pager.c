#include "jsmn.h"    // the parser itself, compiled here once
#include "pager.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "hex.h"
#include "menu.h"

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
		int d = hex_digit(s[i]);
		if (d < 0) return -1;
		v = v << 4 | d;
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

static void set_note(pager *p, pager_note_kind kind, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(p->note, sizeof p->note, fmt, ap);
	va_end(ap);
	p->note_kind = kind;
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

#define LIST_EVERY_MS   2000   // without events: how often to ask
#define LIST_GAP_MS     1000   // with events: the least time between two asks
#define LIST_TIMEOUT_MS 15000  // no answer, or one too long to read: ask again

static void ask_for_list(pager *p, uint32_t now_ms)
{
	p->list_wanted = false;
	p->list_id = request(p, "terminal.list", "{}");
	p->list_asked_ms = now_ms;
}

void pager_tick(pager *p, uint32_t now_ms, bool watching)
{
	watching = watching && !p->watch_refused;
	if (watching != p->watching) p->list_wanted = true;   // catch up whenever events start or stop
	p->watching = watching;

	uint32_t since = now_ms - p->list_asked_ms;
	if (p->list_id) {
		if (since < LIST_TIMEOUT_MS) return;
		p->list_wanted = true;
	}
	if (watching ? p->list_wanted && since >= LIST_GAP_MS : since >= LIST_EVERY_MS) ask_for_list(p, now_ms);
}

void pager_init(pager *p, pager_send_fn send, void *ctx)
{
	memset(p, 0, offsetof(pager, line));   // not the big buffers: their lengths are enough
	p->send = send;
	p->send_ctx = ctx;
	p->next_id = 1;
}

void pager_start(pager *p, uint32_t now_ms)
{
	ask_for_list(p, now_ms);
}

// The agent at index, if it can still be answered.
static pager_item *waiting(pager *p, int index)
{
	if (index < 0 || index >= p->count || p->items[index].answered) return NULL;
	return &p->items[index];
}

static const char *name_of(const pager_item *it) { return it->title[0] ? it->title : it->address; }

// Sends an answer: method's parameter `what` (text or keys) with a JSON value.
static void answer(pager *p, pager_item *it, const char *method, const char *what, const char *value)
{
	char addr[100], params[400];
	escape(addr, sizeof addr, it->address);
	snprintf(params, sizeof params, "{\"terminal\":\"%s\",\"%s\":%s}", addr, what, value);
	p->keys_id = request(p, method, params);
	snprintf(p->keys_to, sizeof p->keys_to, "%s", it->address);
	it->answered = true;
}

void pager_answer(pager *p, int index, bool approve)
{
	pager_item *it = waiting(p, index);
	if (!it) return;
	answer(p, it, "terminal.keys", "keys", approve ? "[\"enter\"]" : "[\"esc\"]");
	set_note(p, approve ? NOTE_YES : NOTE_NO, "%s: %s", approve ? "Approving" : "Denying", name_of(it));
}

void pager_pick(pager *p, int index, int from, int to, const char *label)
{
	pager_item *it = waiting(p, index);
	if (!it || it->finished || from < 0 || to < 0 || from >= MENU_MAX_OPTIONS || to >= MENU_MAX_OPTIONS) return;
	char keys[100];
	size_t n = (size_t)snprintf(keys, sizeof keys, "[");
	for (int i = from; i != to; i += to > from ? 1 : -1)
		n += (size_t)snprintf(keys + n, sizeof keys - n, "\"%s\",", to > from ? "down" : "up");
	snprintf(keys + n, sizeof keys - n, "\"enter\"]");
	answer(p, it, "terminal.keys", "keys", keys);
	set_note(p, NOTE_YES, "Picking: %s", label);
}

void pager_reply(pager *p, int index, bool yes)
{
	pager_item *it = waiting(p, index);
	if (!it || !it->finished) return;
	answer(p, it, "terminal.send", "text", yes ? "\"yes\"" : "\"no\"");
	set_note(p, yes ? NOTE_YES : NOTE_NO, "Saying %s: %s", yes ? "yes" : "no", name_of(it));
}

void pager_accept(pager *p, int index, const char *text)
{
	pager_item *it = waiting(p, index);
	if (!it || !it->finished) return;
	answer(p, it, "terminal.keys", "keys", "[\"right\",\"enter\"]");
	set_note(p, NOTE_YES, "Sending: %s", text);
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
	if (!js) { set_note(p, NOTE_BAD, "A reply was too long to read"); return; }
	jsmn_parser jp;
	jsmn_init(&jp);
	int count = jsmn_parse(&jp, js, len, p->tokens, PAGER_MAX_TOKENS);
	if (count < 1) {
		if (count == JSMN_ERROR_NOMEM) set_note(p, NOTE_BAD, "Too many terminals to read");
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
			set_note(p, NOTE_BAD, "Not sent: %s", text);
			for (int i = 0; i < p->count; i++)   // so it can be answered again
				if (!strcmp(p->items[i].address, p->keys_to)) p->items[i].answered = false;
		} else {
			set_note(p, NOTE_YES, "Sent");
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
		set_note(p, NOTE_BAD, "%s", text);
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
	if (!js) { p->list_wanted = true; return; }   // too long to read: ask anyway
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

// Adds bytes to the line being read into buf, and hands over each whole one.
// on_line gets NULL for a line that didn't fit.
static void read_lines(pager *p, pager_line *line, char *buf, size_t cap, const uint8_t *data, size_t size,
                       void (*on_line)(pager *p, const char *js, size_t len))
{
	while (size > 0) {
		const uint8_t *nl = memchr(data, '\n', size);
		size_t n = nl ? (size_t)(nl - data) : size;
		if (n > cap - line->len) line->too_long = true;
		if (!line->too_long) { memcpy(buf + line->len, data, n); line->len += n; }
		if (!nl) return;
		if (line->too_long) on_line(p, NULL, 0);
		else if (line->len > 0) on_line(p, buf, line->len);
		*line = (pager_line){0};
		data += n + 1;
		size -= n + 1;
	}
}

void pager_watch_data(pager *p, const uint8_t *data, size_t size)
{
	read_lines(p, &p->watch_got, p->watch_line, sizeof p->watch_line, data, size, on_watch_line);
}

void pager_data(pager *p, const uint8_t *data, size_t size)
{
	read_lines(p, &p->got, p->line, sizeof p->line, data, size, on_line);
}
