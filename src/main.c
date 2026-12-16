// Chaperone: lists the herdr agents waiting for an answer, and sends them
// one, over SSH to the Mac's `hc connect`. The buttons mean the same on
// every screen:
//
//   A  yes, do it       B  no, or undo
//   Right  open         Left  back
//   Up/Down  move       Crank  scroll
//
// The first time, it sets itself up like the Herdr phone app: you type the
// Mac's address, user name and password, check the Mac's key fingerprint,
// and it installs a login key of its own (see pair.c). main.lua shows the
// on-screen keyboard, which only the Lua API has, and calls chaperone.*.
//
// This file starts the app, runs each frame, and talks to Lua. app.h says
// what's in the others.
#include "draw.h"

#include <stdio.h>
#include <string.h>

app_state    app;
PlaydateAPI *pd;

// ---------------------------------------------------------------- pace
//
// To save power, the screen is drawn only when it would look different: after
// a press, after anything arrives from the Mac, when the phase changes, or
// when the last drawing asked for it (a spinner's next step, a toast's end).
// And with nothing pressed for a while, the app wakes once a second.

#define ACTIVE_FPS 20
#define IDLE_FPS   1
#define IDLE_MS    10000

void redraw(void) { app.pace.redraw = true; }

void redraw_in(uint32_t ms)
{
	uint32_t at = now() + ms;
	if (!app.pace.timed || (int32_t)(at - app.pace.redraw_at) < 0) app.pace.redraw_at = at;
	app.pace.timed = true;
}

void set_phase(phase p)
{
	app.phase = p;
	redraw();
}

bool list_ready(void)
{
	return app.phase == RUNNING && app.link.pager_started && app.pg->have_list;
}

static target current_target(void)
{
	target t;
	memset(&t, 0, sizeof t);   // all of it, so targets can be compared with memcmp
	if (!list_ready()) return t;
	int i = find_item(app.peek.open ? app.peek.of : app.list.selected);
	if (i >= 0) {
		snprintf(t.agent, sizeof t.agent, "%s", app.pg->items[i].address);
		t.status_ms = app.pg->items[i].status_ms;
	}
	t.screen = app.peek.open && peek_loaded() ? app.pg->screen_serial : -1;
	t.undo = !app.peek.open && app.pg->held.on;
	return t;
}

#define SETTLE_MS 400   // about as long as it takes to see a change and stop a press

// Call before input, which changes the target itself. Anything else that
// does is the Mac, or time running out.
static void notice_change(void)
{
	target t = current_target();
	if (memcmp(&t, &app.pace.drawn, sizeof t) != 0) app.pace.changed_at = now();
}

// False when the agent, its request, its screen or the chance to undo has
// just changed by itself: a press then was meant for the old one, and mustn't
// answer the new one unseen.
bool as_drawn(void) { return now() - app.pace.changed_at >= SETTLE_MS; }

static int draws;   // how many, for the log

// Returns whether it drew.
static bool draw_if_changed(void)
{
	// The keyboard draws itself over the screen, so it needs a fresh one each frame.
	static bool keyboard;
	bool due = app.pace.redraw || app.form.keyboard || keyboard || (app.pace.timed && past(app.pace.redraw_at));
	keyboard = app.form.keyboard;
	if (!due) return false;
	app.pace.redraw = app.pace.timed = false;
	draw_screen();
	app.pace.drawn = current_target();
	draws++;
	return true;
}

static void set_pace(void)
{
	// Logging in takes several round trips, a frame each, so it isn't slowed
	// down; nor is setup, where the frames also gather noise.
	bool logging_in = app.phase == RUNNING && !list_ready();
	bool idle = app.phase != SETUP && !app.link.pairing && !logging_in && now() - app.pace.last_input > IDLE_MS;
	float fps = idle ? IDLE_FPS : ACTIVE_FPS;
	if (fps == app.pace.fps) return;
	app.pace.fps = fps;
	pd->display->setRefreshRate(fps);
	say("%s", idle ? "idle: 1 frame a second" : "awake");
}

#ifdef LOG_FILE
// Once a minute: how hard the app worked, and the battery. Measure a change
// meant to save power with this, unplugged.
static void log_work(float started)
{
	static uint32_t since;
	static int frames;
	static float busy;
	frames++;
	busy += pd->system->getElapsedTime() - started;
	if (now() - since < 60000) return;
	say("%d frames, %d drawn, %d ms busy, battery %d%% %d mV, power %d", frames, draws, (int)(busy * 1000),
	    (int)pd->system->getBatteryPercentage(), (int)(pd->system->getBatteryVoltage() * 1000),
	    (int)pd->system->getPowerStatus());   // 1 charging, 2 USB
	since = now();
	frames = draws = 0;
	busy = 0;
}
#endif

// ---------------------------------------------------------------- each frame

// The Playdate's menu: "change mac", which the next frame does, and two
// switches.
static bool change_mac;
static PDMenuItem *sounds_item, *awake_item;

static void on_change_mac(void *ud)
{
	(void)ud;
	change_mac = true;
}

static void on_switch(void *ud)
{
	(void)ud;
	app.prefs.sounds = pd->system->getMenuItemValue(sounds_item);
	app.prefs.awake = pd->system->getMenuItemValue(awake_item);
	char text[32];
	int n = snprintf(text, sizeof text, "sounds=%d\nawake=%d\n", app.prefs.sounds, app.prefs.awake);
	if (!write_file("prefs.txt", text, n)) say("couldn't save prefs.txt");
}

static void add_menu(void)
{
	char text[64];
	int n = read_file("prefs.txt", text, sizeof text - 1);
	text[n > 0 ? n : 0] = 0;
	app.prefs.sounds = !strstr(text, "sounds=0");   // both are on until switched off
	app.prefs.awake = !strstr(text, "awake=0");
	pd->system->addMenuItem("change mac", on_change_mac, NULL);
	sounds_item = pd->system->addCheckmarkMenuItem("sounds", app.prefs.sounds, on_switch, NULL);
	awake_item = pd->system->addCheckmarkMenuItem("stay awake", app.prefs.awake, on_switch, NULL);
}

// While connected, the Playdate doesn't lock by itself if "stay awake" is on.
static void keep_awake(void)
{
	static bool on;
	bool want = app.prefs.awake && list_ready();
	if (want == on) return;
	on = want;
	pd->system->setAutoLockDisabled(want);
}

// Two short notes when an agent starts waiting for an answer.
static void chirp(void)
{
	static PDSynth *synth;
	if (!synth) {
		synth = pd->sound->synth->newSynth();
		if (!synth) return;
		pd->sound->synth->setWaveform(synth, kWaveformTriangle);
		pd->sound->synth->setReleaseTime(synth, 0.05f);
	}
	uint32_t t = pd->sound->getCurrentTime();   // in samples, 44,100 a second
	pd->sound->synth->playNote(synth, 1047, 0.35f, 0.06f, t);
	pd->sound->synth->playNote(synth, 1568, 0.35f, 0.08f, t + 4410);
}

// After the pager has read what arrived. Its counts start again with each
// connection.
static void notice_news(void)
{
	const pager *p = app.pg;
	if (p->news > app.list.news) {   // a status that changed just now tells the Mac's time
		unsigned ms;
		int64_t s = (int64_t)pd->system->getSecondsSinceEpoch(&ms) + EPOCH_2000;
		app.list.clock_ahead = s * 1000 + ms - (int64_t)p->newest_ms;
	}
	if (p->arrivals > app.list.arrivals && app.prefs.sounds) chirp();
	app.list.news = p->news;
	app.list.arrivals = p->arrivals;
}

// Whether to hint at the crank: it's docked, there's more to read, and the
// screen has just opened.
static bool hint_crank(void)
{
	return list_ready() && app.peek.open && !app.form.editing && app.peek.crank_y && !past(app.peek.hint_until) &&
	       pd->system->isCrankDocked();
}

static bool want_crank, drew;   // as of the last frame

static void update(void)
{
#ifdef DEMO
	demo_update();
	want_crank = drew = hint_crank();
	return;
#endif
#ifdef LOG_FILE
	float started = pd->system->getElapsedTime();
#endif
	if (change_mac && !app.form.editing) {
		change_mac = false;
		if (app.phase != SETUP) {
			if (app.link.pairing) link_cancel_pairing(NULL, NULL);
			else { link_close(); go_to_setup(); }
		}
	}
	gather_noise();
	link_step();
	notice_news();
	keep_awake();
	if (list_ready()) {
		if (app.pg->count > 0 && find_item(app.list.selected) < 0)   // it left: pick the first
			snprintf(app.list.selected, sizeof app.list.selected, "%s", app.pg->items[0].address);
		if (app.peek.open) peek_follow();
	}
	notice_change();
	input();
	link_send();
	if (want_crank && !hint_crank()) redraw();   // take the hint away
	drew = draw_if_changed();
	want_crank = hint_crank();   // asked again: drawing finds out whether there's more to read
	set_pace();
#ifdef LOG_FILE
	log_work(started);
#endif
#ifdef FRAME_DUMP
	// Test builds only: save the screen as frame.pbm twice a second.
	static uint32_t last_dump;
	if (now() - last_dump > 500) {
		dump_frame("frame.pbm");
		last_dump = now();
	}
#endif
}

#ifdef FRAME_DUMP
// Test builds only: saves the screen as a PBM in the data folder.
void dump_frame(const char *name)
{
	static uint8_t pbm[16 + 50 * H];
	int n = snprintf((char *)pbm, 16, "P4\n%d %d\n", W, H);
	const uint8_t *frame = pd->graphics->getFrame();
	for (int y = 0; y < H; y++)
		for (int x = 0; x < 50; x++) pbm[n + y * 50 + x] = (uint8_t)~frame[y * LCD_ROWSIZE + x];
	write_file(name, pbm, n + 50 * H);
}
#endif

// ---------------------------------------------------------------- starting

static bool load_config(void)
{
	char text[2048];
	int n = read_file("config.txt", text, sizeof text);
	bool ok = n > 0 && !config_parse(&app.cfg, text, (size_t)n);
	crypto_wipe(text, sizeof text);
	return ok;
}

void go_to_setup(void)
{
	if (app.random.ready) {   // setup picks keys from the pool alone, so add what we have
		uint8_t extra[32];
		rng_fill(&app.random.rng, extra, sizeof extra);
		pool_add(extra, sizeof extra);
		crypto_wipe(extra, sizeof extra);
	}
	snprintf(app.form.host, sizeof app.form.host, "%s", app.cfg.host);
	snprintf(app.form.user, sizeof app.form.user, "%s", app.cfg.user);
	app.form.field = F_HOST;
	app.form.dial.open = false;
	app.form.error[0] = app.form.error_title[0] = 0;
	set_phase(SETUP);
}

void cancel_setup(void)
{
	if (!load_config()) { app.form.can_cancel = false; return; }
	crypto_wipe(app.form.password, sizeof app.form.password);
	app.link.next_wait = 0;
	app.random.ready = false;   // the saved connection starts from rng.seed
	link_start();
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
		if (!strncmp(line, "host=", 5)) snprintf(app.form.host, sizeof app.form.host, "%s", line + 5);
		else if (!strncmp(line, "user=", 5)) snprintf(app.form.user, sizeof app.form.user, "%s", line + 5);
		else if (!strncmp(line, "password=", 9)) snprintf(app.form.password, sizeof app.form.password, "%s", line + 9);
		line = next;
	}
	crypto_wipe(text, sizeof text);
	app.form.field = F_CONNECT;   // or the first one left empty: see input_setup
	say("setup filled in from setup.txt (deleted)");
}

static void start(void)
{
	say("--- start");
	crypto_blake2b_init(&app.random.pool, 32);   // pool_digest's size
	app.form.want_text = -1;
	app.pace.last_input = now();
	load_fonts();
	app.ssh = pd->system->realloc(NULL, sizeof *app.ssh);
	app.pg = pd->system->realloc(NULL, sizeof *app.pg);
	if (!app.ssh || !app.pg) {
		snprintf(app.message, sizeof app.message, "Out of memory.");
		set_phase(BROKEN);
		return;
	}
	memset(app.ssh, 0, sizeof *app.ssh);
	pager_init(app.pg, NULL, NULL);
	set_pace();
#ifdef DEMO
	demo_start();
	return;
#endif
	add_menu();
	app.form.can_cancel = load_config();
	if (app.form.can_cancel) { link_start(); return; }
	memset(&app.cfg, 0, sizeof app.cfg);
	go_to_setup();
	char seen;
	app.form.intro = read_file("seen", &seen, 1) != 1;
	prefill();
}

// ---------------------------------------------------------------- Lua bridge

// chaperone.update(keyboardShowing, textSoFar or nil) -> where the bottom of
// the crank hint goes, or nil. It moves only while the app is awake, and in
// between has to be drawn again only over a new drawing.
static int lua_update(lua_State *L)
{
	(void)L;
	app.form.keyboard = pd->lua->getArgBool(1);
	if (app.form.editing && !pd->lua->argIsNil(2))
		snprintf(app.form.draft, sizeof app.form.draft, "%s", pd->lua->getArgString(2));
	update();
	if (want_crank && (drew || app.pace.fps == ACTIVE_FPS)) pd->lua->pushInt(app.peek.crank_y);
	else pd->lua->pushNil();
	return 1;
}

// chaperone.wantsText() -> field, text  (or nil)
static int lua_wants_text(lua_State *L)
{
	(void)L;
	if (app.form.want_text < 0) { pd->lua->pushNil(); return 1; }
	int f = app.form.want_text;
	app.form.want_text = -1;
	pd->lua->pushInt(f);
	pd->lua->pushString(f == F_HOST ? app.form.host : f == F_USER ? app.form.user : "");
	return 2;
}

// chaperone.setText(field, text or nil)
static int lua_set_text(lua_State *L)
{
	(void)L;
	int f = pd->lua->getArgInt(1);
	const char *text = pd->lua->argIsNil(2) ? NULL : pd->lua->getArgString(2);
	app.form.editing = false;
	if (f == F_REPLY) peek_typed(text);
	else form_typed(f, text);
	redraw();
	crypto_wipe(app.form.draft, sizeof app.form.draft);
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

#ifdef _WINDLL
__declspec(dllexport)
#endif
int eventHandler(PlaydateAPI *playdate, PDSystemEvent event, uint32_t arg)
{
	(void)arg;
	const char *err;
	if (event == kEventInit) {
		pd = playdate;
		start();
	} else if (event == kEventInitLua) {
		pd->lua->addFunction(lua_update, "chaperone.update", &err);
		pd->lua->addFunction(lua_wants_text, "chaperone.wantsText", &err);
		pd->lua->addFunction(lua_set_text, "chaperone.setText", &err);
		pd->lua->addFunction(lua_stir, "chaperone.stir", &err);
#ifdef FRAME_DUMP
		pd->lua->addFunction(lua_test_push, "chaperone.testPush", &err);
#endif
	} else if (event == kEventPause) {
		// No frames run while the menu's open, and the app may be quit from it.
		if (list_ready()) {
			pager_flush(app.pg);
			link_send();
		}
		pd->system->setMenuImage(draw_menu_image(), 0);
	} else if (event == kEventLock) {
		link_lock();
	} else if (event == kEventUnlock || event == kEventResume) {
		app.pace.last_input = now();   // someone's there
		redraw();
		link_retry_now();
	} else if (event == kEventTerminate) {
		// update() can still run after this (seen when the Mac asked for
		// disk mode): with the connection gone, RUNNING would read from NULL.
		link_close();
		set_phase(BROKEN);
		crypto_wipe(app.form.password, sizeof app.form.password);
	}
	return 0;
}
