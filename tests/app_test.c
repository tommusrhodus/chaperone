// Runs the whole app on a pretend Playdate (fakepd.c), with the test playing
// the Mac. SSH's login is skipped: the test puts the client in its logged-in
// state with encryption off, and everything after that is real. Run it with
// `make test`. The agents and their requests are made up here.
#include "app.h"
#include "fakepd.h"

#include <stdio.h>
#include <string.h>

int eventHandler(PlaydateAPI *playdate, PDSystemEvent event, uint32_t arg);

static int failures;

static void check(bool ok, const char *what)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok) failures++;
}

// ---- running the app

static lua_State *const L = NULL;
static int (*lua_update)(lua_State *);

static int add_function(int (*f)(lua_State *), const char *name, const char **err)
{
	(void)err;
	if (!strcmp(name, "chaperone.update")) lua_update = f;
	return 1;
}
static int no_bool(int i) { (void)i; return 0; }
static int is_nil(int i) { (void)i; return 1; }

static void frame(void)
{
	lua_update(L);
	fake.pushed = 0;
	fake.ms += (uint32_t)(1000 / fake.fps);
}

static void frames(int n) { while (n-- > 0) frame(); }
static void press(PDButtons b) { fake.pushed = b; frame(); }

// Whether the last drawing has text in it. A line break counts as a space,
// since long messages are wrapped.
static bool shows(const char *text)
{
	char screen[sizeof fake.text];
	for (size_t i = 0; i < sizeof screen; i++) screen[i] = fake.text[i] == '\n' ? ' ' : fake.text[i];
	return strstr(screen, text) != NULL;
}

static const char CONFIG[] =
	"host=192.168.1.20\nport=22\nuser=jdoe\ncommand=/opt/hc connect\n"
	"hostkey=0101010101010101010101010101010101010101010101010101010101010101\n"
	"key=0202020202020202020202020202020202020202020202020202020202020202\n";

static void launch(bool set_up)
{
	static struct playdate_lua lua;
	lua.addFunction = add_function;
	lua.getArgBool = no_bool;
	lua.argIsNil = is_nil;
	PlaydateAPI *api = fake_start();
	api->lua = &lua;
	memset(&app, 0, sizeof app);
	if (set_up) {
		static const uint8_t seed[32] = { 1 };
		fake_file("config.txt", CONFIG, sizeof CONFIG - 1);
		fake_file("rng.seed", seed, sizeof seed);
	}
	eventHandler(api, kEventInit, 0);
	eventHandler(api, kEventInitLua, 0);
}

static void until_opening(void) { for (int i = 0; i < 1000 && !fake.open_cb; i++) frame(); }

static void log_in(void)
{
	until_opening();
	fake_opened(NET_OK);
	frame();
	app.ssh->state = SSH_OPEN;
	app.ssh->watch = WATCH_ON;
	for (int i = 0; i < 2; i++) app.ssh->chan[i] = (ssh_channel){ 0, 1 << 20, 32768, 1 << 20, false };
	frame();
}

// ---- playing the Mac

#define BLOCKED(address, title, kind, turn) \
	"{\"address\":\"" address "\",\"title\":\"" title "\",\"state\":\"live\",\"turn\":" #turn ",\"status_ms\":" #turn \
	",\"labels\":{},\"status\":{\"state\":\"blocked\",\"kind\":\"" kind "\",\"msg\":\"wants " title "\"}}"
#define DONE(address, title, turn) \
	"{\"address\":\"" address "\",\"title\":\"" title "\",\"state\":\"live\",\"turn\":" #turn ",\"status_ms\":" #turn \
	",\"labels\":{},\"status\":{\"state\":\"done\"}}"

static void list_arrives(const char *terminals)
{
	char line[4000];
	snprintf(line, sizeof line, "{\"id\":%d,\"result\":{\"terminals\":[%s]}}\n", app.pg->list_id, terminals);
	fake_ssh_data(0, line);
}

// An event says something changed, and the app asks for the list.
static void event(void)
{
	fake_ssh_data(1, "{\"method\":\"event\",\"params\":{\"type\":\"created\"}}\n");
	fake.ms += 1000;
	frames(2);
}

static void screen_arrives(const char *text)
{
	static char line[40000];
	snprintf(line, sizeof line, "{\"id\":%d,\"result\":{\"text\":\"%s\"}}\n", app.pg->read_id, text);
	fake_ssh_data(0, line);
	frames(2);
}

static void online(const char *terminals)
{
	launch(true);
	log_in();
	list_arrives(terminals);
	frames(30);                // it asks again now that events are on
	list_arrives(terminals);
	frames(2);
	fake_forget_sent();
}

#define ENTER "\"keys\":[\"enter\"]"

// ---- what a press answers

static void test_answers(void)
{
	online(BLOCKED("t1", "run-tests", "permission", 1));
	check(shows("run-tests") && shows("1 waiting"), "a waiting agent is listed");
	press(kButtonA);
	check(fake_sent("\"terminal\":\"t1\",\"keys\":[\"enter\"]"), "A approves it");
	check(shows("Approving: run-tests"), "and a toast says so");

	online(BLOCKED("t1", "run-tests", "permission", 1));
	press(kButtonB);
	check(fake_sent("\"terminal\":\"t1\",\"keys\":[\"esc\"]"), "B denies it");

	online(BLOCKED("t1", "first", "permission", 1) "," BLOCKED("t2", "second", "permission", 1));
	event();
	list_arrives(BLOCKED("t2", "second", "permission", 1));
	press(kButtonA);
	check(!fake_sent("\"terminal\":\"t2\",\"keys\""), "a press as the agent leaves doesn't answer the next one");

	online(BLOCKED("t1", "run-tests", "permission", 1));
	event();
	list_arrives(BLOCKED("t1", "delete-files", "permission", 2));
	fake.pushed = kButtonA;
	frame();
	frame();
	check(!fake_sent(ENTER), "a press as a request is replaced doesn't answer the new one");
	press(kButtonA);
	check(fake_sent(ENTER), "but the next press does");

	online(BLOCKED("t1", "run-tests", "permission", 1));
	press(kButtonA);
	char refused[200];
	snprintf(refused, sizeof refused, "{\"id\":%d,\"error\":{\"message\":\"no terminal t1\"}}\n", app.pg->keys_id);
	fake_ssh_data(0, refused);
	frame();
	check(shows("Not sent: no terminal t1") && !app.pg->items[0].answered, "a refused answer can be tried again");
}

static void test_screens(void)
{
	static char hundred[2000];
	size_t n = 0;
	for (int i = 0; i < 100; i++) n += (size_t)snprintf(hundred + n, sizeof hundred - n, "line %d\\n", i);

	online(BLOCKED("t1", "run-tests", "permission", 1));
	press(kButtonRight);
	check(shows("Reading the screen"), "right asks for the agent's screen");
	fake.pushed = kButtonA;
	screen_arrives(hundred);
	check(!fake_sent(ENTER), "a press as it arrives doesn't answer it");
	check(shows("line 99 ") && !shows("line 0 "), "it opens at the end");
	press(kButtonUp);
	check(!shows("line 99 "), "and scrolls up from there");
	fake.crank = 2000;
	frame();
	check(shows("line 99 "), "the crank scrolls back, and stops at the end");

	fake_forget_sent();
	event();
	list_arrives(BLOCKED("t1", "delete-files", "permission", 2));
	frames(2);
	press(kButtonA);
	check(!fake_sent(ENTER), "an open screen can't answer a newer request");
	screen_arrives("Delete them?");
	check(shows("Delete them?"), "the newer request's screen replaces it");
	press(kButtonA);
	check(fake_sent(ENTER), "and can be answered");

	online(BLOCKED("t1", "fruit", "question", 1));
	press(kButtonA);
	screen_arrives("Which?\\n❯ 1. Pear\\n  2. Plum\\n  3. Fig\\n");
	check(shows("Pear") && shows("Fig"), "a question shows its options");
	press(kButtonDown);
	press(kButtonDown);
	press(kButtonA);
	check(fake_sent("\"keys\":[\"down\",\"down\",\"enter\"]"), "and the highlighted one is picked");

	online(DONE("t1", "write-docs", 3));
	press(kButtonA);
	screen_arrives("Want me to push it?");
	press(kButtonB);
	check(fake_sent("\"terminal.send\",\"params\":{\"terminal\":\"t1\",\"text\":\"no\"}"), "B says no to a finished agent");
}

// ---- the connection

static void test_connection(void)
{
	launch(true);
	until_opening();
	uint32_t waits[6];
	for (int i = 0; i < 6; i++) {
		fake_opened(NET_READ_TIMEOUT);
		frame();
		if (i == 0) check(shows("Couldn't reach 192.168.1.20: timed out."), "the offline screen says why");
		uint32_t from = fake.ms;
		until_opening();
		waits[i] = (fake.ms - from + 1000) / 5000 * 5;
	}
	check(waits[0] == 5 && waits[1] == 10 && waits[2] == 20 && waits[3] == 30 && waits[5] == 30, "each retry waits longer, up to 30 s");
	fake_opened(NET_READ_TIMEOUT);
	frames(3);
	press(kButtonA);
	frames(2);
	check(fake.open_cb != NULL, "A tries again at once");

	online(BLOCKED("t1", "run-tests", "permission", 1));
	snprintf(app.ssh->error, sizeof app.ssh->error, "login key refused");
	app.ssh->state = SSH_FAILED;
	frames(2);
	check(shows("login key refused"), "the reason SSH failed is shown");

	online(BLOCKED("t1", "run-tests", "permission", 1));
	eventHandler(pd, kEventLock, 0);
	check(!fake.connected, "locking closes the connection");
	fake.ms += 1000;
	eventHandler(pd, kEventUnlock, 0);
	frames(3);
	check(fake.open_cb != NULL && fake.fps > 1, "unlocking connects again, at full speed");

	online(BLOCKED("t1", "run-tests", "permission", 1));
	eventHandler(pd, kEventTerminate, 0);
	frames(3);
	check(app.phase == BROKEN, "frames after terminating don't touch the connection");

	online(BLOCKED("t1", "run-tests", "permission", 1));
	event();
	for (int i = 0; i < 60; i++) {   // 300 KB with no end of line
		static char part[5001];
		memset(part, 'x', sizeof part - 1);
		fake_ssh_data(0, part);
		frame();
	}
	fake_ssh_data(0, "\n");
	frame();
	fake_forget_sent();
	for (int i = 0; i < 20; i++) { fake_ssh_data(1, "{\"method\":\"heartbeat\"}\n"); fake.ms += 1000; frame(); }
	check(fake_sent("terminal.list"), "a reply too long to read doesn't stop the list for good");
}

static void test_setup(void)
{
	launch(false);
	frames(3);
	check(shows("Mac address") && fake.peripherals == kAccelerometer, "with no config, setup shows and gathers noise");
	fake.ms += 60000;
	frames(3);
	check(fake.fps > 1, "and keeps gathering at full speed");

	snprintf(app.form.host, sizeof app.form.host, "192.168.1.20");
	snprintf(app.form.user, sizeof app.form.user, "jdoe");
	snprintf(app.form.password, sizeof app.form.password, "correct-horse");
	app.form.field = F_CONNECT;
	press(kButtonA);
	until_opening();
	fake_opened(NET_OK);
	frame();
	app.ssh->state = SSH_OPEN;
	app.ssh->chan[0] = (ssh_channel){ 0, 1 << 20, 32768, 1 << 20, false };
	fake_ssh_data(0, "ERR hc is not installed on this Mac\n");
	frames(2);
	check(app.phase == SETUP && shows("hc is not installed"), "an error from the setup script is shown on the form");
	check(!app.form.password[0], "and the password is forgotten");
}

// ---- power

static void test_power(void)
{
	online(BLOCKED("t1", "run-tests", "permission", 1));
	check(fake.peripherals == kNone, "the accelerometer is off once connected");
	uint32_t from = fake.ms;
	while (fake.fps > 1 && fake.ms - from < 15000) frame();
	check(fake.fps == 1, "untouched for 10 s, it drops to 1 frame a second");
	int draws = fake.draws, writes = fake.writes;
	for (int s = 0; s < 120; s++) {
		if (s % 15 == 0) fake_ssh_data(1, "{\"method\":\"heartbeat\"}\n");
		frame();
	}
	printf("     2 minutes untouched: %d draws, %d writes\n", fake.draws - draws, fake.writes - writes);
	check(fake.draws - draws <= 8, "untouched, it draws only when something arrives");
	check(fake.writes - writes >= 4 && fake.writes - writes <= 8, "and sends only a keepalive with each heartbeat");

	event();
	draws = fake.draws;
	list_arrives(BLOCKED("t1", "run-tests", "permission", 1) "," BLOCKED("t2", "new-one", "permission", 5));
	frame();
	check(shows("new-one"), "a new agent shows on the next frame");
	press(kButtonDown);
	check(fake.fps > 1, "a press wakes it");

	press(kButtonA);
	check(shows("Approving: new-one"), "a toast shows");
	frames(80);
	check(!shows("Approving: new-one"), "and goes away by itself");
}

int main(void)
{
	test_answers();
	test_screens();
	test_connection();
	test_setup();
	test_power();
	printf("%s\n", failures ? "FAILED" : "all passed");
	return failures != 0;
}
