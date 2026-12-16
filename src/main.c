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
	return t;
}

// False when something arrived since the last drawing that replaced the
// agent, its request or its screen: a press then was meant for the old one,
// and mustn't answer the new one unseen.
bool as_drawn(void)
{
	target t = current_target();
	return memcmp(&t, &app.pace.drawn, sizeof t) == 0;
}

static int draws;   // how many, for the log

static void draw_if_changed(void)
{
	// The keyboard draws itself over the screen, so it needs a fresh one each frame.
	static bool keyboard;
	bool due = app.pace.redraw || app.form.keyboard || keyboard || (app.pace.timed && past(app.pace.redraw_at));
	keyboard = app.form.keyboard;
	if (!due) return;
	app.pace.redraw = app.pace.timed = false;
	draw_screen();
	app.pace.drawn = current_target();
	draws++;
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
	say("%d frames, %d drawn, %d ms busy, battery %d%% %d mV", frames, draws, (int)(busy * 1000),
	    (int)pd->system->getBatteryPercentage(), (int)(pd->system->getBatteryVoltage() * 1000));
	since = now();
	frames = draws = 0;
	busy = 0;
}
#endif

// ---------------------------------------------------------------- each frame

// "set up again" in the Playdate's menu. The next frame does it.
static bool setup_again;

static void on_menu_setup(void *ud)
{
	(void)ud;
	setup_again = true;
}

static void update(void)
{
#ifdef DEMO
	demo_update();
	return;
#endif
#ifdef LOG_FILE
	float started = pd->system->getElapsedTime();
#endif
	if (setup_again) {
		setup_again = false;
		link_cancel_pairing(NULL);
		go_to_setup();
	}
	gather_noise();
	link_step();
	if (list_ready()) {
		if (app.pg->count > 0 && find_item(app.list.selected) < 0)   // it left: pick the first
			snprintf(app.list.selected, sizeof app.list.selected, "%s", app.pg->items[0].address);
		if (app.peek.open) peek_follow();
	}
	input();
	link_send();
	draw_if_changed();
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
PDButtons test_pushed;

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
	app.form.field = app.form.host[0] ? F_PASSWORD : F_HOST;
	app.form.error[0] = 0;
	set_phase(SETUP);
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
	app.form.field = F_CONNECT;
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
	pd->system->addMenuItem("set up again", on_menu_setup, NULL);

	char text[2048];
	int n = read_file("config.txt", text, sizeof text);
	const char *bad = n > 0 ? config_parse(&app.cfg, text, (size_t)n) : "missing";
	crypto_wipe(text, sizeof text);
	if (bad) {
		go_to_setup();
		prefill();
	} else {
		snprintf(app.message, sizeof app.message, "Starting…");
		link_start();
	}
}

// ---------------------------------------------------------------- Lua bridge

// chaperone.update(keyboardShowing, textSoFar or nil)
static int lua_update(lua_State *L)
{
	(void)L;
	app.form.keyboard = pd->lua->getArgBool(1);
	if (app.form.editing && !pd->lua->argIsNil(2))
		snprintf(app.form.draft, sizeof app.form.draft, "%s", pd->lua->getArgString(2));
	update();
	return 0;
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
	if (!pd->lua->argIsNil(2)) {
		const char *t = pd->lua->getArgString(2);
		if (f == F_HOST) snprintf(app.form.host, sizeof app.form.host, "%s", t);
		if (f == F_USER) snprintf(app.form.user, sizeof app.form.user, "%s", t);
		if (f == F_PASSWORD) snprintf(app.form.password, sizeof app.form.password, "%s", t);
		if (f < F_CONNECT) app.form.field = f + 1;
	}
	app.form.editing = false;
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
