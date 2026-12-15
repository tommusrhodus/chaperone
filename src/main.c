// Chaperone: lists the herdr agents waiting for an answer, and approves
// (Enter) or denies (Esc) them, over SSH to the Mac's `hc connect`.
//
//   Up/Down  pick an agent       A  approve     B  deny
//   Right    read its screen     Left  back     Crank  scroll the screen
//
// The first time, it sets itself up like the Herdr phone app: you type the
// Mac's address, user name and password, check the Mac's key fingerprint,
// and it installs a login key of its own (see pair.c). main.lua shows the
// on-screen keyboard, which only the Lua API has, and calls chaperone.*.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pd_api.h"

#include "config.h"
#include "monocypher.h"
#include "pager.h"
#include "pair.h"
#include "rng.h"
#include "ssh.h"

#define W 400
#define H 240
#define RETRY_MS     5000
#define SILENCE_MS  20000   // the list is asked for every 2 s, so this means trouble
#define NOTE_MS      3000

typedef enum { SETUP, BROKEN, ASKING, OPENING, RUNNING, DOWN } phase;
enum { F_HOST, F_USER, F_PASSWORD, F_CONNECT, F_COUNT };

static PlaydateAPI *pd;

static struct {
	app_config cfg;
	char       message[200];  // shown when there's no list
	phase      phase;
	uint32_t   retry_at;
	uint32_t   last_rx;
	uint32_t   last_keepalive;

	crypto_blake2b_ctx pool;  // device noise, stirred every frame
	bool       rng_ready;
	rng_state  rng;

	bool          access_answered, access_allowed;
	TCPConnection *conn;
	bool          open_done, closed;
	PDNetErr      open_err;

	ssh_client *ssh;
	pager      *pg;
	bool        pager_started;

	// First-time setup
	bool    pairing;          // this connection installs our key
	pairing pr;
	char    host[128], user[64], password[128];
	char    form_error[200];
	int     field;
	int     want_text;        // field to ask main.lua to edit, or -1
	bool    editing;          // the keyboard is up for edit_field
	int     edit_field;
	char    draft[128];       // what's typed so far
	bool    keyboard;         // main.lua says the keyboard is showing
	bool    reset_requested;
	char    command[2048];

	char selected[48];        // address of the picked agent
	int  top;                 // first row shown
	bool peek;                // showing a screen
	char peek_of[48];
	int  peek_serial;
	int  peek_top;
	float crank;

	int      note_serial;
	uint32_t note_until;

	LCDFont *bold, *small;
} app;

static uint8_t read_buf[8192];

static uint32_t now(void) { return pd->system->getCurrentTimeMilliseconds(); }

// ---------------------------------------------------------------- files and noise

static int read_file(const char *name, void *buf, int cap)
{
	SDFile *f = pd->file->open(name, kFileReadData);
	if (!f) return -1;
	int n = pd->file->read(f, buf, (unsigned)cap);
	pd->file->close(f);
	return n;
}

static bool write_file(const char *name, const void *buf, int len)
{
	SDFile *f = pd->file->open(name, kFileWrite);
	if (!f) return false;
	int n = pd->file->write(f, buf, (unsigned)len);
	int c = pd->file->close(f);
	return n == len && c == 0;
}

// One line to the console and to log.txt in the data folder (which can be
// read on the Mac through pdutil datadisk). Never pass secrets here.
static void say(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	pd->system->logToConsole("chaperone: %s", line);
	SDFile *f = pd->file->open("log.txt", kFileAppend);
	if (f) {
		char stamp[16];
		int n = snprintf(stamp, sizeof stamp, "%u ", (unsigned)now());
		pd->file->write(f, stamp, (unsigned)n);
		pd->file->write(f, line, (unsigned)strlen(line));
		pd->file->write(f, "\n", 1);
		pd->file->close(f);
	}
}

static void broken(const char *fmt, const char *detail)
{
	snprintf(app.message, sizeof app.message, fmt, detail);
	app.phase = BROKEN;
	say("%s", app.message);
}

// Everything that varies: clocks, the accelerometer's jitter, the crank,
// the buttons. Fed every frame; key presses on the keyboard add their timing.
static void stir(void)
{
	struct {
		unsigned int ms, epoch, epoch_ms;
		float elapsed, battery, crank, ax, ay, az;
		int buttons;
	} n;
	PDButtons held, pushed, released;
	n.ms = now();
	n.epoch = pd->system->getSecondsSinceEpoch(&n.epoch_ms);
	n.elapsed = pd->system->getElapsedTime();
	n.battery = pd->system->getBatteryVoltage();
	n.crank = pd->system->getCrankAngle();
	pd->system->getAccelerometer(&n.ax, &n.ay, &n.az);
	pd->system->getButtonState(&held, &pushed, &released);
	n.buttons = (int)held;
	crypto_blake2b_update(&app.pool, (const uint8_t *)&n, sizeof n);
}

static void pool_digest(uint8_t out[32])
{
	crypto_blake2b_ctx copy = app.pool;
	crypto_blake2b_final(&copy, out);
}

// Mixes the stored seed with device noise and saves the next seed before
// anything random is used. Returns false if the seed can't be read or saved.
static bool start_rng(void)
{
	uint8_t seed[32], noise[32], next[32];
	if (read_file("rng.seed", seed, 32) != 32) {
		broken("%s", "rng.seed is missing. Choose \"set up again\" from the menu.");
		return false;
	}
	pool_digest(noise);
	rng_init(&app.rng, seed, noise, sizeof noise, next);
	if (!write_file("rng.seed", next, 32)) {
		broken("%s", "Couldn't save rng.seed, so it isn't safe to connect.");
		return false;
	}
	app.rng_ready = true;
	return true;
}

// ---------------------------------------------------------------- network

static const char *net_error(PDNetErr e)
{
	switch (e) {
	case NET_NO_DEVICE: return "no Wi-Fi device";
	case NET_NOT_CONNECTED_TO_AP: return "not on Wi-Fi";
	case NET_CONNECTION_CLOSED: return "connection closed";
	case NET_READ_TIMEOUT: case NET_WRITE_TIMEOUT: return "timed out";
	default: return "network error";
	}
}

static void close_connection(void)
{
	if (app.conn) {
		pd->network->tcp->close(app.conn);
		pd->network->tcp->release(app.conn);
		app.conn = NULL;
	}
	if (app.ssh) ssh_wipe(app.ssh);
	app.pager_started = false;
	app.peek = false;
	pager_init(app.pg, NULL, NULL);
}

static void back_to_setup(const char *why)
{
	close_connection();
	if (app.pairing) pair_wipe(&app.pr);
	app.pairing = false;
	crypto_wipe(app.password, sizeof app.password);
	snprintf(app.form_error, sizeof app.form_error, "%s", why ? why : "");
	app.field = F_PASSWORD;
	app.phase = SETUP;
	if (why) say("setup: %s", why);
}

static void disconnect(const char *why)
{
	if (app.pairing) { back_to_setup(why); return; }
	close_connection();
	snprintf(app.message, sizeof app.message, "%s\nTrying again in a few seconds.", why);
	say("disconnected: %s", why);
	app.phase = DOWN;
	app.retry_at = now() + RETRY_MS;
}

static void on_wifi(PDNetErr err)
{
	say("Wi-Fi: %d", (int)err);
}

static void on_access(bool allowed, void *ud)
{
	(void)ud;
	say("network permission: %s", allowed ? "allowed" : "refused");
	app.access_allowed = allowed;
	app.access_answered = true;
}

static void on_open(TCPConnection *c, PDNetErr err, void *ud)
{
	(void)c; (void)ud;
	say("open callback: %d", (int)err);
	app.open_err = err;
	app.open_done = true;
}

static void on_closed(TCPConnection *c, PDNetErr err)
{
	(void)c;
	say("closed callback: %d", (int)err);
	app.closed = true;
}

static void open_connection(void)
{
	app.open_done = app.closed = false;
	say("newConnection %s:%d", app.cfg.host, app.cfg.port);
	app.conn = pd->network->tcp->newConnection(app.cfg.host, app.cfg.port, false);
	say("newConnection -> %s", app.conn ? "ok" : "NULL");
	if (!app.conn) { disconnect("Couldn't make a connection."); return; }
	pd->network->tcp->setConnectTimeout(app.conn, 10000);
	pd->network->tcp->setConnectionClosedCallback(app.conn, on_closed);
	say("open");
	PDNetErr e = pd->network->tcp->open(app.conn, on_open, &app);
	say("open -> %d", (int)e);
	if (e != NET_OK) { disconnect(net_error(e)); return; }
	snprintf(app.message, sizeof app.message, "Connecting to %s…", app.cfg.host);
	app.phase = OPENING;
}

static void connect(void)
{
	if (!app.rng_ready && !start_rng()) return;
	say("connect %s (setting up: %s)", app.cfg.host, app.pairing ? "yes" : "no");
	pd->network->setEnabled(true, on_wifi);
	say("requestAccess");
	enum accessReply r = pd->network->tcp->requestAccess(app.cfg.host, app.cfg.port, false,
		"Chaperone reads and answers your waiting agents over SSH.", on_access, &app);
	say("requestAccess -> %d", (int)r);
	if (r == kAccessAllow) {
		open_connection();
	} else if (r == kAccessDeny) {
		const char *why = "Network access is turned off for this app. Allow it in Settings > Permissions.";
		if (app.pairing) back_to_setup(why); else broken("%s", why);
	} else {
		say("asking for network permission");
		app.access_answered = false;
		snprintf(app.message, sizeof app.message, "%s", "Waiting for network permission…");
		app.phase = ASKING;
	}
}

static void ssh_out(void *ctx, const char *data, size_t size)
{
	(void)ctx;
	ssh_send(app.ssh, (const uint8_t *)data, size);
}

static void ssh_data(void *ctx, const uint8_t *data, size_t size)
{
	(void)ctx;
	if (app.pairing) pair_data(&app.pr, data, size);
	else pager_data(app.pg, data, size);
}

static void start_ssh(void)
{
	ssh_config sc = { .user = app.cfg.user, .command = app.cfg.command,
	                  .random = rng_fill, .random_ctx = &app.rng, .on_data = ssh_data };
	memcpy(sc.host_key, app.cfg.host_key, 32);
	memcpy(sc.client_seed, app.cfg.key, 32);
	if (app.pairing) {
		pair_command(app.command, sizeof app.command, "$HOME/.ssh/authorized_keys");
		sc.command = app.command;
		sc.password = app.password;
		sc.trust_first_key = true;
	}
	say("ssh_start");
	ssh_start(app.ssh, &sc);
	pager_init(app.pg, ssh_out, NULL);
	snprintf(app.message, sizeof app.message, "Talking to %s…", app.cfg.host);
	app.phase = RUNNING;
	app.last_rx = now();
	say("connected, starting SSH");
}

// Saves what setup learned, then connects the ordinary way.
static void finish_pairing(void)
{
	char text[600], hk[65], key[65];
	for (int i = 0; i < 32; i++) {
		snprintf(hk + 2*i, 3, "%02x", app.ssh->server_key[i]);
		snprintf(key + 2*i, 3, "%02x", app.pr.key_seed[i]);
	}
	int n = snprintf(text, sizeof text, "host=%s\nport=%d\nuser=%s\ncommand=%s connect\nhostkey=%s\nkey=%s\n",
	                 app.cfg.host, app.cfg.port, app.cfg.user, app.pr.hc_path, hk, key);
	bool saved = n > 0 && (size_t)n < sizeof text &&
	             write_file("rng.seed", app.pr.next_seed, 32) &&
	             write_file("config.txt", text, n) &&
	             config_parse(&app.cfg, text, (size_t)n) == NULL;
	crypto_wipe(text, sizeof text);
	crypto_wipe(key, sizeof key);
	if (!saved) { back_to_setup("The key is on the Mac, but saving it here failed. Try again."); return; }

	say("setup done");
	close_connection();
	pair_wipe(&app.pr);
	app.pairing = false;
	app.rng_ready = false;   // start again from the new rng.seed, which has the Mac's randomness in it
	app.phase = DOWN;
	app.retry_at = now();
	snprintf(app.message, sizeof app.message, "%s", "Set up. Connecting…");
}

static void pump(void)
{
	TCPConnection *c = app.conn;
	size_t avail = pd->network->tcp->getBytesAvailable(c);
	while (avail > 0 && app.ssh->state != SSH_FAILED) {
		size_t n = ssh_input_space(app.ssh);
		if (n > sizeof read_buf) n = sizeof read_buf;
		if (n > avail) n = avail;
		if (n == 0) break;
		int r = pd->network->tcp->read(c, read_buf, n);
		if (r < 0) { disconnect(net_error((PDNetErr)r)); return; }
		if (r == 0) break;
		app.last_rx = now();
		ssh_receive(app.ssh, read_buf, (size_t)r);
		avail = pd->network->tcp->getBytesAvailable(c);
	}

	if (!app.pairing && app.ssh->state == SSH_OPEN && !app.pager_started) {
		say("logged in, hc connect running");
		pager_start(app.pg);
		app.pager_started = true;
	}
	if (app.pager_started) pager_tick(app.pg, now());

	size_t out_len;
	const uint8_t *out = ssh_output(app.ssh, &out_len);
	if (out_len > 0) {
		int w = pd->network->tcp->write(c, out, out_len);
		if (w > 0) ssh_output_done(app.ssh, (size_t)w);
		else if (w < 0 && w != NET_WRITE_BUSY) { disconnect(net_error((PDNetErr)w)); return; }
	}

	if (app.pairing) {
		if (app.ssh->state == SSH_HOSTKEY && (int32_t)(now() - app.last_keepalive) > 10000) {
			ssh_keepalive(app.ssh);   // keeps Wi-Fi up while the fingerprint is checked
			app.last_keepalive = now();
		}
		if (app.pr.error[0]) back_to_setup(app.pr.error);
		else if (app.ssh->state == SSH_FAILED) back_to_setup(app.ssh->error);
		else if (app.ssh->state == SSH_CLOSED || app.closed) {
			if (app.pr.done) finish_pairing();
			else if (app.ssh->state == SSH_HOSTKEY) back_to_setup("The Mac stopped waiting (it allows 2 minutes). Try again.");
			else back_to_setup("The Mac ended setup early.");
		}
		return;
	}
	if (app.ssh->state == SSH_FAILED) disconnect(app.ssh->error);
	else if (app.ssh->state == SSH_CLOSED) disconnect("hc connect ended on the Mac.");
	else if (app.closed) disconnect("The Mac closed the connection.");
	else if (app.pager_started && (int32_t)(now() - app.last_rx) > SILENCE_MS) disconnect("No reply from the Mac.");
}

static void start_pairing(void)
{
	say("Connect pressed");
	if (!app.host[0] || !app.user[0] || !app.password[0]) {
		say("not all filled in");
		snprintf(app.form_error, sizeof app.form_error, "%s", "Fill in all three first.");
		return;
	}
	uint8_t noise[32], unused[32];
	pool_digest(noise);
	rng_init(&app.rng, noise, "pair", 4, unused);   // no rng.seed yet: device noise only
	app.rng_ready = true;
	pair_init(&app.pr, noise, ssh_out, NULL);
	crypto_wipe(noise, sizeof noise);

	memset(&app.cfg, 0, sizeof app.cfg);
	snprintf(app.cfg.host, sizeof app.cfg.host, "%s", app.host);
	snprintf(app.cfg.user, sizeof app.cfg.user, "%s", app.user);
	app.cfg.port = 22;
	app.form_error[0] = 0;
	app.pairing = true;
	connect();
}

// ---------------------------------------------------------------- drawing

static size_t codepoints(const char *s)
{
	size_t n = 0;
	for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
	return n;
}

// Byte offset of codepoint n in s.
static size_t byte_at(const char *s, size_t n)
{
	size_t i = 0;
	while (s[i] && n > 0) {
		i++;
		while (((unsigned char)s[i] & 0xC0) == 0x80) i++;
		n--;
	}
	return i;
}

static int text_width(LCDFont *f, const char *s, size_t cps)
{
	return pd->graphics->getTextWidth(f, s, cps, kUTF8Encoding, 0);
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

// One line of text, cut with an ellipsis if it's too wide. Newlines become spaces.
static void draw_line(LCDFont *f, const char *text, int x, int y, int width)
{
	char s[256];
	snprintf(s, sizeof s, "%s", text);
	for (char *p = s; *p; p++) if (*p == '\n' || *p == '\t' || *p == '\r') *p = ' ';
	pd->graphics->setFont(f);
	size_t cps = codepoints(s);
	if (text_width(f, s, cps) <= width) {
		pd->graphics->drawText(s, cps, kUTF8Encoding, x, y);
		return;
	}
	int dots = text_width(f, "…", 1);
	size_t n = fit(f, s, cps, width - dots);
	pd->graphics->drawText(s, n, kUTF8Encoding, x, y);
	pd->graphics->drawText("…", 1, kUTF8Encoding, x + text_width(f, s, n), y);
}

static void draw_centered(LCDFont *f, const char *text, int y)
{
	pd->graphics->setFont(f);
	size_t cps = codepoints(text);
	pd->graphics->drawText(text, cps, kUTF8Encoding, (W - text_width(f, text, cps)) / 2, y);
}

static void draw_wrapped(LCDFont *f, const char *text, int x, int y, int w, int h, PDTextWrappingMode wrap,
                         PDTextAlignment align)
{
	pd->graphics->setFont(f);
	pd->graphics->drawTextInRect(text, codepoints(text), kUTF8Encoding, x, y, w, h, wrap, align);
}

static void draw_message(const char *text)
{
	draw_wrapped(app.small, text, 20, 80, W - 40, 120, kWrapWord, kAlignTextCenter);
}

static void draw_header(const char *left, const char *right)
{
	draw_line(app.bold, left, 8, 4, 240);
	pd->graphics->setFont(app.small);
	size_t cps = codepoints(right);
	int w = text_width(app.small, right, cps);
	pd->graphics->drawText(right, cps, kUTF8Encoding, W - 8 - w, 6);
	pd->graphics->drawLine(0, 25, W, 25, 1, kColorBlack);
}

static void draw_footer(const char *hint)
{
	pd->graphics->drawLine(0, H - 22, W, H - 22, 1, kColorBlack);
	const char *text = hint;
	if (app.pg->note_serial != app.note_serial) {
		app.note_serial = app.pg->note_serial;
		app.note_until = now() + NOTE_MS;
	}
	if ((int32_t)(app.note_until - now()) > 0) text = app.pg->note;
	draw_line(app.small, text, 8, H - 18, W - 16);
}

static int find_item(const char *address)
{
	for (int i = 0; i < app.pg->count; i++)
		if (strcmp(app.pg->items[i].address, address) == 0) return i;
	return -1;
}

#define ROW_H   46
#define LIST_Y  28
#define ROWS    ((H - 24 - LIST_Y) / ROW_H)

static void draw_list(void)
{
	pager *p = app.pg;
	char right[64];
	snprintf(right, sizeof right, "%d waiting · %d agents", p->count, p->agents);
	draw_header("Chaperone", right);

	if (p->count == 0) {
		draw_centered(app.bold, "Nobody's waiting.", 100);
		draw_footer("Agents that need an answer show up here.");
		return;
	}

	int sel = find_item(app.selected);
	if (sel < 0) {
		sel = 0;
		snprintf(app.selected, sizeof app.selected, "%s", p->items[0].address);
	}
	if (sel < app.top) app.top = sel;
	if (sel >= app.top + ROWS) app.top = sel - ROWS + 1;
	if (app.top > p->count - ROWS) app.top = p->count - ROWS;
	if (app.top < 0) app.top = 0;

	for (int i = app.top; i < p->count && i < app.top + ROWS; i++) {
		pager_item *it = &p->items[i];
		int y = LIST_Y + (i - app.top) * ROW_H;
		if (i == sel) {
			pd->graphics->fillRect(0, y - 2, W, ROW_H - 2, kColorBlack);
			pd->graphics->setDrawMode(kDrawModeFillWhite);
		}
		const char *name = it->title[0] ? it->title : it->app[0] ? it->app : it->address;
		char line[256];
		snprintf(line, sizeof line, "%s  (%s)", name, it->address);
		draw_line(app.bold, line, 8, y + 2, W - 16);
		if (it->answered) snprintf(line, sizeof line, "Answered. Waiting for it to move on…");
		else snprintf(line, sizeof line, "%s%s%s", it->kind[0] ? it->kind : "waiting", it->msg[0] ? ": " : "", it->msg);
		draw_line(app.small, line, 8, y + 22, W - 16);
		pd->graphics->setDrawMode(kDrawModeCopy);
	}
	draw_footer("Ⓐ approve   Ⓑ deny   right: read screen");
}

// The peek view: the agent's screen, wrapped, scrolled with the crank.
static void draw_peek(void)
{
	pager *p = app.pg;
	int sel = find_item(app.peek_of);
	pager_item *it = sel >= 0 ? &p->items[sel] : NULL;
	char title[160];
	snprintf(title, sizeof title, "%s", it && it->title[0] ? it->title : app.peek_of);
	draw_header(title, it ? (it->answered ? "answered" : "waiting") : "no longer waiting");

	if (p->screen_serial == app.peek_serial) {
		draw_message("Reading the screen…");
		draw_footer("left: back");
		return;
	}

	// Wrap the screen text into display lines.
	static struct { const char *s; size_t cps; } lines[800];
	int count = 0;
	int width = W - 16;
	const char *s = p->screen;
	while (*s && count < 800) {
		const char *nl = strchr(s, '\n');
		size_t bytes = nl ? (size_t)(nl - s) : strlen(s);
		char seg[1024];
		if (bytes >= sizeof seg) bytes = sizeof seg - 1;
		memcpy(seg, s, bytes);
		seg[bytes] = 0;
		size_t left = codepoints(seg);
		const char *at = s;
		if (left == 0) { lines[count].s = at; lines[count].cps = 0; count++; }
		while (left > 0 && count < 800) {
			size_t n = fit(app.small, at, left, width);
			if (n == 0) n = 1;
			lines[count].s = at;
			lines[count].cps = n;
			count++;
			at += byte_at(at, n);
			left -= n;
		}
		s = nl ? nl + 1 : s + strlen(s);
	}
	while (count > 0 && lines[count - 1].cps == 0) count--;   // blank lines at the bottom

	int line_h = pd->graphics->getFontHeight(app.small) + 2;
	int shown = (H - 24 - 30) / line_h;
	int max_top = count > shown ? count - shown : 0;
	if (app.peek_top < 0 || app.peek_top > max_top) app.peek_top = max_top;

	pd->graphics->setFont(app.small);
	for (int i = 0; i < shown && app.peek_top + i < count; i++)
		pd->graphics->drawText(lines[app.peek_top + i].s, lines[app.peek_top + i].cps, kUTF8Encoding,
		                       8, 30 + i * line_h);
	draw_footer(it ? "Ⓐ approve   Ⓑ deny   left: back   crank scrolls" : "left: back");
}

// First-time setup: three fields and a button. Kept to the left half so
// the keyboard, which slides in from the right, doesn't hide it.
static void draw_setup(void)
{
	draw_header("Chaperone", "set up");
	static const char *labels[] = { "Mac address", "User name on the Mac", "Mac password" };
	const char *values[] = { app.host, app.user, NULL };
	char dots[32], typing[140];   // the bold font has no bullet, so stars
	size_t pw = strlen(app.editing && app.edit_field == F_PASSWORD ? app.draft : app.password);
	if (pw > 20) pw = 20;
	memset(dots, '*', pw);
	dots[pw] = 0;
	values[F_PASSWORD] = dots;
	if (app.editing) {
		snprintf(typing, sizeof typing, "%s|", app.edit_field == F_PASSWORD ? dots : app.draft);
		values[app.edit_field] = typing;
	}

	for (int i = 0; i < F_CONNECT; i++) {
		int y = 30 + i * 42;
		if (i == app.field) {
			pd->graphics->fillRect(0, y - 2, 216, 40, kColorBlack);
			pd->graphics->setDrawMode(kDrawModeFillWhite);
		}
		draw_line(app.small, labels[i], 8, y, 200);
		if (values[i][0]) draw_line(app.bold, values[i], 8, y + 17, 200);
		else draw_line(app.small, "not set", 8, y + 19, 200);
		pd->graphics->setDrawMode(kDrawModeCopy);
	}
	int y = 30 + F_CONNECT * 42;
	if (app.field == F_CONNECT) {
		pd->graphics->fillRect(0, y - 2, 216, 26, kColorBlack);
		pd->graphics->setDrawMode(kDrawModeFillWhite);
	}
	draw_line(app.bold, "Connect", 8, y + 2, 200);
	pd->graphics->setDrawMode(kDrawModeCopy);

	static const char *hints[] = {
		"The Mac's IP address: System Settings > Wi-Fi > Details. Remote Login must be on (General > Sharing).",
		"Your short user name on the Mac. In Terminal, whoami shows it.",
		"Used once, to put this Playdate's own key on the Mac. It isn't saved.",
		"Next you'll check the Mac's fingerprint before the password is sent.",
	};
	if (!app.keyboard)
		draw_wrapped(app.small, app.form_error[0] ? app.form_error : hints[app.field],
		             228, 34, W - 236, 170, kWrapWord, kAlignTextLeft);
	if (!app.keyboard) draw_footer(app.field == F_CONNECT ? "Ⓐ connect   up/down to move" : "Ⓐ edit   up/down to move");
}

static void draw_fingerprint(void)
{
	char fp[52];
	ssh_fingerprint(app.ssh, fp);
	draw_header("Is this your Mac?", app.cfg.host);
	draw_wrapped(app.bold, fp, 12, 40, W - 24, 50, kWrapCharacter, kAlignTextLeft);
	draw_wrapped(app.small,
	             "Check it on the Mac: in Terminal, run\nssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub\n"
	             "and compare. Your password is only sent if you say yes.",
	             12, 100, W - 24, 100, kWrapWord, kAlignTextLeft);
	draw_footer("Ⓐ yes, it matches   Ⓑ cancel");
}

static void draw(void)
{
	pd->graphics->clear(kColorWhite);
	pd->graphics->setDrawMode(kDrawModeCopy);
	if (app.phase == SETUP) { draw_setup(); return; }
	if (app.phase == RUNNING && app.pairing && app.ssh->state == SSH_HOSTKEY) { draw_fingerprint(); return; }
	if (app.phase == RUNNING && app.pager_started && app.pg->have_list) {
		if (app.peek) draw_peek(); else draw_list();
		return;
	}
	draw_header("Chaperone", app.pairing ? "setting up" : app.phase == BROKEN ? "stopped" : "offline");
	if (app.pairing && app.phase == RUNNING && app.ssh->state >= SSH_AUTH)
		draw_message("Logging in and installing this Playdate's key…");
	else
		draw_message(app.message);
}

// ---------------------------------------------------------------- input

static void input_setup(PDButtons pushed)
{
	if ((pushed & kButtonDown) && app.field < F_CONNECT) app.field++;
	if ((pushed & kButtonUp) && app.field > 0) app.field--;
	if (pushed & kButtonA) {
		if (app.field == F_CONNECT) start_pairing();
		else {
			app.want_text = app.edit_field = app.field;
			app.draft[0] = 0;
			app.editing = true;
		}
	}
}

#ifdef FRAME_DUMP
static PDButtons test_pushed;   // test builds: buttons pressed by a script
#endif

static void input(void)
{
	PDButtons held, pushed, released;
	pd->system->getButtonState(&held, &pushed, &released);
#ifdef FRAME_DUMP
	pushed |= test_pushed;
	test_pushed = 0;
#endif
	float crank = pd->system->getCrankChange();
	if (app.keyboard || app.editing) return;   // the keyboard has the buttons
	pager *p = app.pg;

	if (app.phase == SETUP) { input_setup(pushed); return; }
	if (app.phase == RUNNING && app.pairing && app.ssh->state == SSH_HOSTKEY) {
		if (pushed & kButtonA) {
			ssh_accept_host_key(app.ssh);           // sends the password
			crypto_wipe(app.password, sizeof app.password);
		}
		if (pushed & kButtonB) back_to_setup("Cancelled: the key didn't match.");
		return;
	}
	if (!(app.phase == RUNNING && app.pager_started && p->have_list)) return;

	if (app.peek) {
		int sel = find_item(app.peek_of);
		app.crank += crank;
		while (app.crank > 20) { app.peek_top++; app.crank -= 20; }
		while (app.crank < -20) { app.peek_top--; app.crank += 20; }
		if (app.peek_top < 0) app.peek_top = 0;   // draw_peek clamps the bottom
		if (pushed & kButtonDown) app.peek_top += 3;
		if (pushed & kButtonUp) app.peek_top = app.peek_top > 3 ? app.peek_top - 3 : 0;
		if (pushed & kButtonLeft) app.peek = false;
		if (sel >= 0 && (pushed & kButtonA)) { pager_answer(p, sel, true); app.peek = false; }
		if (sel >= 0 && (pushed & kButtonB)) { pager_answer(p, sel, false); app.peek = false; }
		return;
	}

	if (p->count == 0) return;
	int sel = find_item(app.selected);
	if (sel < 0) sel = 0;
	if ((pushed & kButtonDown) && sel < p->count - 1) sel++;
	if ((pushed & kButtonUp) && sel > 0) sel--;
	snprintf(app.selected, sizeof app.selected, "%s", p->items[sel].address);
	if (pushed & kButtonA) pager_answer(p, sel, true);
	if (pushed & kButtonB) pager_answer(p, sel, false);
	if (pushed & kButtonRight) {
		snprintf(app.peek_of, sizeof app.peek_of, "%s", p->items[sel].address);
		app.peek_serial = p->screen_serial;
		app.peek_top = -1;   // start at the bottom, where the question is
		app.crank = 0;
		app.peek = true;
		pager_read_screen(p, sel);
	}
}

// ---------------------------------------------------------------- loop

static void go_to_setup(void)
{
	snprintf(app.host, sizeof app.host, "%s", app.cfg.host);
	snprintf(app.user, sizeof app.user, "%s", app.cfg.user);
	app.field = app.host[0] ? F_PASSWORD : F_HOST;
	app.form_error[0] = 0;
	app.phase = SETUP;
}

// setup.txt (host=, user=, password= lines), copied in from the Mac, fills
// in the setup form. It's deleted as soon as it's read, so a password in it
// doesn't stay on the Playdate.
static void prefill(void)
{
	char text[512];
	int n = read_file("setup.txt", text, sizeof text - 1);
	if (n <= 0) return;
	pd->file->unlink("setup.txt", 0);
	text[n] = 0;
	for (char *line = text; line && *line; ) {
		char *next = strchr(line, '\n');
		if (next) *next++ = 0;
		size_t len = strlen(line);
		if (len > 0 && line[len - 1] == '\r') line[--len] = 0;
		if (!strncmp(line, "host=", 5)) snprintf(app.host, sizeof app.host, "%s", line + 5);
		else if (!strncmp(line, "user=", 5)) snprintf(app.user, sizeof app.user, "%s", line + 5);
		else if (!strncmp(line, "password=", 9)) snprintf(app.password, sizeof app.password, "%s", line + 9);
		line = next;
	}
	crypto_wipe(text, sizeof text);
	app.field = F_CONNECT;
	say("setup filled in from setup.txt (deleted)");
}

static void on_menu_setup(void *ud)
{
	(void)ud;
	app.reset_requested = true;
}

static void update(void)
{
	stir();
	if (app.reset_requested) {
		app.reset_requested = false;
		close_connection();
		if (app.pairing) pair_wipe(&app.pr);
		app.pairing = false;
		go_to_setup();
	}
	switch (app.phase) {
	case ASKING:
		if (app.access_answered) {
			if (app.access_allowed) open_connection();
			else if (app.pairing) back_to_setup("Network access was refused. Allow it in Settings > Permissions.");
			else broken("%s", "Network access was refused. Allow it in Settings > Permissions.");
		}
		break;
	case OPENING:
		if (app.open_done) {
			if (app.open_err == NET_OK) start_ssh();
			else {
				char why[200];
				snprintf(why, sizeof why, "Couldn't reach %s: %s.", app.cfg.host, net_error(app.open_err));
				disconnect(why);
			}
		}
		break;
	case RUNNING:
		pump();
		break;
	case DOWN:
		if ((int32_t)(now() - app.retry_at) >= 0) connect();
		break;
	case SETUP:
	case BROKEN:
		break;
	}
	input();
	draw();
#ifdef FRAME_DUMP
	// Test builds only: save the screen as frame.pbm twice a second.
	static uint32_t last_dump;
	if ((int32_t)(now() - last_dump) > 500) {
		static uint8_t pbm[16 + 50 * H];
		int n = snprintf((char *)pbm, 16, "P4\n%d %d\n", W, H);
		const uint8_t *frame = pd->graphics->getFrame();
		for (int y = 0; y < H; y++)
			for (int x = 0; x < 50; x++) pbm[n + y * 50 + x] = (uint8_t)~frame[y * LCD_ROWSIZE + x];
		write_file("frame.pbm", pbm, n + 50 * H);
		last_dump = now();
	}
#endif
}

// ---------------------------------------------------------------- Lua bridge

// chaperone.update(keyboardShowing, textSoFar or nil)
static int lua_update(lua_State *L)
{
	(void)L;
	app.keyboard = pd->lua->getArgBool(1);
	if (app.editing && !pd->lua->argIsNil(2))
		snprintf(app.draft, sizeof app.draft, "%s", pd->lua->getArgString(2));
	update();
	return 0;
}

// chaperone.wantsText() -> field, text  (or nil)
static int lua_wants_text(lua_State *L)
{
	(void)L;
	if (app.want_text < 0) { pd->lua->pushNil(); return 1; }
	int f = app.want_text;
	app.want_text = -1;
	pd->lua->pushInt(f);
	pd->lua->pushString(f == F_HOST ? app.host : f == F_USER ? app.user : "");
	return 2;
}

// chaperone.setText(field, text or nil)
static int lua_set_text(lua_State *L)
{
	(void)L;
	int f = pd->lua->getArgInt(1);
	if (!pd->lua->argIsNil(2)) {
		const char *t = pd->lua->getArgString(2);
		if (f == F_HOST) snprintf(app.host, sizeof app.host, "%s", t);
		if (f == F_USER) snprintf(app.user, sizeof app.user, "%s", t);
		if (f == F_PASSWORD) snprintf(app.password, sizeof app.password, "%s", t);
		if (f < F_CONNECT) app.field = f + 1;
	}
	app.editing = false;
	crypto_wipe(app.draft, sizeof app.draft);
	return 0;
}

// chaperone.stir(): a key was pressed on the keyboard
static int lua_stir(lua_State *L)
{
	(void)L;
	stir();
	return 0;
}

#ifdef FRAME_DUMP
// chaperone.testPush(buttons): test builds only
static int lua_test_push(lua_State *L)
{
	(void)L;
	test_pushed |= (PDButtons)pd->lua->getArgInt(1);
	return 0;
}
#endif

static void setup(void)
{
	pd->display->setRefreshRate(20);
	say("--- start");
	pd->system->setPeripheralsEnabled(kAccelerometer);
	crypto_blake2b_init(&app.pool, 64);
	app.want_text = -1;
	const char *err;
	app.bold = pd->graphics->loadFont("/System/Fonts/Asheville-Sans-14-Bold.pft", &err);
	app.small = pd->graphics->loadFont("/System/Fonts/Roobert-11-Medium.pft", &err);
	app.ssh = pd->system->realloc(NULL, sizeof *app.ssh);
	app.pg = pd->system->realloc(NULL, sizeof *app.pg);
	if (!app.ssh || !app.pg) { broken("%s", "Out of memory."); return; }
	memset(app.ssh, 0, sizeof *app.ssh);
	pager_init(app.pg, NULL, NULL);
	pd->system->addMenuItem("set up again", on_menu_setup, NULL);

	char text[2048];
	int n = read_file("config.txt", text, sizeof text);
	const char *bad = n > 0 ? config_parse(&app.cfg, text, (size_t)n) : "missing";
	crypto_wipe(text, sizeof text);
	if (bad) {
		go_to_setup();
		prefill();
		return;
	}
	app.phase = DOWN;
	app.retry_at = now() + 300;   // a moment of accelerometer noise for the seed
	snprintf(app.message, sizeof app.message, "Starting…");
}

#ifdef _WINDLL
__declspec(dllexport)
#endif
int eventHandler(PlaydateAPI *playdate, PDSystemEvent event, uint32_t arg)
{
	(void)arg;
	const char *err;
	if (event == kEventInit) {
		pd = playdate;
		setup();
	} else if (event == kEventInitLua) {
		pd->lua->addFunction(lua_update, "chaperone.update", &err);
		pd->lua->addFunction(lua_wants_text, "chaperone.wantsText", &err);
		pd->lua->addFunction(lua_set_text, "chaperone.setText", &err);
		pd->lua->addFunction(lua_stir, "chaperone.stir", &err);
#ifdef FRAME_DUMP
		pd->lua->addFunction(lua_test_push, "chaperone.testPush", &err);
#endif
	} else if (event == kEventUnlock || event == kEventResume) {
		if (app.phase == DOWN) app.retry_at = now();
	} else if (event == kEventTerminate) {
		close_connection();
		crypto_wipe(app.password, sizeof app.password);
	}
	return 0;
}
