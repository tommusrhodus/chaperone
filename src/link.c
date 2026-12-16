// The connection to the Mac: opening it, logging in, carrying the pager's
// traffic, and trying again when it drops. Also first-time setup, which is
// the same connection with a password and pair.c's script.
#include "app.h"

#include <stdio.h>
#include <string.h>

#include "monocypher.h"

#define CONNECT_TIMEOUT_MS 10000
#define RETRY_MS      5000    // the first wait; each one after it is twice as long,
#define RETRY_MAX_MS 30000    // up to this, until the list arrives
#define SILENCE_MS   40000    // events send a heartbeat every 15 s, so this means trouble
#define KEEPALIVE_MS 20000    // the SDK turns Wi-Fi off after 30 s idle

static uint8_t read_buf[8192];

// Something trying again won't fix.
static void broken(const char *why)
{
	snprintf(app.message, sizeof app.message, "%s", why);
	set_phase(BROKEN);
	say("%s", why);
}

// Mixes the stored seed with device noise and saves the next seed before
// anything random is used. Returns false if the seed can't be read or saved.
static bool start_rng(void)
{
	uint8_t seed[32], noise[32], next[32];
	if (read_file("rng.seed", seed, 32) != 32) {
		broken("rng.seed is missing. Choose \"change mac\" from the menu.");
		return false;
	}
	pool_digest(noise);
	rng_init(&app.random.rng, seed, noise, sizeof noise, next);
	if (!write_file("rng.seed", next, 32)) {
		broken("Couldn't save rng.seed, so it isn't safe to connect.");
		return false;
	}
	app.random.ready = true;
	return true;
}

// ---------------------------------------------------------------- network

static const char *net_error(PDNetErr e)
{
	switch (e) {
	case NET_NO_DEVICE: return "There's no Wi-Fi.";
	case NET_NOT_CONNECTED_TO_AP: return "This Playdate isn't on Wi-Fi.";
	case NET_CONNECTION_CLOSED: return "It closed the connection. Is Remote Login on?";
	case NET_READ_TIMEOUT: case NET_WRITE_TIMEOUT: return "Timed out. Is the Mac awake?";
	default: {
		static char text[48];   // the number, since the SDK's header and docs disagree on some
		snprintf(text, sizeof text, "Network error %d. Is the Mac awake?", (int)e);
		return text;
	}
	}
}

void link_close(void)
{
	if (app.link.conn) {
		pd->network->tcp->close(app.link.conn);
		pd->network->tcp->release(app.link.conn);
		app.link.conn = NULL;
	}
	if (app.ssh) ssh_wipe(app.ssh);
	app.link.pager_started = false;
	app.peek.open = false;
	if (app.pg) pager_init(app.pg, NULL, NULL);
}

static void end_pairing(void)
{
	if (app.link.pairing) pair_wipe(&app.link.pr);
	app.link.pairing = false;
}

// why may be in memory that closing erases (ssh->error, pr.error), so these
// two copy it first. The password stays in the form until it has been sent.
void link_cancel_pairing(const char *title, const char *why)
{
	snprintf(app.form.error_title, sizeof app.form.error_title, "%s", title ? title : "");
	snprintf(app.form.error, sizeof app.form.error, "%s", why ? why : "");
	if (why) say("setup: %s: %s", title, why);
	link_close();
	end_pairing();
	app.form.field = app.form.password[0] ? F_CONNECT : F_PASSWORD;
	set_phase(SETUP);
}

// Ends a connection that can't go on, or never started. Says which step of
// the checklist failed, and tries again later. During setup, trying again
// helps only until the Mac is found; after that it's back to the form.
static void disconnect(int step, const char *why)
{
	static const char *titles[] = { "Network access is off", NULL, "Couldn't sign in", "Can't find Herdr" };
	if (app.link.pairing && step >= STEP_SIGN_IN) { link_cancel_pairing(titles[step], why); return; }
	bool was_on = app.link.pager_started && app.pg->have_list;
	if (step == STEP_FIND) snprintf(app.headline, sizeof app.headline, "%s %s", was_on ? "Lost" : "Can't find", app.cfg.host);
	else snprintf(app.headline, sizeof app.headline, "%s", titles[step]);
	// An answer that was still waiting to be sent goes with the connection.
	snprintf(app.message, sizeof app.message, "%s%s", why, app.pg->held.on ? " Your last answer wasn't sent." : "");
	say("disconnected: %s: %s", app.headline, why);
	link_close();
	app.link.failed = step;
	uint32_t wait = app.link.next_wait ? app.link.next_wait : RETRY_MS;
	app.link.retry_wait = wait;
	app.link.retry_at = now() + wait;
	app.link.next_wait = wait * 2 < RETRY_MAX_MS ? wait * 2 : RETRY_MAX_MS;
	set_phase(DOWN);
}

// Ends a connection that isn't allowed. Only Ⓐ tries again, once the setting
// is changed.
static void refuse(void)
{
	disconnect(STEP_NETWORK, "Allow Chaperone in Settings > Permissions.");
	app.link.retry_wait = 0;
}

void link_start(void)
{
	app.link.retry_at = now() + 300;   // at launch, a moment of accelerometer noise for the seed
	set_phase(STARTING);
}

void link_retry_now(void)
{
	if (app.phase != DOWN) return;
	app.link.next_wait = 0;
	app.link.retry_at = now();
	app.link.retry_wait = RETRY_MS;
}

static void on_wifi(PDNetErr err)
{
	say("Wi-Fi: %d", (int)err);
}

static void on_access(bool allowed, void *ud)
{
	(void)ud;
	say("network permission: %s", allowed ? "allowed" : "refused");
	app.link.access_allowed = allowed;
	app.link.access_answered = true;
}

static void on_open(TCPConnection *c, PDNetErr err, void *ud)
{
	(void)c; (void)ud;
	say("open callback: %d", (int)err);
	app.link.open_err = err;
	app.link.open_done = true;
}

static void on_closed(TCPConnection *c, PDNetErr err)
{
	(void)c;
	say("closed callback: %d", (int)err);
	app.link.closed = true;
}

static void open_connection(void)
{
	app.link.open_done = app.link.closed = false;
	say("newConnection %s:%d", app.cfg.host, app.cfg.port);
	app.link.conn = pd->network->tcp->newConnection(app.cfg.host, app.cfg.port, false);
	say("newConnection -> %s", app.link.conn ? "ok" : "NULL");
	if (!app.link.conn) { disconnect(STEP_FIND, "Couldn't make a connection."); return; }
	pd->network->tcp->setConnectTimeout(app.link.conn, CONNECT_TIMEOUT_MS);
	pd->network->tcp->setConnectionClosedCallback(app.link.conn, on_closed);
	say("open");
	PDNetErr e = pd->network->tcp->open(app.link.conn, on_open, &app);
	say("open -> %d", (int)e);
	if (e != NET_OK) { disconnect(STEP_FIND, net_error(e)); return; }
	set_phase(OPENING);
}

static void connect(void)
{
	if (!app.random.ready && !start_rng()) return;
	say("connect %s (setting up: %s)", app.cfg.host, app.link.pairing ? "yes" : "no");
	pd->network->setEnabled(true, on_wifi);
	say("requestAccess");
	enum accessReply r = pd->network->tcp->requestAccess(app.cfg.host, app.cfg.port, false,
		"Chaperone reads and answers your waiting agents over SSH.", on_access, &app);
	say("requestAccess -> %d", (int)r);
	if (r == kAccessAllow) {
		open_connection();
	} else if (r == kAccessDeny) {
		refuse();
	} else {
		say("asking for network permission");
		app.link.access_answered = false;
		set_phase(ASKING);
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
	if (app.link.pairing) pair_data(&app.link.pr, data, size);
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
	                  .random = rng_fill, .random_ctx = &app.random.rng, .on_data = ssh_data };
	memcpy(sc.host_key, app.cfg.host_key, 32);
	memcpy(sc.client_seed, app.cfg.key, 32);
	if (app.link.pairing) {
		pair_command(app.link.command, sizeof app.link.command, "$HOME/.ssh/authorized_keys");
		sc.command = app.link.command;
		sc.password = app.form.password;
		sc.trust_first_key = true;
	} else {
		sc.watch_input = PAGER_WATCH_REQUEST;   // a second hc connect, for events
		sc.on_watch = ssh_watch;
	}
	say("ssh_start");
	ssh_start(app.ssh, &sc);
	pager_init(app.pg, ssh_out, NULL);
	set_phase(RUNNING);
	app.link.last_rx = app.link.last_tx = now();
	say("connected, starting SSH");
}

// Saves what setup learned, then connects the ordinary way.
static void finish_pairing(void)
{
	app_config c = app.cfg;
	memcpy(c.host_key, app.ssh->server_key, 32);
	memcpy(c.key, app.link.pr.key_seed, 32);
	snprintf(c.command, sizeof c.command, "%.*s connect", (int)sizeof c.command - 9, app.link.pr.hc_path);
	char text[600];
	int n = config_format(&c, text, sizeof text);
	bool saved = n > 0 && write_file("rng.seed", app.link.pr.next_seed, 32) &&
	             write_file("config.txt", text, n) && config_parse(&app.cfg, text, (size_t)n) == NULL;
	crypto_wipe(text, sizeof text);
	crypto_wipe(&c, sizeof c);
	if (!saved) { link_cancel_pairing("Not saved", "The key is on the Mac, but saving it here failed. Try again."); return; }

	say("setup done");
	link_close();
	end_pairing();
	app.form.can_cancel = true;
	app.random.ready = false;   // start again from the new rng.seed, which has the Mac's randomness in it
	crypto_wipe(app.form.password, sizeof app.form.password);
	link_start();
}

// Reads what has arrived. Returns whether there was anything.
static bool receive(void)
{
	TCPConnection *c = app.link.conn;
	bool heard = false;
	size_t avail;
	while (app.ssh->state != SSH_FAILED && (avail = pd->network->tcp->getBytesAvailable(c)) > 0) {
		size_t n = ssh_input_space(app.ssh);
		if (n > sizeof read_buf) n = sizeof read_buf;
		if (n > avail) n = avail;
		int r = pd->network->tcp->read(c, read_buf, n);
		if (r < 0) { disconnect(STEP_FIND, net_error((PDNetErr)r)); return false; }
		if (r == 0) break;
		heard = true;
		ssh_receive(app.ssh, read_buf, (size_t)r);
	}
	if (heard) {
		app.link.last_rx = now();
		redraw();   // anything the Mac says may change what's on the screen
	}
	return heard;
}

// With events, Chaperone may have nothing to say for minutes, and the
// Playdate turns Wi-Fi off after 30 s idle. So it sends an empty SSH message
// now and then: right after a heartbeat if it can, when the radio is awake.
static void keep_alive(bool heard)
{
	uint32_t quiet = now() - app.link.last_tx;
	if (quiet > KEEPALIVE_MS || (heard && quiet > KEEPALIVE_MS / 2)) ssh_keepalive(app.ssh);
}

void link_send(void)
{
	if (app.phase != RUNNING) return;
	size_t size;
	const uint8_t *out = ssh_output(app.ssh, &size);
	if (size == 0) return;
	int w = pd->network->tcp->write(app.link.conn, out, size);
	if (w > 0) {
		ssh_output_done(app.ssh, (size_t)w);
		app.link.last_tx = now();
	} else if (w < 0 && w != NET_WRITE_BUSY) {
		disconnect(STEP_FIND, net_error((PDNetErr)w));
	}
}

static void check_pairing(void)
{
	ssh_state state = app.ssh->state;
	if (app.link.pr.error[0]) link_cancel_pairing("Setup stopped", app.link.pr.error);
	else if (state == SSH_FAILED) disconnect(STEP_SIGN_IN, app.ssh->error);
	else if (state == SSH_CLOSED || app.link.closed) {
		if (app.link.pr.done) finish_pairing();
		else if (state == SSH_HOSTKEY) link_cancel_pairing("Timed out", "Your Mac waits 2 minutes for the check.");
		else link_cancel_pairing("Setup stopped", "The Mac ended it early.");
	}
}

static void check_connection(void)
{
	if (app.pg->have_list) app.link.next_wait = 0;   // it works: start from a short wait next time
	if (app.ssh->state == SSH_FAILED) disconnect(app.link.pager_started ? STEP_FIND : STEP_SIGN_IN, app.ssh->error);
	else if (app.ssh->state == SSH_CLOSED) disconnect(STEP_HERDR, "hc connect ended on the Mac.");
	else if (app.link.closed) disconnect(STEP_FIND, "It closed the connection.");
	else if (app.link.pager_started && now() - app.link.last_rx > SILENCE_MS) disconnect(STEP_FIND, "It stopped answering.");
}

static void run(void)
{
	bool heard = receive();
	if (app.phase != RUNNING) return;
	if (!app.link.pairing && app.ssh->state == SSH_OPEN) {
		if (!app.link.pager_started) {
			say("logged in, hc connect running");
			pager_start(app.pg, now());
			app.link.pager_started = true;
		}
		pager_tick(app.pg, now(), ssh_watching(app.ssh));
	}
	keep_alive(heard);
	if (app.link.pairing) check_pairing(); else check_connection();
}

void link_step(void)
{
	switch (app.phase) {
	case STARTING:
	case DOWN:
		if (past(app.link.retry_at)) connect();
		break;
	case ASKING:
		if (!app.link.access_answered) break;
		if (app.link.access_allowed) open_connection();
		else refuse();
		break;
	case OPENING:
		if (!app.link.open_done) break;
		if (app.link.open_err == NET_OK) start_ssh();
		else disconnect(STEP_FIND, net_error(app.link.open_err));
		break;
	case RUNNING:
		run();
		break;
	case SETUP:
	case BROKEN:
		break;
	}
}

// On a Playdate, the connection didn't survive a lock, and reconnecting
// afterwards kept failing until a relaunch. So close it before the Playdate
// sleeps, which also ends the Mac's side, and connect again on unlock.
void link_lock(void)
{
	if (!app.link.pairing && (app.phase == RUNNING || app.phase == OPENING)) disconnect(STEP_FIND, "The Playdate was locked.");
}

void link_pair(void)
{
	say("Connect pressed");
	uint8_t noise[32], unused[32];
	pool_digest(noise);
	rng_init(&app.random.rng, noise, "pair", 4, unused);   // no rng.seed yet: device noise only
	app.random.ready = true;
	pair_init(&app.link.pr, noise, ssh_out, NULL);
	crypto_wipe(noise, sizeof noise);

	memset(&app.cfg, 0, sizeof app.cfg);
	snprintf(app.cfg.host, sizeof app.cfg.host, "%s", app.form.host);
	snprintf(app.cfg.user, sizeof app.cfg.user, "%s", app.form.user);
	app.cfg.port = 22;
	app.form.error[0] = app.form.error_title[0] = 0;
	app.link.next_wait = 0;
	app.link.pairing = true;
	connect();
}
