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

#define LIST_EVERY_MS 2000

void pager_tick(pager *p, uint32_t now_ms)
{
	if (p->list_id || (int32_t)(now_ms - p->list_due_ms) < 0) return;
	p->list_id = request(p, "terminal.list", "{}");
	p->list_due_ms = now_ms + LIST_EVERY_MS;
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
	int j = terminals + 1;
	for (int k = 0; k < d->t[terminals].size && j < d->count; k++, j = skip(d, j)) {
		if (!tok_is(d, get(d, j, "state"), "live")) continue;
		int status = get(d, j, "status");
		if (status < 0 || d->t[status].type != JSMN_OBJECT) continue;
		p->agents++;
		if (!tok_is(d, get(d, status, "state"), "blocked")) continue;
		if (p->count == PAGER_MAX_ITEMS) continue;

		pager_item *it = &p->items[p->count++];
		memset(it, 0, sizeof *it);
		get_text(d, get(d, j, "address"), it->address, sizeof it->address);
		get_text(d, get(d, j, "title"), it->title, sizeof it->title);
		get_text(d, get(d, status, "app"), it->app, sizeof it->app);
		get_text(d, get(d, status, "kind"), it->kind, sizeof it->kind);
		get_text(d, get(d, status, "msg"), it->msg, sizeof it->msg);
		it->status_ms = get_u64(d, get(d, j, "status_ms"));
		for (int o = 0; o < old_count; o++) {
			if (old[o].answered && old[o].status_ms == it->status_ms &&
			    strcmp(old[o].address, it->address) == 0) it->answered = true;
		}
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
