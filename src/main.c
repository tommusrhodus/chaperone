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
#define SILENCE_MS  40000   // events send a heartbeat every 15 s, so this means trouble
#define ACTIVE_FPS  20
#define IDLE_FPS    1       // after IDLE_MS with nothing pressed, on the list or a screen
#define IDLE_MS     10000
#define KEEPALIVE_MS 20000  // the SDK turns Wi-Fi off after 30 s idle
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
	uint64_t peek_turn;       // the turn it was on when opened (finished agents)
	pager_options opts;       // the menu on the screen, if any
	int  opts_serial;         // the screen they were read from
	int  pick;                // the highlighted option
	int  opt_top;             // first option shown
	float crank;
	char   suggest[PAGER_SUGGESTION];  // a finished agent's suggested reply, or ""
	size_t suggest_start;              // where its input box starts on the screen

	uint32_t last_input;      // the last press or turn of the crank
	bool     idle;            // running at IDLE_FPS

	int      note_serial;
	uint32_t note_until;

	LCDFont  *bold, *small, *tiny, *big, *mono, *fp;   // mono: agent text; fp: the fingerprint
	LCDBitmap *fp_line;       // one line of the fingerprint, drawn at 2x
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

// One line to the console. Builds with LOG_FILE defined also append it to
// log.txt in the data folder, which can be read on the Mac through pdutil
// datadisk: `make EXTRA_DEFS=-DLOG_FILE` for the device, or -DLOG_FILE in
// DYLIB_FLAGS for the Simulator. Never pass secrets here.
static void say(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	pd->system->logToConsole("chaperone: %s", line);
#ifdef LOG_FILE
	SDFile *f = pd->file->open("log.txt", kFileAppend);
	if (f) {
		char stamp[16];
		int n = snprintf(stamp, sizeof stamp, "%u ", (unsigned)now());
		pd->file->write(f, stamp, (unsigned)n);
		pd->file->write(f, line, (unsigned)strlen(line));
		pd->file->write(f, "\n", 1);
		pd->file->close(f);
	}
#endif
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
	default: {
		static char text[32];   // the number, since the SDK's header and docs disagree on some
		snprintf(text, sizeof text, "network error %d", (int)e);
		return text;
	}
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

static void ssh_watch(void *ctx, const uint8_t *data, size_t size)
{
	(void)ctx;
	pager_watch_data(app.pg, data, size);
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
	} else {
		sc.watch_input = PAGER_WATCH_REQUEST;   // a second hc connect, for events
		sc.on_watch = ssh_watch;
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
	if (app.pager_started) pager_tick(app.pg, now(), ssh_watching(app.ssh));

	// With events, Chaperone may send nothing for minutes, and the Playdate
	// turns Wi-Fi off after 30 s idle: an empty SSH message now and then.
	if (app.pager_started && ssh_watching(app.ssh) && (int32_t)(now() - app.last_keepalive) > KEEPALIVE_MS) {
		ssh_keepalive(app.ssh);
		app.last_keepalive = now();
	}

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
//
// Black ink on white paper, 8 px margins, a 26 px header and a 24 px footer.
// One solid black shape per screen marks what the buttons act on: the
// selected agent, the focused field, or a toast that just happened. Type is
// Roobert throughout: 11 Bold for names and titles, 11 Medium for reading,
// 10 Bold for small labels, 20 Medium for status headlines, and 11 Mono,
// drawn at twice its size, for the host key fingerprint. Icons are drawn
// here rather than loaded, so each comes in black or white.

#define MARGIN  8
#define HEAD_H  26
#define FOOT_Y  (H - 24)
#define KB_X    222     // the system keyboard covers x >= 222
#define PITCH   19      // line pitch for 11 pt Roobert

static LCDPattern gray50 = {
	0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};
#define GRAY ((LCDColor)(uintptr_t)gray50)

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

static uint32_t utf8_next(const char **p);

static bool has_glyph(LCDFont *f, uint32_t c)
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
	return has_glyph(app.mono, utf8_next(&q));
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
	if (f != app.mono) return pd->graphics->getTextWidth(f, s, cps, kUTF8Encoding, 0);
	int w = 0;
	while (cps > 0) {
		bool mono;
		size_t n = run_of(s, cps, &mono);
		w += pd->graphics->getTextWidth(mono ? app.mono : app.small, s, n, kUTF8Encoding, 0);
		s += byte_at(s, n);
		cps -= n;
	}
	return w;
}

static int width_of(LCDFont *f, const char *s)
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

static void draw_cps(LCDFont *f, const char *s, size_t cps, int x, int y, LCDColor c)
{
	ink(c);
	while (cps > 0) {
		bool mono = true;
		size_t n = f == app.mono ? run_of(s, cps, &mono) : cps;
		LCDFont *run = mono ? f : app.small;
		pd->graphics->setFont(run);
		pd->graphics->drawText(s, n, kUTF8Encoding, x, y);
		x += pd->graphics->getTextWidth(run, s, n, kUTF8Encoding, 0);
		s += byte_at(s, n);
		cps -= n;
	}
	pd->graphics->setDrawMode(kDrawModeCopy);
}

static void draw_text(LCDFont *f, const char *s, int x, int y, LCDColor c)
{
	draw_cps(f, s, codepoints(s), x, y, c);
}

// One line of text, cut with an ellipsis if it's too wide. Newlines become
// spaces. Returns the width drawn.
static int draw_line(LCDFont *f, const char *text, int x, int y, int width, LCDColor c)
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
	const char *ell = "…";
	size_t ell_cps = codepoints(ell);
	int dots = text_width(f, ell, ell_cps);
	size_t n = fit(f, s, cps, width - dots);
	draw_cps(f, s, n, x, y, c);
	draw_cps(f, ell, ell_cps, x + text_width(f, s, n), y, c);
	return text_width(f, s, n) + dots;
}

// Like draw_line, but keeps the end of the text and cuts the start, for a
// field that's being typed into. Returns the width drawn.
static int draw_line_end(LCDFont *f, const char *s, int x, int y, int width, LCDColor c)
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
		size_t k = fit(f, s, seg, w);
		if (k < seg && s[byte_at(s, k)] != ' ') {
			size_t space = 0;
			const char *p = s;
			for (size_t c = 0; c < k; c++) { if (*p == ' ') space = c; p += byte_at(p, 1); }
			if (space > 0) k = space;
		}
		if (k == 0 && seg > 0) k = 1;
		if (n == max) { *cut = true; break; }
		out[n].s = s;
		out[n].cps = k;
		n++;
		s += byte_at(s, k);
		if (k == seg && nl) s = nl + 1;
	}
	return n;
}

static int pitch_of(LCDFont *f)
{
	// The mono font's cell is trimmed to its ink: 1 px between lines.
	return f == app.big ? 26 : f == app.tiny ? 15 : f == app.mono ? pd->graphics->getFontHeight(f) + 1 : PITCH;
}

// Draws wrapped lines; align is kAlignTextLeft or kAlignTextCenter (x is
// then the centre). The last line gets an ellipsis if text was cut.
static int draw_para(LCDFont *f, const char *s, int x, int y, int w, int max, LCDColor c, PDTextAlignment align)
{
	span lines[12];
	bool cut;
	if (max > 12) max = 12;
	int n = wrap(f, s, w, lines, max, &cut);
	for (int i = 0; i < n; i++) {
		char buf[256];
		size_t b = byte_at(lines[i].s, lines[i].cps);
		if (b >= sizeof buf - 4) b = sizeof buf - 4;
		memcpy(buf, lines[i].s, b);
		buf[b] = 0;
		if (cut && i == n - 1) {
			size_t len = strlen(buf);
			while (len > 0 && buf[len - 1] == ' ') buf[--len] = 0;
			const char *ell = "…";
			int dots = width_of(f, ell);
			size_t k = fit(f, buf, codepoints(buf), w - dots);
			buf[byte_at(buf, k)] = 0;
			strcat(buf, ell);
		}
		int lx = align == kAlignTextCenter ? x - width_of(f, buf) / 2 : x;
		draw_text(f, buf, lx, y + i * pitch_of(f), c);
	}
	return n;
}

// ---------------------------------------------------------------- icons

static LCDColor other(LCDColor c) { return c == kColorWhite ? kColorBlack : kColorWhite; }

// 16 x 16: what an agent is waiting for.
static void icon_kind(const pager_item *it, int x, int y, LCDColor c)
{
	if (it->answered) {                                   // a tick
		pd->graphics->drawLine(x + 2, y + 8, x + 6, y + 12, 3, c);
		pd->graphics->drawLine(x + 6, y + 12, x + 14, y + 3, 3, c);
	} else if (it->finished) {                            // a speech bubble with "..."
		pd->graphics->fillRoundRect(x, y, 16, 13, 4, c);
		pd->graphics->fillTriangle(x + 3, y + 11, x + 9, y + 11, x + 3, y + 16, c);
		for (int i = 0; i < 3; i++) pd->graphics->fillRect(x + 3 + i * 4, y + 5, 2, 2, other(c));
	} else if (!strcmp(it->kind, "question")) {           // a speech bubble with "?"
		pd->graphics->fillRoundRect(x, y, 16, 13, 4, c);
		pd->graphics->fillTriangle(x + 3, y + 11, x + 9, y + 11, x + 3, y + 16, c);
		draw_text(app.tiny, "?", x + 5, y - 1, other(c));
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

// 40 x 40 status icons, centred on cx.
static void icon_alert(int cx, int y, LCDColor c)
{
	pd->graphics->fillTriangle(cx, y, cx + 22, y + 38, cx - 22, y + 38, c);
	pd->graphics->fillRect(cx - 2, y + 12, 5, 14, other(c));
	pd->graphics->fillRect(cx - 2, y + 29, 5, 5, other(c));
}

static void icon_wifi(int cx, int y, bool off, LCDColor c)
{
	for (int r = 0; r < 3; r++) {
		int rad = 14 + r * 10;
		pd->graphics->drawEllipse(cx - rad, y + 42 - rad, rad * 2, rad * 2, 5, -45, 45, c);
	}
	pd->graphics->fillEllipse(cx - 5, y + 34, 10, 10, 0, 360, c);
	if (off) {
		pd->graphics->drawLine(cx - 22, y + 4, cx + 22, y + 44, 9, other(c));
		pd->graphics->drawLine(cx - 22, y + 4, cx + 22, y + 44, 4, c);
	}
}

static void icon_mug(int cx, int y, LCDColor c)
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

// Eight dots chasing round: something is in progress.
static void spinner(int cx, int cy, int r)
{
	static const int8_t ring[8][2] = { {0,-10},{7,-7},{10,0},{7,7},{0,10},{-7,7},{-10,0},{-7,-7} };
	int head = (int)(now() / 110) % 8;
	static const uint8_t size[8] = { 10, 9, 8, 7, 6, 5, 4, 4 };
	for (int i = 0; i < 8; i++) {
		int d = size[(head - i + 8) % 8];
		int x = cx + ring[i][0] * r / 10, y = cy + ring[i][1] * r / 10;
		pd->graphics->fillEllipse(x - d / 2, y - d / 2, d, d, 0, 360, kColorBlack);
	}
}

// Small d-pad and crank marks for the footer, 9 px tall.
static int key_mark(char key, int x, int y, LCDColor c)
{
	switch (key) {
	case 'A': draw_text(app.bold, "Ⓐ", x, y - 1, c); return width_of(app.bold, "Ⓐ");
	case 'B': draw_text(app.bold, "Ⓑ", x, y - 1, c); return width_of(app.bold, "Ⓑ");
	case 'R': pd->graphics->fillTriangle(x, y + 2, x + 8, y + 8, x, y + 14, c); return 9;
	case 'L': pd->graphics->fillTriangle(x + 8, y + 2, x, y + 8, x + 8, y + 14, c); return 9;
	case 'V':
		pd->graphics->fillTriangle(x + 5, y, x + 10, y + 6, x, y + 6, c);
		pd->graphics->fillTriangle(x, y + 9, x + 10, y + 9, x + 5, y + 15, c);
		return 11;
	case 'C':   // the crank: a turning arrow
		pd->graphics->drawEllipse(x, y + 2, 14, 14, 2, 60, 360, c);
		pd->graphics->fillTriangle(x + 7, y - 1, x + 14, y + 3, x + 7, y + 7, c);
		return 15;
	}
	return 0;
}

// ---------------------------------------------------------------- chrome

// Title on the left; on the right, an optional label and a black pill.
static void draw_header(const char *title, const char *label, const char *pill)
{
	int right = W - MARGIN;
	if (pill && pill[0]) {
		int w = width_of(app.tiny, pill) + 12;
		pd->graphics->fillRoundRect(right - w, 5, w, 16, 8, kColorBlack);
		draw_text(app.tiny, pill, right - w + 6, 5, kColorWhite);
		right -= w + 6;
	}
	int lw = 0;
	if (label && label[0]) {
		lw = width_of(app.tiny, label);
		if (lw > 150) lw = 150;
		draw_line(app.tiny, label, right - lw, 6, lw, kColorBlack);
		lw += 10;
	}
	draw_line(app.bold, title, MARGIN, 3, right - lw - MARGIN, kColorBlack);
	pd->graphics->fillRect(0, HEAD_H - 2, W, 2, kColorBlack);
}

typedef struct { char key; const char *label; } hint;

// True while the pager's latest note should show (3 s after it changes).
static bool note_showing(void)
{
	if (app.pg->note_serial != app.note_serial) {
		app.note_serial = app.pg->note_serial;
		app.note_until = now() + NOTE_MS;
	}
	return app.pg->note[0] && (int32_t)(app.note_until - now()) > 0;
}

// The button legend, or for a moment after something happens, a toast.
static void draw_footer(const hint *hints, int n)
{
	if (note_showing()) {
		const char *t = app.pg->note;
		pd->graphics->fillRect(0, FOOT_Y, W, H - FOOT_Y, kColorBlack);
		bool bad = !strncmp(t, "Not sent", 8) || !strncmp(t, "Couldn't", 8) || !strncmp(t, "Too many", 8) ||
		           !strncmp(t, "A reply", 7);
		int x = MARGIN;
		if (bad) {
			pd->graphics->fillTriangle(x + 7, FOOT_Y + 4, x + 15, FOOT_Y + 19, x - 1, FOOT_Y + 19, kColorWhite);
			pd->graphics->fillRect(x + 6, FOOT_Y + 9, 3, 5, kColorBlack);
			pd->graphics->fillRect(x + 6, FOOT_Y + 15, 3, 2, kColorBlack);
		} else if (!strncmp(t, "Denying", 7) || !strncmp(t, "Saying no", 9)) {
			pd->graphics->drawLine(x + 2, FOOT_Y + 6, x + 12, FOOT_Y + 16, 3, kColorWhite);
			pd->graphics->drawLine(x + 12, FOOT_Y + 6, x + 2, FOOT_Y + 16, 3, kColorWhite);
		} else {
			pd->graphics->drawLine(x + 1, FOOT_Y + 11, x + 5, FOOT_Y + 15, 3, kColorWhite);
			pd->graphics->drawLine(x + 5, FOOT_Y + 15, x + 13, FOOT_Y + 6, 3, kColorWhite);
		}
		draw_line(app.bold, t, x + 22, FOOT_Y + 2, W - x - 22 - MARGIN, kColorWhite);
		return;
	}
	if (n == 0) return;
	pd->graphics->drawLine(0, FOOT_Y, W, FOOT_Y, 1, kColorBlack);
	int x = MARGIN;
	for (int i = 0; i < n; i++) {
		x += key_mark(hints[i].key, x, FOOT_Y + 4, kColorBlack) + 4;
		x += draw_line(app.small, hints[i].label, x, FOOT_Y + 2, W - MARGIN - x, kColorBlack) + 14;
	}
}

// ---------------------------------------------------------------- status

// A screen with no list: an icon (or a spinner), a headline and a detail,
// centred in the space under the header, with room for `extra` below.
// Returns the y just under the detail.
static int draw_status(int icon, const char *headline, const char *detail, int extra)
{
	span lines[3];
	bool cut;
	int cx = W / 2;
	int n1 = wrap(app.big, headline, W - 48, lines, 2, &cut);
	int n2 = detail && detail[0] ? wrap(app.small, detail, W - 72, lines, 3, &cut) : 0;
	int total = 46 + 12 + n1 * 26 + (n2 ? 4 + n2 * PITCH : 0) + extra - 6;
	int y = HEAD_H + (H - HEAD_H - total) / 2;
	switch (icon) {
	case 's': spinner(cx, y + 22, 20); break;
	case '!': icon_alert(cx, y + 4, kColorBlack); break;
	case 'w': icon_wifi(cx, y, false, kColorBlack); break;
	case 'o': icon_wifi(cx, y, true, kColorBlack); break;
	}
	y += 46 + 12;
	draw_para(app.big, headline, cx, y, W - 48, 2, kColorBlack, kAlignTextCenter);
	y += n1 * 26;
	if (n2) {
		draw_para(app.small, detail, cx, y + 4, W - 72, 3, kColorBlack, kAlignTextCenter);
		y += 4 + n2 * PITCH;
	}
	return y;
}

// ---------------------------------------------------------------- the list

static int find_item(const char *address)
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

static const char *item_name(const pager_item *it)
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

static bool is_question(const pager_item *it) { return !strcmp(it->kind, "question"); }

#define MONO_ASCENT 15   // px from the mono font's cell top to its baseline

// An agent's own words are set in the mono font; Chaperone's are not.
static LCDFont *detail_font(const pager_item *it)
{
	return !it->answered && it->msg[0] ? app.mono : app.small;
}

#define LIST_Y      (HEAD_H + 2)
#define LIST_BOTTOM (FOOT_Y - 1)
#define ROW_H       46
#define TEXT_X      34
#define DETAIL_W    (W - 22 - TEXT_X)   // fits beside the scroll bar too

static int expanded_lines(const pager_item *it)
{
	span lines[3];
	bool cut;
	return wrap(detail_font(it), item_detail(it), DETAIL_W, lines, 3, &cut);
}

static int sel_height;   // the selected row's height, worked out once a frame in draw_list

static int row_height(int i, int sel)
{
	return i == sel ? sel_height : ROW_H;
}

static void draw_row(int i, int y, bool selected, int right)
{
	pager_item *it = &app.pg->items[i];
	bool solid = selected && !it->answered;   // answered: Ⓐ and Ⓑ do nothing, so an outline
	LCDColor c = solid ? kColorWhite : kColorBlack;
	int h = ROW_H;
	if (selected) {
		h = sel_height;
		if (solid) pd->graphics->fillRoundRect(4, y, right - 4, h - 2, 6, kColorBlack);
		else pd->graphics->drawRoundRect(4, y, right - 4, h - 2, 6, 2, kColorBlack);
	}
	int t = selected ? 5 : 3;     // the card's top padding
	icon_kind(it, 12, y + t + 3, c);

	int aw = width_of(app.tiny, it->address), tr = right - 10;
	draw_text(app.tiny, it->address, tr - aw, y + t + 3, c);
	draw_line(it->answered && !selected ? app.small : app.bold, item_name(it), TEXT_X, y + t, tr - aw - 10 - TEXT_X, c);

	// Roobert's baseline is 17 px down its cell; put the mono font's there too.
	LCDFont *df = detail_font(it);
	int dy = y + t + 20 + (df == app.mono ? 17 - MONO_ASCENT : 0);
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
		draw_text(app.big, "Nobody's waiting", (W - width_of(app.big, "Nobody's waiting")) / 2, 112, kColorBlack);
		char detail[96];
		if (p->agents == 0) snprintf(detail, sizeof detail, "No agents are running on the Mac right now.");
		else snprintf(detail, sizeof detail, "Watching %d agent%s. Any that need an answer show up here.",
		              p->agents, p->agents == 1 ? "" : "s");
		draw_para(app.small, detail, W / 2, 146, W - 96, 2, kColorBlack, kAlignTextCenter);
		draw_footer(NULL, 0);
		return;
	}

	int sel = find_item(app.selected);
	if (sel < 0) {
		sel = 0;
		snprintf(app.selected, sizeof app.selected, "%s", p->items[0].address);
	}
	// Scroll so the selected row, which is taller, fits; then fill the space below.
	sel_height = 28 + pitch_of(detail_font(&p->items[sel])) * expanded_lines(&p->items[sel]) + 7;
	int area = LIST_BOTTOM - LIST_Y;
	if (app.top > sel) app.top = sel;
	for (;;) {
		int used = 0;
		for (int i = app.top; i <= sel; i++) used += row_height(i, sel);
		if (used <= area || app.top == sel) break;
		app.top++;
	}
	while (app.top > 0) {
		int used = 0;
		for (int i = app.top - 1; i < p->count; i++) used += row_height(i, sel);
		if (used > area) break;
		app.top--;
	}

	int total = 0;
	for (int i = 0; i < p->count; i++) total += row_height(i, sel);
	bool scrolls = total > area;

	pd->graphics->setClipRect(0, LIST_Y, W, area);
	int y = LIST_Y + 2;
	for (int i = app.top; i < p->count && y < LIST_BOTTOM; i++) {
		draw_row(i, y, i == sel, scrolls ? W - 12 : W - 4);
		y += row_height(i, sel);
	}
	pd->graphics->clearClipRect();

	if (scrolls) {   // more than fits: a slim scroll bar
		int track = area - 8, thumb = track * 3 / (p->count + 2);
		if (thumb < 12) thumb = 12;
		int ty = LIST_Y + 4 + (track - thumb) * sel / (p->count > 1 ? p->count - 1 : 1);
		pd->graphics->fillRect(W - 4, LIST_Y + 4, 2, track, GRAY);
		pd->graphics->fillRoundRect(W - 5, ty, 4, thumb, 2, kColorBlack);
	}

	pager_item *it = &p->items[sel];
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

// ---------------------------------------------------------------- the peek view

// The screen text, tidied for these fonts: trailing blanks go, box borders
// become ruled lines or a bar on the left, and the symbols agents use (but
// the fonts lack) become plain ones.
enum { PL_TEXT, PL_RULE, PL_BOXED };
#define PEEK_MAX 900
static char peek_text[PAGER_SCREEN_SIZE];
static struct { const char *s; size_t cps; uint8_t kind; } plines[PEEK_MAX];
static int peek_count, peek_built = -1;
static size_t peek_built_len;

static uint32_t utf8_next(const char **p)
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

// The first len bytes of the screen (all of it, or what's above a menu).
static void build_peek(size_t len)
{
	pager *p = app.pg;
	int width = W - 2 * MARGIN - 10;
	char *out = peek_text, *end = peek_text + sizeof peek_text - 8;
	peek_count = 0;
	const char *s = p->screen, *limit = p->screen + len;
	while (s < limit && *s && peek_count < PEEK_MAX) {
		const char *nl = memchr(s, '\n', (size_t)(limit - s));
		const char *stop = nl ? nl : limit;

		// What's on this line?
		bool text = false, boxed = false, horiz = false, vbar = false;
		for (const char *q = s; q < stop; ) {
			uint32_t c = utf8_next(&q);
			if (c == ' ' || c == '\t' || c == '\r') continue;
			if (is_box(c)) { if (is_vbar(c)) vbar = true; else horiz = true; continue; }
			text = true;
		}
		if (!text) {
			plines[peek_count].s = out;
			plines[peek_count].cps = 0;
			plines[peek_count].kind = horiz ? PL_RULE : vbar ? PL_BOXED : PL_TEXT;
			peek_count++;
			s = nl ? nl + 1 : stop;
			continue;
		}

		// Drop a box's side borders.
		const char *a = s, *b = stop;
		while (a < b && (*a == ' ' || *a == '\t')) a++;
		{
			const char *q = a;
			if (is_vbar(utf8_next(&q))) { boxed = true; a = q; if (a < b && *a == ' ') a++; }
		}
		while (b > a && (b[-1] == ' ' || b[-1] == '\t' || b[-1] == '\r')) b--;
		if (boxed && b - a >= 3 && ((unsigned char)b[-3] & 0xF0) == 0xE0) {
			const char *q = b - 3;
			if (is_vbar(utf8_next(&q))) b -= 3;
		}
		while (b > a && (b[-1] == ' ' || b[-1] == '\t')) b--;

		// Copy, swapping symbols.
		char *line = out;
		for (const char *q = a; q < b && out < end; ) {
			const char *from = q;
			uint32_t c = utf8_next(&q);
			// Symbols the mono font lacks become plain ones.
			const char *sub = c == '\t' ? " " : c < 0x80 || (c != 0xA0 && has_glyph(app.mono, c)) ? NULL : plain(c);
			if (sub) { size_t l = strlen(sub); if (out + l < end) { memcpy(out, sub, l); out += l; } }
			else { size_t l = (size_t)(q - from); if (out + l < end) { memcpy(out, from, l); out += l; } }
		}
		*out++ = 0;

		// Wrap it.
		size_t left = codepoints(line);
		const char *at = line;
		int w = boxed ? width - 10 : width;
		while (left > 0 && peek_count < PEEK_MAX) {
			size_t n = fit(app.mono, at, left, w), take = n;
			if (n < left && at[byte_at(at, n)] != ' ') {   // break at the last space, if there is one
				size_t space = 0;
				const char *q = at;
				for (size_t c = 0; c < n; c++) { if (*q == ' ' && c > 0) space = c; q += byte_at(q, 1); }
				if (space > 0) n = take = space;
			}
			if (n == 0) n = take = 1;
			plines[peek_count].s = at;
			plines[peek_count].cps = n;
			plines[peek_count].kind = boxed ? PL_BOXED : PL_TEXT;
			peek_count++;
			at += byte_at(at, take);
			left -= take;
			if (left > 0 && *at == ' ') { at++; left--; }
		}
		s = nl ? nl + 1 : stop;
	}
	while (peek_count > 0 && plines[peek_count - 1].kind == PL_TEXT && plines[peek_count - 1].cps == 0) peek_count--;
	peek_built = p->screen_serial;
	peek_built_len = len;
}

// The built screen lines from app.peek_top, white on a black panel between
// the header and bottom, with a scroll bar when they don't all fit.
static void draw_screen_lines(int bottom)
{
	int pitch = pitch_of(app.mono);
	pd->graphics->fillRect(0, HEAD_H - 2, W, bottom - (HEAD_H - 2), kColorBlack);   // from the header's rule
	int top_y = HEAD_H + 3, shown = (bottom - 2 - top_y) / pitch;
	if (shown < 1) shown = 1;
	int max_top = peek_count > shown ? peek_count - shown : 0;
	if (app.peek_top < 0 || app.peek_top > max_top) app.peek_top = max_top;

	for (int i = 0; i < shown && app.peek_top + i < peek_count; i++) {
		int k = app.peek_top + i, y = top_y + i * pitch;
		if (plines[k].kind == PL_RULE) {
			pd->graphics->drawLine(MARGIN, y + pitch / 2, W - MARGIN - 10, y + pitch / 2, 1, kColorWhite);
		} else if (plines[k].kind == PL_BOXED) {
			pd->graphics->fillRect(MARGIN, y, 2, pitch, kColorWhite);
			draw_cps(app.mono, plines[k].s, plines[k].cps, MARGIN + 10, y, kColorWhite);
		} else {
			draw_cps(app.mono, plines[k].s, plines[k].cps, MARGIN, y, kColorWhite);
		}
	}

	if (peek_count > shown) {
		int track = bottom - LIST_Y - 8, thumb = track * shown / peek_count;
		if (thumb < 12) thumb = 12;
		int ty = LIST_Y + 4 + (max_top ? (track - thumb) * app.peek_top / max_top : 0);
		pd->graphics->fillRect(W - 4, LIST_Y + 4, 2, track, GRAY);
		pd->graphics->fillRoundRect(W - 5, ty, 4, thumb, 2, kColorWhite);
	}
}

// Once a new screen arrives: the menu on it, for an agent that's blocked,
// or the suggested reply in its input box, for one that finished.
static void refresh_options(const pager_item *it)
{
	pager *p = app.pg;
	if (p->screen_serial == app.peek_serial || app.opts_serial == p->screen_serial) return;
	app.opts_serial = p->screen_serial;
	if (!it || it->finished || !pager_find_options(p->screen, &app.opts)) memset(&app.opts, 0, sizeof app.opts);
	if (!it || !it->finished || !pager_find_suggestion(p->screen, app.suggest, sizeof app.suggest, &app.suggest_start))
		app.suggest[0] = 0;
	app.pick = app.opts.cursor;
	app.opt_top = 0;
}

static bool menu_showing(const pager_item *it)
{
	return it && !it->finished && !it->answered && app.opts.count >= 2 &&
	       app.pg->screen_serial != app.peek_serial && app.opts_serial == app.pg->screen_serial;
}

static bool suggestion_showing(const pager_item *it)
{
	return it && it->finished && !it->answered && app.suggest[0] &&
	       app.pg->screen_serial != app.peek_serial && app.opts_serial == app.pg->screen_serial;
}

#define OPT_H     22
#define OPT_SHOWN 5

// A blocked agent's menu: the question above, the options below.
static void draw_menu(const pager_item *it)
{
	int n = app.opts.count, shown = n < OPT_SHOWN ? n : OPT_SHOWN;
	if (app.opt_top > app.pick) app.opt_top = app.pick;
	if (app.pick >= app.opt_top + shown) app.opt_top = app.pick - shown + 1;
	int oy = LIST_BOTTOM - shown * OPT_H, right = n > shown ? W - 12 : W - 4;

	draw_screen_lines(oy - 3);
	for (int i = 0; i < shown; i++) {
		int k = app.opt_top + i, y = oy + i * OPT_H;
		bool on = k == app.pick;
		LCDColor c = on ? kColorWhite : kColorBlack;
		if (on) pd->graphics->fillRoundRect(4, y + 1, right - 4, OPT_H - 2, 6, kColorBlack);
		char num[12];
		snprintf(num, sizeof num, "%d", k + 1);
		draw_text(app.tiny, num, 22 - width_of(app.tiny, num), y + 4, c);
		draw_line(on ? app.bold : app.small, app.opts.label[k], 30, y + 2, right - 30 - 8, c);
	}
	if (n > shown) {
		int track = shown * OPT_H - 6, thumb = track * shown / n;
		int ty = oy + 3 + (track - thumb) * app.opt_top / (n - shown);
		pd->graphics->fillRect(W - 4, oy + 3, 2, track, GRAY);
		pd->graphics->fillRoundRect(W - 5, ty, 4, thumb, 2, kColorBlack);
	}
	hint h[] = { {'A', "Choose"}, {'B', is_question(it) ? "Dismiss" : "Deny"}, {'V', "Move"}, {'L', "Back"} };
	draw_footer(h, 4);
}

// A finished agent's suggested reply, drawn like a highlighted option
// under its screen, in place of its input box. ▶ sends it.
static void draw_suggestion(void)
{
	int oy = LIST_BOTTOM - OPT_H, right = W - 4;
	draw_screen_lines(oy - 3);
	pd->graphics->fillRoundRect(4, oy + 1, right - 4, OPT_H - 2, 6, kColorBlack);
	key_mark('R', 13, oy + 3, kColorWhite);
	draw_line(app.bold, app.suggest, 30, oy + 2, right - 30 - 8, kColorWhite);
	hint h[] = { {'R', "Send"}, {'A', "Yes"}, {'B', "No"}, {'L', "Back"}, {'C', "Scroll"} };
	draw_footer(h, 5);
}

static void draw_peek(void)
{
	pager *p = app.pg;
	int sel = find_item(app.peek_of);
	pager_item *it = sel >= 0 ? &p->items[sel] : NULL;
	const char *name = it ? item_name(it) : app.peek_of;
	draw_header(name, NULL, !it ? "moved on" : it->answered ? "answered" : it->finished ? "finished" : "waiting");

	hint back[] = { {'L', "Back"} };
	if (p->screen_serial == app.peek_serial) {
		peek_built = -1;   // serials restart after a reconnect, so don't trust the old layout
		spinner(W / 2, 100, 14);
		draw_text(app.small, "Reading the screen…", (W - width_of(app.small, "Reading the screen…")) / 2, 128, kColorBlack);
		draw_footer(back, 1);
		return;
	}
	refresh_options(it);
	bool menu = menu_showing(it), suggest = suggestion_showing(it);
	size_t len = menu ? app.opts.start : suggest ? app.suggest_start : strlen(p->screen);
	if (peek_built != p->screen_serial || peek_built_len != len) build_peek(len);
	if (menu) { draw_menu(it); return; }
	if (suggest) { draw_suggestion(); return; }

	draw_screen_lines(FOOT_Y);   // down to the footer's rule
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

// ---------------------------------------------------------------- setup

#define FORM_W   (KB_X - 2 * MARGIN)
#define FIELD_Y(i) (32 + (i) * 46)
#define BUTTON_Y   (FIELD_Y(F_CONNECT) + 2)

#ifdef DEMO
static bool demo_steady_caret;   // so frame dumps always catch the caret
#endif

static bool caret_on(void)
{
#ifdef DEMO
	if (demo_steady_caret) return true;
#endif
	return (now() / 500) % 2 == 0;
}

static void draw_dots(int n, int x, int y, LCDColor c)
{
	int max = (FORM_W - 24) / 10;
	if (n > max) n = max;
	for (int i = 0; i < n; i++) pd->graphics->fillEllipse(x + i * 10, y, 7, 7, 0, 360, c);
}

// First-time setup: three fields and a button, all left of x = 222 so the
// keyboard, which slides in from the right, never covers them.
static void draw_setup(void)
{
	draw_header("Chaperone", app.keyboard ? NULL : "Set up", NULL);
	static const char *labels[] = { "Mac address", "User name on the Mac", "Mac password" };
	const char *values[] = { app.host, app.user, app.password };

	for (int i = 0; i < F_CONNECT; i++) {
		int y = FIELD_Y(i), by = y + 15;
		bool editing = app.editing && app.edit_field == i;
		bool focused = !app.editing && app.field == i;
		const char *v = editing ? app.draft : values[i];
		draw_text(app.tiny, labels[i], MARGIN, y, kColorBlack);
		LCDColor c = focused ? kColorWhite : kColorBlack;
		if (focused) pd->graphics->fillRoundRect(MARGIN, by, FORM_W, 26, 4, kColorBlack);
		else pd->graphics->drawRoundRect(MARGIN, by, FORM_W, 26, 4, editing ? 2 : 1, kColorBlack);

		int tx = MARGIN + 8, end = tx;
		if (i == F_PASSWORD && v[0]) {
			int n = (int)strlen(v);
			draw_dots(n, tx, by + 10, c);
			end = tx + (n > (FORM_W - 24) / 10 ? (FORM_W - 24) / 10 : n) * 10;
		} else if (v[0]) {
			end = tx + (editing ? draw_line_end(app.small, v, tx, by + 3, FORM_W - 22, c)
			                    : draw_line(app.small, v, tx, by + 3, FORM_W - 16, c));
		} else if (focused) {
			draw_text(app.small, "Press Ⓐ to type", tx, by + 3, kColorWhite);
		}
		if (editing && caret_on()) pd->graphics->fillRect(end + 1, by + 4, 2, 18, kColorBlack);
	}

	bool on = !app.editing && app.field == F_CONNECT;
	if (on) pd->graphics->fillRoundRect(MARGIN, BUTTON_Y, FORM_W, 28, 14, kColorBlack);
	else pd->graphics->drawRoundRect(MARGIN, BUTTON_Y, FORM_W, 28, 14, 2, kColorBlack);
	draw_text(app.bold, "Connect", MARGIN + (FORM_W - width_of(app.bold, "Connect")) / 2, BUTTON_Y + 4,
	          on ? kColorWhite : kColorBlack);

	if (app.keyboard || app.editing) {   // a short reminder under the form; the help is behind the keyboard
		static const char *short_hints[] = {
			"Like 192.168.1.20",
			"Find it with whoami",
			"Used once, never saved",
		};
		int f = app.editing ? app.edit_field : app.field;
		if (f < F_CONNECT) draw_para(app.small, short_hints[f], MARGIN, BUTTON_Y + 36, FORM_W, 1, kColorBlack, kAlignTextLeft);
		return;
	}

	static const char *hints[] = {
		"Your Mac's IP address, from System Settings > Wi-Fi > Details.\n\nTurn on Remote Login in General > Sharing.",
		"Your short user name on the Mac.\n\nTo check, run whoami in Terminal.",
		"Used once, to add this Playdate's own key to the Mac.\n\nIt isn't saved here.",
		"Next you'll check the Mac's fingerprint.\n\nYour password is sent only after that.",
	};
	int px = KB_X + 6, pw = W - MARGIN - px;
	if (app.form_error[0]) {
		int ey = FIELD_Y(0);
		pd->graphics->fillRoundRect(px, ey, pw, BUTTON_Y + 28 - ey, 6, kColorBlack);
		pd->graphics->fillTriangle(px + 19, ey + 8, px + 30, ey + 27, px + 8, ey + 27, kColorWhite);
		pd->graphics->fillRect(px + 18, ey + 14, 3, 7, kColorBlack);
		pd->graphics->fillRect(px + 18, ey + 23, 3, 2, kColorBlack);
		draw_para(app.bold, app.form_error, px + 10, ey + 36, pw - 20, 6, kColorWhite, kAlignTextLeft);
	} else {
		pd->graphics->fillRect(KB_X - 1, FIELD_Y(0), 2, BUTTON_Y + 28 - FIELD_Y(0), GRAY);
		draw_para(app.small, hints[app.field], px + 4, FIELD_Y(0) - 2, pw - 4, 9, kColorBlack, kAlignTextLeft);
	}
	hint edit[] = { {'A', "Edit"}, {'V', "Move"} }, go[] = { {'A', "Connect"}, {'V', "Move"} };
	draw_footer(app.field == F_CONNECT ? go : edit, 2);
}

// ---------------------------------------------------------------- fingerprint

// The host key check. The fingerprint is drawn in a monospaced face at
// twice its size, so I, l and 1, and O and 0, can't be mistaken.
static void draw_big_mono(const char *s, size_t cps, int x, int y)
{
	if (!app.fp_line) app.fp_line = pd->graphics->newBitmap(8 * 24, 16, kColorClear);
	if (!app.fp_line) { draw_cps(app.fp, s, cps, x, y, kColorBlack); return; }
	pd->graphics->clearBitmap(app.fp_line, kColorClear);
	pd->graphics->pushContext(app.fp_line);
	draw_cps(app.fp, s, cps, 0, 0, kColorBlack);
	pd->graphics->popContext();
	pd->graphics->drawScaledBitmap(app.fp_line, x, y, 2.0f, 2.0f);
}

static void draw_fingerprint(void)
{
	char fp[52];
	ssh_fingerprint(app.ssh, fp);
	draw_header("Is this your Mac?", app.cfg.host, NULL);

	int bx = MARGIN, by = 32, bw = W - 2 * MARGIN, bh = 80;
	pd->graphics->drawRoundRect(bx, by, bw, bh, 6, 2, kColorBlack);
	pd->graphics->fillRect(bx + 12, by - 2, width_of(app.tiny, "SHA256:") + 8, 4, kColorWhite);
	draw_text(app.tiny, "SHA256:", bx + 16, by - 7, kColorBlack);
	const char *hash = fp + 7;      // after "SHA256:"
	size_t n = codepoints(hash), first = (n + 1) / 2;
	int lx = bx + (bw - (int)first * 16) / 2;
	draw_big_mono(hash, first, lx, by + 12);
	draw_big_mono(hash + byte_at(hash, first), n - first, lx, by + 42);

	draw_text(app.small, "On the Mac, run this in Terminal and compare:", MARGIN, 118, kColorBlack);
	draw_text(app.fp, "ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub", MARGIN, 140, kColorBlack);
	draw_para(app.bold, "Your password is sent only if you press Ⓐ. If anything differs, press Ⓑ.",
	          MARGIN, 164, W - 2 * MARGIN, 2, kColorBlack, kAlignTextLeft);
	hint h[] = { {'A', "It matches, send password"}, {'B', "Cancel"} };
	draw_footer(h, 2);
}

// ---------------------------------------------------------------- screens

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

	static const char *why_net = "Chaperone needs it to reach your Mac.";
	if (app.phase == BROKEN) {
		draw_header("Chaperone", "Stopped", NULL);
		draw_status('!', "Chaperone stopped", app.message, 0);
		return;
	}
	if (app.pairing) {
		draw_header("Chaperone", "Setting up", NULL);
		if (app.phase == RUNNING && app.ssh->state >= SSH_AUTH)
			draw_status('s', "Adding this Playdate's key…", "Logging in with your password, once.", 0);
		else if (app.phase == ASKING)
			draw_status('w', app.message, why_net, 0);
		else
			draw_status('s', app.message, NULL, 0);
		return;
	}
	const char *nl = strchr(app.message, '\n');
	if (app.phase == DOWN && nl) {   // disconnect(): the reason, then a retry
		char why[200];
		snprintf(why, sizeof why, "%.*s", (int)(nl - app.message), app.message);
		draw_header("Chaperone", "Offline", NULL);
		int by = draw_status('o', "Not connected", why, 34) + 12;
		int left = (int)(app.retry_at - now());
		if (left < 0) left = 0;
		if (left > RETRY_MS) left = RETRY_MS;
		int bw = 120, bx = (W - bw) / 2;
		pd->graphics->drawRoundRect(bx, by, bw, 8, 4, 1, kColorBlack);
		pd->graphics->fillRoundRect(bx, by, bw - bw * left / RETRY_MS, 8, 4, kColorBlack);
		char again[40];
		snprintf(again, sizeof again, "Trying again in %d s", (left + 999) / 1000);
		draw_text(app.tiny, again, (W - width_of(app.tiny, again)) / 2, by + 12, kColorBlack);
		return;
	}
	draw_header("Chaperone", app.phase == ASKING ? "Permission" : "Connecting", NULL);
	if (app.phase == ASKING) draw_status('w', app.message, why_net, 0);
	else draw_status('s', app.message, NULL, 0);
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

// Shows the agent at sel and asks for its screen.
static void open_peek(int sel)
{
	pager *p = app.pg;
	snprintf(app.peek_of, sizeof app.peek_of, "%s", p->items[sel].address);
	app.peek_serial = p->screen_serial;
	app.peek_turn = p->items[sel].turn;
	app.peek_top = -1;   // start at the bottom, where the question is
	app.opts_serial = -1;
	app.crank = 0;
	app.peek = true;
	pager_read_screen(p, sel);
}

static void input(void)
{
	PDButtons held, pushed, released;
	pd->system->getButtonState(&held, &pushed, &released);
#ifdef FRAME_DUMP
	pushed |= test_pushed;
	test_pushed = 0;
#endif
	float crank = pd->system->getCrankChange();
	if (held || pushed || released || crank != 0) app.last_input = now();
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
		pager_item *it = sel >= 0 ? &p->items[sel] : NULL;
		if (pushed & kButtonLeft) { app.peek = false; return; }
		// A finished agent that has replied again: read the new reply first.
		if (it && it->finished && !it->answered && it->turn != app.peek_turn) { open_peek(sel); return; }
		bool loaded = p->screen_serial != app.peek_serial;
		if (loaded) refresh_options(it);
		bool menu = menu_showing(it);
		app.crank += crank;
		while (app.crank > 20) { app.peek_top++; app.crank -= 20; }
		while (app.crank < -20) { app.peek_top--; app.crank += 20; }
		if (app.peek_top < 0) app.peek_top = 0;   // draw_peek clamps the bottom
		if (menu) {
			if ((pushed & kButtonDown) && app.pick < app.opts.count - 1) app.pick++;
			if ((pushed & kButtonUp) && app.pick > 0) app.pick--;
		} else {
			if (pushed & kButtonDown) app.peek_top += 3;
			if (pushed & kButtonUp) app.peek_top = app.peek_top > 3 ? app.peek_top - 3 : 0;
		}
		if (!it || it->answered || !loaded) return;   // read it before answering
		if ((pushed & kButtonRight) && suggestion_showing(it)) {
			pager_accept(p, sel, app.suggest);
			app.peek = false;
		} else if (pushed & kButtonA) {
			if (menu) pager_pick(p, sel, app.opts.cursor, app.pick, app.opts.label[app.pick]);
			else if (it->finished) pager_reply(p, sel, "yes");
			else pager_answer(p, sel, true);
			app.peek = false;
		} else if (pushed & kButtonB) {
			if (it->finished) pager_reply(p, sel, "no");
			else pager_answer(p, sel, false);
			app.peek = false;
		}
		return;
	}

	if (p->count == 0) return;
	int sel = find_item(app.selected);
	if (sel < 0) sel = 0;
	if ((pushed & kButtonDown) && sel < p->count - 1) sel++;
	if ((pushed & kButtonUp) && sel > 0) sel--;
	snprintf(app.selected, sizeof app.selected, "%s", p->items[sel].address);
	pager_item *it = &p->items[sel];
	if (pushed & kButtonRight) open_peek(sel);
	else if (it->answered) return;
	else if (pushed & kButtonA) {
		// A menu or a reply needs reading first; a permission is approved here.
		if (it->finished || is_question(it)) open_peek(sel);
		else pager_answer(p, sel, true);
	} else if ((pushed & kButtonB) && !it->finished) {
		pager_answer(p, sel, false);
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

#ifdef FRAME_DUMP
// Test builds only: saves the screen as a PBM in the data folder.
static void dump_frame(const char *name)
{
	static uint8_t pbm[16 + 50 * H];
	int n = snprintf((char *)pbm, 16, "P4\n%d %d\n", W, H);
	const uint8_t *frame = pd->graphics->getFrame();
	for (int y = 0; y < H; y++)
		for (int x = 0; x < 50; x++) pbm[n + y * 50 + x] = (uint8_t)~frame[y * LCD_ROWSIZE + x];
	write_file(name, pbm, n + 50 * H);
}
#endif

#ifdef DEMO
#include "demo.inc"
#endif

static void update(void)
{
#ifdef DEMO
	demo_update();
	return;
#endif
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

	// Nothing pressed for a while on the list or a screen: one frame a
	// second, which still reads the network and catches the next press.
	bool idle = app.phase == RUNNING && app.pager_started && !app.keyboard && !app.editing &&
	            (int32_t)(now() - app.last_input) > IDLE_MS;
	if (idle != app.idle) {
		app.idle = idle;
		pd->display->setRefreshRate(idle ? IDLE_FPS : ACTIVE_FPS);
		say("%s", idle ? "idle: 1 frame a second" : "awake");
	}
#ifdef FRAME_DUMP
	// Test builds only: save the screen as frame.pbm twice a second.
	static uint32_t last_dump;
	if ((int32_t)(now() - last_dump) > 500) {
		dump_frame("frame.pbm");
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
	pd->display->setRefreshRate(ACTIVE_FPS);
	say("--- start");
	pd->system->setPeripheralsEnabled(kAccelerometer);
	crypto_blake2b_init(&app.pool, 64);
	app.want_text = -1;
	const char *err;
	app.small = pd->graphics->loadFont("/System/Fonts/Roobert-11-Medium.pft", &err);
	app.bold = pd->graphics->loadFont("/System/Fonts/Roobert-11-Bold.pft", &err);
	app.tiny = pd->graphics->loadFont("/System/Fonts/Roobert-10-Bold.pft", &err);
	app.big = pd->graphics->loadFont("/System/Fonts/Roobert-20-Medium.pft", &err);
	app.mono = pd->graphics->loadFont("fonts/chaperone-mono-18b", &err);         // bundled: Terminus Font, SIL OFL
	app.fp = pd->graphics->loadFont("fonts/Roobert-11-Mono-Condensed", &err);   // bundled: not a system font
	if (!app.bold) app.bold = app.small;
	if (!app.tiny) app.tiny = app.small;
	if (!app.big) app.big = app.bold;
	if (!app.mono) app.mono = app.small;
	if (!app.fp) app.fp = app.mono;
	app.ssh = pd->system->realloc(NULL, sizeof *app.ssh);
	app.pg = pd->system->realloc(NULL, sizeof *app.pg);
	if (!app.ssh || !app.pg) { broken("%s", "Out of memory."); return; }
	memset(app.ssh, 0, sizeof *app.ssh);
	pager_init(app.pg, NULL, NULL);
	pd->system->addMenuItem("set up again", on_menu_setup, NULL);
#ifdef DEMO
	demo_start();
	return;
#endif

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
	} else if (event == kEventLock) {
		// On a Playdate, the connection didn't survive a lock, and reconnecting
		// afterwards kept failing until a relaunch. So close it before the
		// Playdate sleeps, which also ends the Mac's side, and connect again
		// on unlock.
		if (!app.pairing && (app.phase == RUNNING || app.phase == OPENING)) disconnect("The Playdate was locked.");
	} else if (event == kEventUnlock || event == kEventResume) {
		if (app.phase == DOWN) app.retry_at = now();
	} else if (event == kEventTerminate) {
		// update() can still run after this (seen when the Mac asked for
		// disk mode): with the connection gone, RUNNING would read from NULL.
		close_connection();
		app.phase = BROKEN;
		crypto_wipe(app.password, sizeof app.password);
	}
	return 0;
}
