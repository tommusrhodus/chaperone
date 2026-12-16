#include "jsmn.h"    // the parser itself, compiled here once
#include "pager.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "hex.h"
#include "menu.h"

#define READ_LABEL "herdr.seen"   // herdr keeps the last turn that was read here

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
	if (i < 0) return false;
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
	char buf[1100];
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
	p->now_ms = now_ms;
	if (p->held.on && (int32_t)(now_ms - p->held.until) >= 0) pager_flush(p);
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

const char *pager_name(const pager_item *it)
{
	return it->title[0] ? it->title : it->app[0] ? it->app : it->address;
}

static bool is_auth(const pager_item *it) { return !strcmp(it->kind, "auth"); }

bool pager_needs_answer(const pager_item *it) { return !it->finished && !it->answered && !is_auth(it); }

bool pager_holds(const pager *p, const pager_item *it)
{
	return p->held.on && !strcmp(p->held.to, it->address);
}

static pager_item *find(pager *p, const char *address)
{
	for (int i = 0; i < p->count; i++)
		if (!strcmp(p->items[i].address, address)) return &p->items[i];
	return NULL;
}

// Puts the list in order. One whose answer is held keeps its place, so
// undoing it doesn't move anything.
static bool goes_before(const pager *p, const pager_item *a, const pager_item *b)
{
	const pager_item *it[2] = { a, b };
	int rank[2];
	for (int i = 0; i < 2; i++)
		rank[i] = it[i]->answered && !pager_holds(p, it[i]) ? 3 : it[i]->finished ? 2 : is_auth(it[i]) ? 1 : 0;
	if (rank[0] != rank[1]) return rank[0] < rank[1];
	return rank[0] == 0 ? a->status_ms < b->status_ms : rank[0] == 2 && a->status_ms > b->status_ms;
}

static void sort_list(pager *p)
{
	for (int i = 1; i < p->count; i++) {
		static pager_item t;   // static: big for the stack
		t = p->items[i];
		int k = i;
		for (; k > 0 && goes_before(p, &t, &p->items[k - 1]); k--) p->items[k] = p->items[k - 1];
		p->items[k] = t;
	}
}

void pager_undo(pager *p)
{
	if (!p->held.on) return;
	pager_item *it = find(p, p->held.to);
	if (it) it->answered = false;
	p->held.on = false;
	p->note[0] = 0;
}

void pager_flush(pager *p)
{
	if (!p->held.on) return;
	pager_item *it = find(p, p->held.to);
	p->held.on = false;
	snprintf(p->keys_to, sizeof p->keys_to, "%s", p->held.to);
	snprintf(p->keys_name, sizeof p->keys_name, "%s", it ? pager_name(it) : p->held.to);
	p->keys_dismiss = !strcmp(p->held.method, "terminal.label");
	p->keys_id = request(p, p->held.method, p->held.params);
	sort_list(p);
}

// Drops the held answer if what it was answering is gone: someone got there
// first, or the agent asked something else.
static void check_held(pager *p, const char *name)
{
	if (!p->held.on) return;
	pager_item *it = find(p, p->held.to);
	if (it && it->status_ms == p->held.status_ms) return;
	p->held.on = false;
	if (it) it->answered = false;
	set_note(p, NOTE_BAD, "Not sent. %s has %s.", name, it ? "moved on" : "gone");
}

// The agent at index, if it can still be answered. Sends any answer that's
// held, since only one is at a time.
static pager_item *waiting(pager *p, int index)
{
	if (index < 0 || index >= p->count || p->items[index].answered || is_auth(&p->items[index])) return NULL;
	char address[sizeof p->items[0].address];
	snprintf(address, sizeof address, "%s", p->items[index].address);
	pager_flush(p);   // this can move it
	return find(p, address);
}

// Holds an answer: method's parameter `what` (text or keys) with a JSON value.
static void answer(pager *p, pager_item *it, const char *method, const char *what, const char *value)
{
	char addr[100];
	escape(addr, sizeof addr, it->address);
	snprintf(p->held.params, sizeof p->held.params, "{\"terminal\":\"%s\",\"%s\":%s}", addr, what, value);
	p->held.method = method;
	snprintf(p->held.to, sizeof p->held.to, "%s", it->address);
	p->held.status_ms = it->status_ms;
	p->held.until = p->now_ms + PAGER_UNDO_MS;
	p->held.on = true;
	it->answered = true;
}

void pager_answer(pager *p, int index, bool approve)
{
	pager_item *it = waiting(p, index);
	if (!it) return;
	answer(p, it, "terminal.keys", "keys", approve ? "[\"enter\"]" : "[\"esc\"]");
	set_note(p, approve ? NOTE_YES : NOTE_NO, "%s %s", approve ? "Approving" : "Denying", pager_name(it));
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
	set_note(p, yes ? NOTE_YES : NOTE_NO, "Saying %s: %s", yes ? "yes" : "no", pager_name(it));
}

void pager_dismiss(pager *p, int index)
{
	pager_item *it = waiting(p, index);
	if (!it || !it->finished) return;
	char labels[64];
	snprintf(labels, sizeof labels, "{\"" READ_LABEL "\":\"%llu\"}", (unsigned long long)it->turn);
	answer(p, it, "terminal.label", "labels", labels);
	set_note(p, NOTE_NO, "Dismissing %s", pager_name(it));
}

void pager_type(pager *p, int index, const char *text)
{
	pager_item *it = waiting(p, index);
	if (!it || !it->finished || !text[0]) return;
	char value[800];
	value[0] = '"';
	escape(value + 1, sizeof value - 2, text);
	strcat(value, "\"");
	answer(p, it, "terminal.send", "text", value);
	set_note(p, NOTE_YES, "Sending: %s", text);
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

// Copies s to out, at most n bytes of it and only whole characters.
// Returns false if it didn't all fit.
static bool copy_text(char *out, size_t cap, const char *s, size_t n)
{
	bool fits = n < cap;
	if (!fits) for (n = cap - 1; n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80; ) n--;
	memcpy(out, s, n);
	out[n] = 0;
	return fits;
}

void pager_read_msg(pager_item *it, const char *text, const char *cwd)
{
	static const char dots[] = "…", dot[] = " · ";
	size_t len = strlen(text), nd = sizeof dots - 1;
	it->tool[0] = 0;
	it->options = 0;
	it->cut = len >= nd && !strcmp(text + len - nd, dots);   // herdr shortens some

	const char *colon = strstr(text, ": ");
	if (!strncmp(text, "approve ", 8) && colon && colon > text + 8 && (size_t)(colon - text - 8) < sizeof it->tool &&
	    !memchr(text + 8, ' ', (size_t)(colon - text - 8))) {
		copy_text(it->tool, sizeof it->tool, text + 8, (size_t)(colon - text - 8));
		text = colon + 2;
		size_t c = strlen(cwd);
		if (c > 1 && !strncmp(text, cwd, c) && text[c] == '/') text += c + 1;
		len = strlen(text);
	} else if (!strncmp(text, "answer: ", 8)) {
		text += 8;
		len = strlen(text);
		// The answers, in brackets at the end: "(This · That)".
		const char *open = NULL;
		for (const char *s = strstr(text, " ("); s; s = strstr(s + 1, " (")) if (strstr(s, dot)) open = s;
		if (open && (text[len - 1] == ')' || it->cut)) {
			if (!it->cut) {
				it->options = 1;
				for (const char *s = strstr(open, dot); s; s = strstr(s + 1, dot)) it->options++;
			}
			it->cut = false;   // the question itself is whole
			len = (size_t)(open - text);
		}
	}
	if (!copy_text(it->msg, sizeof it->msg, text, len)) it->cut = true;
}

// Terminal titles often start with a spinner or symbol the fonts lack:
// U+2000 to U+2FFF (punctuation, arrows, dingbats, braille), emoji, and the
// emoji variation selector. Those are skipped.
static void clean_title(char *title)
{
	const char *s = title;
	for (;;) {
		const unsigned char *u = (const unsigned char *)s;
		if (u[0] == ' ') s++;
		else if (u[0] == 0xE2 && u[1] && u[2]) s += 3;
		else if (u[0] == 0xF0 && u[1] == 0x9F && u[2] && u[3]) s += 4;
		else if (u[0] == 0xEF && u[1] == 0xB8 && u[2] == 0x8F) s += 3;
		else break;
	}
	memmove(title, s, strlen(s) + 1);
}

// Whether the terminal at token j goes on the list.
static bool waits(const doc *d, int j, int state, uint64_t turn, bool *finished)
{
	*finished = !tok_is(d, state, "blocked");
	if (!*finished) return true;
	if (!tok_is(d, state, "done") && !tok_is(d, state, "idle")) return false;
	int parent = get(d, j, "parent");   // a helper: the agent that started it answers it
	if (parent >= 0 && d->t[parent].type == JSMN_STRING) return false;
	char seen[24];
	get_text(d, get(d, get(d, j, "labels"), READ_LABEL), seen, sizeof seen);
	uint64_t read = 0;
	for (const char *c = seen; *c >= '0' && *c <= '9'; c++) read = read * 10 + (uint64_t)(*c - '0');
	return turn > read;
}

static void take_list(pager *p, const doc *d, int terminals)
{
	static pager_item old[PAGER_MAX_ITEMS];   // static: too big for the stack
	static char msg[1024], cwd[256];
	char held_name[96];
	int old_count = p->count;
	memcpy(old, p->items, sizeof old);
	const pager_item *held = p->held.on ? find(p, p->held.to) : NULL;
	snprintf(held_name, sizeof held_name, "%s", held ? pager_name(held) : p->held.to);

	p->count = 0;
	p->agents = 0;
	uint64_t newest = 0;
	bool arrived = false;
	for (int pass = 0; pass < 2; pass++) {   // blocked ones first, in case they don't all fit
		int j = terminals + 1;
		for (int k = 0; k < d->t[terminals].size && j < d->count; k++, j = skip(d, j)) {
			if (!tok_is(d, get(d, j, "state"), "live")) continue;
			int status = get(d, j, "status");
			if (status < 0 || d->t[status].type != JSMN_OBJECT) continue;
			uint64_t status_ms = get_u64(d, get(d, j, "status_ms")), turn = get_u64(d, get(d, j, "turn"));
			if (pass == 0) p->agents++;
			if (status_ms > newest) newest = status_ms;
			bool finished;
			if (!waits(d, j, get(d, status, "state"), turn, &finished) || finished != (pass == 1)) continue;
			if (p->count == PAGER_MAX_ITEMS) continue;

			pager_item *it = &p->items[p->count++];
			memset(it, 0, sizeof *it);
			get_text(d, get(d, j, "address"), it->address, sizeof it->address);
			get_text(d, get(d, j, "title"), it->title, sizeof it->title);
			clean_title(it->title);
			get_text(d, get(d, status, "app"), it->app, sizeof it->app);
			get_text(d, get(d, status, "kind"), it->kind, sizeof it->kind);
			get_text(d, get(d, status, "msg"), msg, sizeof msg);
			get_text(d, get(d, j, "cwd"), cwd, sizeof cwd);
			pager_read_msg(it, msg, cwd);
			it->status_ms = status_ms;
			it->turn = turn;
			it->finished = finished;
			bool known = false;
			for (int o = 0; o < old_count; o++) {
				if (old[o].status_ms != it->status_ms || strcmp(old[o].address, it->address) != 0) continue;
				known = true;
				it->answered = old[o].answered;
			}
			if (!known && !finished) arrived = true;
		}
	}
	check_held(p, held_name);
	sort_list(p);
	if (arrived && p->have_list) p->arrivals++;
	if (newest > p->newest_ms) {
		if (p->have_list) p->news++;
		p->newest_ms = newest;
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
			int kind = get(&d, get(&d, error, "data"), "kind");
			get_text(&d, get(&d, error, "message"), text, sizeof text);
			if (tok_is(&d, kind, "not_found") || tok_is(&d, kind, "finished"))
				set_note(p, NOTE_BAD, "Not sent. %s has gone.", p->keys_name);
			else set_note(p, NOTE_BAD, "Not sent: %s", text);
			pager_item *it = find(p, p->keys_to);
			if (it) { it->answered = false; sort_list(p); }   // so it can be answered again
		} else if (p->keys_dismiss) {
			set_note(p, NOTE_YES, "Dismissed %s", p->keys_name);
			p->list_wanted = true;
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
