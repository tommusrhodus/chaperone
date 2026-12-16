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
static int (*lua_update)(lua_State *), (*lua_wants_text)(lua_State *), (*lua_set_text)(lua_State *);
static bool keyboard;             // the keyboard is showing
static const char *typed;         // the text argument of the Lua call being made, or NULL for nil
static int asked_for, returned;   // the last int argument and the last int returned, -1 for nil

static int add_function(int (*f)(lua_State *), const char *name, const char **err)
{
	(void)err;
	if (!strcmp(name, "chaperone.update")) lua_update = f;
	if (!strcmp(name, "chaperone.wantsText")) lua_wants_text = f;
	if (!strcmp(name, "chaperone.setText")) lua_set_text = f;
	return 1;
}
static int get_bool(int i) { (void)i; return keyboard; }
static int get_int(int i) { (void)i; return asked_for; }
static int is_nil(int i) { (void)i; return typed == NULL; }
static const char *get_string(int i) { (void)i; return typed; }
static void push_nil(void) { returned = -1; }
static void push_int(int v) { returned = v; }
static void push_string(const char *s) { (void)s; }

static void frame(void)
{
	lua_update(L);
	fake.pushed = 0;
	fake.ms += (uint32_t)(1000 / fake.fps);
}

static void frames(int n) { while (n-- > 0) frame(); }
static void press(PDButtons b) { fake.pushed = b; frame(); }
static void settle(void) { frame(); fake.ms += 500; frame(); }   // a person has seen what changed

// Whether the app asked for the keyboard, for this field. If so it's opened.
static bool opens_keyboard(int field)
{
	returned = -1;
	lua_wants_text(L);
	keyboard = returned == field;
	return keyboard;
}

// The keyboard closes: text for OK, NULL if cancelled.
static void type(int field, const char *text)
{
	asked_for = field;
	typed = text;
	lua_set_text(L);
	typed = NULL;
	keyboard = false;
	settle();
}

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

static bool launched_before;   // there's a "seen" file

static void launch(bool set_up)
{
	static struct playdate_lua lua;
	lua.addFunction = add_function;
	lua.getArgBool = get_bool;
	lua.getArgInt = get_int;
	lua.getArgString = get_string;
	lua.argIsNil = is_nil;
	lua.pushNil = push_nil;
	lua.pushInt = push_int;
	lua.pushString = push_string;
	keyboard = false;
	typed = NULL;
	PlaydateAPI *api = fake_start();
	api->lua = &lua;
	memset(&app, 0, sizeof app);
	if (set_up) {
		static const uint8_t seed[32] = { 1 };
		fake_file("config.txt", CONFIG, sizeof CONFIG - 1);
		fake_file("rng.seed", seed, sizeof seed);
	}
	if (launched_before) fake_file("seen", "1", 1);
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

// status_ms is AGO seconds before the fake clock's start.
#define START_MS ((unsigned long long)(FAKE_EPOCH + 946684800ull) * 1000)
#define AGENT "{\"address\":\"%s\",\"title\":\"%s\",\"state\":\"live\",\"turn\":%d,\"status_ms\":%llu," \
              "\"cwd\":\"/Users/jdoe/shop\",\"labels\":{},\"status\":{\"state\":\"%s\",\"kind\":\"%s\",\"msg\":\"%s\"}}"

// One agent's JSON. Up to eight can be in use at once.
static const char *agent(const char *address, const char *title, int turn, int ago, const char *state, const char *kind, const char *msg)
{
	static char text[8][900];
	static int next;
	char *t = text[next++ % 8];
	snprintf(t, sizeof text[0], AGENT, address, title, turn, START_MS - (unsigned long long)ago * 1000, state, kind, msg);
	return t;
}
// Asks to run a short command, all of which fits its row.
static const char *runs(const char *address, const char *title, int ago) { return agent(address, title, 1, ago, "blocked", "permission", "approve Bash: make test"); }
static const char *asks(const char *address, const char *title, int ago) { return agent(address, title, 1, ago, "blocked", "question", "answer: Which fruit? (Pear · Plum · Fig)"); }
static const char *done(const char *address, const char *title, int turn) { return agent(address, title, turn, 60, "done", "", ""); }

static void list_of(const char *const *agents)
{
	char line[8000];
	int n = snprintf(line, sizeof line, "{\"id\":%d,\"result\":{\"terminals\":[", app.pg->list_id);
	for (int i = 0; agents[i]; i++) n += snprintf(line + n, sizeof line - (size_t)n, "%s%s", i ? "," : "", agents[i]);
	snprintf(line + n, sizeof line - (size_t)n, "]}}\n");
	fake_ssh_data(0, line);
}
#define list_arrives(...) list_of((const char *const[]){ __VA_ARGS__, NULL })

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

static void online_with(const char *const *agents)
{
	launch(true);
	log_in();
	list_of(agents);
	frames(30);                // it asks again now that events are on
	list_of(agents);
	settle();
	fake_forget_sent();
}
#define online(...) online_with((const char *const[]){ __VA_ARGS__, NULL })

// What has arrived changes the agents to these.
#define changes_to(...) do { event(); list_arrives(__VA_ARGS__); settle(); } while (0)

#define ENTER "\"keys\":[\"enter\"]"

// ---- what a press answers

#define KEYS(address, key) "\"terminal\":\"" address "\",\"keys\":[\"" key "\"]"
#define ANY_ANSWER() (fake_sent("terminal.keys") || fake_sent("terminal.send"))

static void wait_ms(int ms) { for (uint32_t from = fake.ms; fake.ms - from < (uint32_t)ms; ) frame(); }

static void test_answers(void)
{
	online(runs("t1", "run-tests", 9));
	check(shows("run-tests") && shows("1 waiting") && shows("RUN") && shows("make test"), "a waiting agent is listed, with what it wants to run");
	check(shows("Approve") && shows("Deny"), "and the footer says what A and B do");
	press(kButtonA);
	check(shows("Approving run-tests") && shows("Undo") && shows("sending"), "A shows a toast, and can be undone");
	check(!ANY_ANSWER(), "nothing is sent yet");
	wait_ms(2100);
	check(fake_sent(KEYS("t1", "enter")), "after 2 s the approval is sent");
	check(shows("answered"), "and the row says so");
	fake_forget_sent();
	wait_ms(5000);
	check(!ANY_ANSWER(), "once");

	online(runs("t1", "run-tests", 9));
	press(kButtonB);
	wait_ms(2100);
	check(fake_sent(KEYS("t1", "esc")), "B denies it");

	online(runs("t1", "first", 9), runs("t2", "second", 8));
	event();
	list_arrives(runs("t2", "second", 8));
	press(kButtonA);
	press(kButtonA);
	wait_ms(3000);
	check(!ANY_ANSWER(), "a press as the agent leaves doesn't answer the next one");

	online(runs("t1", "run-tests", 9));
	event();
	list_arrives(runs("t1", "delete-files", 1));
	press(kButtonA);
	press(kButtonA);
	wait_ms(3000);
	check(!ANY_ANSWER(), "a press as a request is replaced doesn't answer the new one");
	press(kButtonA);
	wait_ms(2100);
	check(fake_sent(KEYS("t1", "enter")), "but a later press does");

	online(runs("t1", "run-tests", 9));
	press(kButtonA);
	wait_ms(2100);
	char refused[200];
	snprintf(refused, sizeof refused, "{\"id\":%d,\"error\":{\"message\":\"not_found\",\"data\":{\"kind\":\"not_found\"}}}\n", app.pg->keys_id);
	fake_ssh_data(0, refused);
	settle();
	check(shows("Not sent. run-tests has gone.") && !app.pg->items[0].answered, "a refused answer says so, and can be tried again");
}

static void test_undo(void)
{
	online(runs("t1", "run-tests", 9));
	press(kButtonA);
	settle();
	press(kButtonB);
	check(!shows("sending") && shows("Approve"), "B within 2 s puts the row back");
	wait_ms(5000);
	check(!ANY_ANSWER(), "and nothing is sent, not even a denial");

	online(runs("t1", "first", 9), runs("t2", "second", 8));
	press(kButtonA);
	press(kButtonDown);
	press(kButtonA);
	check(fake_sent(KEYS("t1", "enter")) && !fake_sent("\"t2\""), "answering another row sends the first at once");
	wait_ms(2100);
	check(fake_sent(KEYS("t2", "enter")), "then the second in its turn");

	online(runs("t1", "first", 9), runs("t2", "second", 8));
	press(kButtonA);
	press(kButtonDown);
	press(kButtonRight);
	check(fake_sent(KEYS("t1", "enter")) && fake_sent("terminal.read"), "opening a screen sends it first too");
	check(!strcmp(app.peek.of, "t2"), "and opens the row that was picked, though the list moved");

	// The undo ends as B goes down: that B mustn't deny the row.
	online(runs("t1", "first", 9), runs("t2", "second", 8));
	press(kButtonA);
	press(kButtonDown);
	while (app.pg->held.on) frame();
	press(kButtonB);
	wait_ms(3000);
	check(!fake_sent(KEYS("t2", "esc")), "B just too late to undo doesn't deny the selected row");

	online(runs("t1", "run-tests", 9));
	press(kButtonA);
	event();
	list_arrives(runs("t1", "delete-files", 1));
	wait_ms(3000);
	check(!ANY_ANSWER() && shows("Not sent. run-tests has moved on."), "an answer isn't sent to a request that replaced its own");

	online(runs("t1", "run-tests", 9));
	press(kButtonA);
	eventHandler(pd, kEventPause, 0);
	check(fake_sent(KEYS("t1", "enter")), "opening the Playdate's menu sends it first");

	online(runs("t1", "run-tests", 9));
	press(kButtonA);
	eventHandler(pd, kEventLock, 0);
	frame();
	check(!ANY_ANSWER() && shows("Your last answer wasn't sent."), "locking drops it, and says so");
}

static void test_list(void)
{
	online(agent("t1", "signs-in", 1, 900, "blocked", "auth", ""), done("t2", "finished-one", 3), runs("t3", "short-wait", 45), runs("t4", "long-wait", 400));
	static const char *const order[] = { "t4", "t3", "t1", "t2" };
	bool in_order = app.pg->count == 4;
	for (int i = 0; i < 4; i++) in_order = in_order && !strcmp(app.pg->items[i].address, order[i]);
	check(in_order, "longest wait first, then sign-ins, then finished ones");
	check(shows("6m") && shows("40s") && shows("2 waiting"), "rows show the wait, and the pill leaves out the rest");
	check(!shows("t3") && !shows("t4"), "no terminal ids");
	press(kButtonA);
	wait_ms(2100);
	check(shows("1 waiting") && !strcmp(app.pg->items[3].address, "t4"), "an answered row isn't counted, and goes to the bottom");

	online(agent("t1", "signs-in", 1, 900, "blocked", "auth", ""));
	check(shows("Nothing to answer here") && !shows("Approve") && !shows("Deny"), "a sign-in row offers nothing to press");
	press(kButtonA);
	press(kButtonB);
	wait_ms(3000);
	check(!ANY_ANSWER() && !app.peek.open, "and ignores both buttons");

	online(agent("t1", "edits", 1, 9, "blocked", "permission", "approve Write: /Users/jdoe/shop/src/settings/ThemeToggle.tsx"));
	check(shows("WRITE") && shows("src/settings/ThemeToggle.tsx") && !shows("/Users/jdoe"), "a path is shown from the agent's folder");

	// Requests that can't be approved from the list, since they aren't all there.
	static const char *const unread[][2] = {
		{ "approve Bash: npm install --save-dev typescript@latest eslint@latest prettier@latest vitest@latest && npm test", "a long command" },
		{ "approve Bash: rm -rf build/o…", "a command herdr cut short" },
		{ "trust this folder", "a request in no known form" },
		{ "", "a request with no message" },
	};
	for (int i = 0; i < 4; i++) {
		char what[100];
		online(agent("t1", "run-tests", 1, 9, "blocked", "permission", unread[i][0]));
		bool review = shows("Review") && shows("Deny");
		press(kButtonA);
		wait_ms(3000);
		snprintf(what, sizeof what, "%s is opened by A, not approved", unread[i][1]);
		check(review && app.peek.open && !ANY_ANSWER(), what);
	}
	online(agent("t1", "run-tests", 1, 9, "blocked", "permission", unread[0][0]));
	press(kButtonB);
	wait_ms(2100);
	check(fake_sent(KEYS("t1", "esc")), "B still denies those");

	// The Playdate's clock is an hour fast.
	online(runs("t1", "old", 3600));
	char now_ms[900];
	changes_to(runs("t1", "old", 3600), runs("t2", "new", 3600 - (int)(fake.ms / 1000)));
	(void)now_ms;
	check(shows("0s"), "an agent that has just started waiting shows no wait, whatever the clocks say");
}

static void test_screens(void)
{
	static char hundred[2000];
	size_t n = 0;
	for (int i = 0; i < 100; i++) n += (size_t)snprintf(hundred + n, sizeof hundred - n, "line %d\\n", i);

	online(runs("t1", "run-tests", 9));
	press(kButtonRight);
	check(shows("Reading the screen"), "right asks for the agent's screen");
	fake.pushed = kButtonA;
	screen_arrives(hundred);
	press(kButtonA);
	wait_ms(3000);
	check(!ANY_ANSWER(), "a press as it arrives doesn't answer it");
	check(shows("line 99 ") && !shows("line 0 "), "it opens at the end");
	press(kButtonUp);
	check(!shows("line 99 "), "and scrolls up from there");
	fake.crank = 2000;
	frame();
	check(shows("line 99 "), "the crank scrolls back, and stops at the end");

	event();
	list_arrives(runs("t1", "delete-files", 1));
	frames(2);
	press(kButtonA);
	wait_ms(3000);
	check(!ANY_ANSWER(), "an open screen can't answer a newer request");
	screen_arrives("Delete them?");
	settle();
	check(shows("Delete them?"), "the newer request's screen replaces it");
	press(kButtonA);
	wait_ms(2100);
	check(fake_sent(KEYS("t1", "enter")), "and can be answered");

	online(asks("t1", "fruit", 9));
	check(shows("Which fruit?") && shows("3 options") && !shows("Pear"), "a question's row has the question and how many answers");
	press(kButtonA);
	screen_arrives("Which?\\n❯ 1. Pear\\n  2. Plum\\n  3. Fig\\n");
	settle();
	check(shows("Pear") && shows("Fig"), "a question shows its options");
	press(kButtonDown);
	press(kButtonDown);
	press(kButtonA);
	wait_ms(2100);
	check(fake_sent("\"keys\":[\"down\",\"down\",\"enter\"]"), "and the highlighted one is picked");

	// Enter alone would pick "No, exit" here.
	online(agent("t1", "new-folder", 1, 9, "blocked", "permission", "trust this folder"));
	press(kButtonA);
	screen_arrives("Is this a folder you trust?\\n\\n ❯ No, exit\\n   Yes, I trust this folder\\n\\n Enter to confirm · Esc to cancel\\n");
	settle();
	check(shows("No, exit") && shows("Yes, I trust this folder") && shows("Choose"), "a menu without numbers can be picked from");
	press(kButtonDown);
	press(kButtonA);
	wait_ms(2100);
	check(fake_sent("\"keys\":[\"down\",\"enter\"]"), "including its second option");

	online(runs("t1", "run-tests", 9));
	press(kButtonRight);
	screen_arrives("Run it?");
	settle();
	press(kButtonLeft);
	check(!app.peek.open, "left goes back");
	press(kButtonRight);
	screen_arrives("Run it?");
	settle();
	changes_to(runs("t2", "other", 8));
	check(shows("run-tests") && shows("moved on") && shows("Answered somewhere else."), "a screen keeps its agent's name after it's answered elsewhere");
}

#define TURN_SCREEN "Want me to push it?\\n────────────\\n❯ %s\\n────────────\\n"

static void open_turn(const char *suggestion)
{
	char screen[300];
	online(done("t1", "write-docs", 3));
	press(kButtonA);
	snprintf(screen, sizeof screen, TURN_SCREEN, suggestion);
	screen_arrives(screen);
	settle();
}

#define SENT(text) "\"terminal.send\",\"params\":{\"terminal\":\"t1\",\"text\":\"" text "\""

static void test_replies(void)
{
	open_turn("");
	check(shows("1 Yes 2 No 3 Type something") && app.peek.pick == 0, "a finished turn lists replies, with Yes picked");
	press(kButtonRight);
	wait_ms(3000);
	check(!ANY_ANSWER() && app.peek.open, "right sends nothing");
	press(kButtonA);
	wait_ms(2100);
	check(fake_sent(SENT("yes")), "A sends the picked one");

	open_turn("");
	press(kButtonDown);
	press(kButtonA);
	wait_ms(2100);
	check(fake_sent(SENT("no")), "No is sent only when picked");

#define READ_TURN_3 "\"terminal.label\",\"params\":{\"terminal\":\"t1\",\"labels\":{\"herdr.seen\":\"3\"}}"
	open_turn("");
	check(shows("Dismiss"), "B offers to dismiss it");
	press(kButtonB);
	wait_ms(2100);
	check(fake_sent(READ_TURN_3) && !ANY_ANSWER(), "which marks the turn as read and types nothing");

	online(done("t1", "write-docs", 3));
	press(kButtonB);
	check(shows("Dismissing write-docs") && shows("Undo"), "B on the list dismisses it too");
	press(kButtonB);
	wait_ms(3000);
	check(!fake_sent("terminal.label"), "and can be undone");

	open_turn("push it and open a PR");
	check(shows("3 push it and open a PR suggested 4 Type something"), "a suggested reply is one of them");
	press(kButtonDown);
	press(kButtonDown);
	press(kButtonA);
	wait_ms(2100);
	check(ANY_ANSWER() && !fake_sent(SENT("yes")), "and can be sent");

	open_turn("");
	press(kButtonDown);
	press(kButtonDown);
	press(kButtonA);
	check(opens_keyboard(F_REPLY) && !ANY_ANSWER(), "Type something opens the keyboard");
	type(F_REPLY, NULL);
	wait_ms(3000);
	check(!ANY_ANSWER() && app.peek.open, "cancelling it sends nothing");
	press(kButtonA);
	opens_keyboard(F_REPLY);
	type(F_REPLY, "say \"hi\" first");
	check(shows("Sending: say \"hi\" first"), "OK sends what was typed");
	wait_ms(2100);
	check(fake_sent(SENT("say \\\"hi\\\" first")), "after the same 2 s");

	open_turn("");
	press(kButtonDown);
	press(kButtonDown);
	press(kButtonA);
	opens_keyboard(F_REPLY);
	changes_to(done("t1", "write-docs", 4));
	type(F_REPLY, "yes to that");
	wait_ms(3000);
	check(!ANY_ANSWER(), "a reply typed to an earlier turn isn't sent to a newer one");
}

static void test_menu(void)
{
	online(runs("t1", "run-tests", 9));
	check(fake.menu_items == 3 && !strcmp(fake.menu[0].title, "change mac") && !strcmp(fake.menu[1].title, "sounds") &&
	      !strcmp(fake.menu[2].title, "stay awake"), "the Playdate's menu has three items");
	check(fake.stays_awake, "connected, it doesn't lock by itself");
	fake_menu("stay awake");
	frame();
	check(!fake.stays_awake, "unless that's switched off");
	eventHandler(pd, kEventPause, 0);

	int notes = fake.notes;
	changes_to(runs("t1", "run-tests", 9), runs("t2", "other", 8));
	check(fake.notes > notes, "a new request makes a sound");
	notes = fake.notes;
	changes_to(runs("t1", "run-tests", 9), runs("t2", "other", 8), done("t3", "finished", 2));
	check(fake.notes == notes, "a finished turn doesn't");
	fake_menu("sounds");
	changes_to(runs("t1", "run-tests", 9), runs("t2", "other", 8), runs("t4", "another", 7));
	check(fake.notes == notes, "nor does anything with sounds off");
	fake_file_data prefs = { 0 };
	for (int i = 0; i < 8; i++) if (!strcmp(fake.files[i].name, "prefs.txt")) prefs = fake.files[i];
	check(!strcmp((char *)prefs.data, "sounds=0\nawake=0\n"), "both switches are saved");

	online(runs("t1", "run-tests", 9));
	eventHandler(pd, kEventLock, 0);
	frame();
	check(!fake.stays_awake, "not connected, it can lock by itself");

	online(runs("t1", "run-tests", 9));
	fake.docked = true;
	press(kButtonRight);
	screen_arrives("short");
	settle();
	check(returned == -1, "no crank hint when everything fits");
	static char tall[600];
	tall[0] = 0;
	for (int i = 0; i < 40; i++) strcat(tall, "line\\n");
	press(kButtonLeft);
	press(kButtonRight);
	screen_arrives(tall);
	check(returned > 0, "a hint to use the crank when there's more to read");
	fake.docked = false;
	frame();
	check(returned == -1, "but not with the crank out");
	fake.docked = true;
	frames(2);
	bool back = returned > 0;
	wait_ms(4500);
	check(back && returned == -1, "nor for long, as it covers some text");

	online(runs("t1", "run-tests", 9));
	fake_menu("change mac");
	frames(2);
	check(app.phase == SETUP && shows("192.168.1.20") && shows("jdoe") && !fake.connected, "change mac opens the form with what's known");
	press(kButtonB);
	until_opening();
	check(fake.open_cb != NULL, "and B goes back to the saved connection");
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
		if (i == 0) check(shows("Can't find 192.168.1.20") && shows("Timed out. Is the Mac awake?") && shows("Trying again in 5 s") && shows("Network allowed") && shows("Find Herdr"), "the checklist says which step failed and why, with the others around it");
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

	online(runs("t1", "run-tests", 9));
	snprintf(app.ssh->error, sizeof app.ssh->error, "login key refused");
	app.ssh->state = SSH_FAILED;
	frames(2);
	check(shows("login key refused"), "the reason SSH failed is shown");

	online(runs("t1", "run-tests", 9));
	eventHandler(pd, kEventLock, 0);
	check(!fake.connected, "locking closes the connection");
	fake.ms += 1000;
	eventHandler(pd, kEventUnlock, 0);
	frames(3);
	check(fake.open_cb != NULL && fake.fps > 1, "unlocking connects again, at full speed");

	online(runs("t1", "run-tests", 9));
	eventHandler(pd, kEventTerminate, 0);
	frames(3);
	check(app.phase == BROKEN, "frames after terminating don't touch the connection");

	online(runs("t1", "run-tests", 9));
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

static void until_host_key(void)
{
	until_opening();
	fake_opened(NET_OK);
	frame();
	app.ssh->state = SSH_HOSTKEY;
	settle();
}

static void test_setup(void)
{
	launch(false);
	frames(3);
	check(shows("First, on your Mac") && shows("Turn on Remote Login"), "the first launch says what the Mac needs");
	press(kButtonA);
	check(shows("Your Mac") && shows("Mac user name") && shows("Password") && fake.peripherals == kAccelerometer, "then setup shows and gathers noise");
	fake.ms += 60000;
	frames(3);
	check(fake.fps > 1, "and keeps gathering at full speed");

	for (int i = 0; i < 5; i++) press(kButtonDown);
	check(app.form.field == F_PASSWORD, "Connect can't be reached with nothing filled in");
	press(kButtonUp);
	press(kButtonUp);
	press(kButtonA);
	check(app.form.dial.open && app.form.dial.part == 3 && shows("Crank to change the black part"), "A on the address opens the dial, on its last part");
	fake.crank = 30 * 3;
	frame();
	press(kButtonUp);
	check(app.form.dial.value[3] == 5 && app.form.dial.value[2] == 1, "the crank and up change only that part");
	fake.crank = 30 * 400;
	frame();
	check(app.form.dial.value[3] == 255, "up to 255");
	fake.crank = -30 * 400;
	frame();
	press(kButtonDown);
	check(app.form.dial.value[3] == 0, "and down to 0");
	for (int i = 0; i < 20; i++) press(kButtonUp);
	press(kButtonB);
	check(opens_keyboard(F_HOST) && !strcmp(app.form.host, "192.168.1.20"), "B opens the keyboard, with the address so far");
	type(F_HOST, "192.168.1.20");
	check(app.form.field == F_USER, "OK moves on to the next field");
	press(kButtonA);
	opens_keyboard(F_USER);
	type(F_USER, "jdoe");
	press(kButtonA);
	opens_keyboard(F_PASSWORD);
	type(F_PASSWORD, "correct-horse");
	check(app.form.field == F_CONNECT, "with all three filled in, Connect is next");

	press(kButtonA);
	until_opening();
	fake_opened(NET_READ_TIMEOUT);
	settle();
	check(app.phase == DOWN && shows("Change Mac"), "a Mac that can't be found is tried again");
	press(kButtonB);
	check(app.phase == SETUP && app.form.password[0] && shows("192.168.1.20"), "or B goes back with the fields kept");
	press(kButtonA);
	until_host_key();
	check(shows("Is this your Mac?") && shows("+----[SHA256]-----+"), "the fingerprint is shown as a picture");
	fake.closed_cb((TCPConnection *)&fake, NET_CONNECTION_CLOSED);
	settle();
	check(shows("Timed out") && shows("Try again") && app.form.password[0], "if the Mac gives up waiting, A tries again");
	press(kButtonA);
	until_host_key();
	press(kButtonB);
	check(app.phase == SETUP && shows("Not your Mac?"), "B at the fingerprint goes back to the form");
	press(kButtonA);
	until_host_key();
	crypto_wipe(app.form.password, sizeof app.form.password);   // as accepting the key does
	app.ssh->state = SSH_OPEN;
	app.ssh->chan[0] = (ssh_channel){ 0, 1 << 20, 32768, 1 << 20, false };
	fake_ssh_data(0, "ERR hc is not installed on this Mac\n");
	settle();
	check(app.phase == SETUP && shows("hc is not installed") && app.form.field == F_PASSWORD, "an error from the setup script is shown on the form");

	launched_before = true;
	launch(false);
	frames(2);
	check(!shows("First, on your Mac") && shows("Mac user name"), "the first screen isn't shown twice");
}

// ---- power

static void test_power(void)
{
	online(runs("t1", "run-tests", 9));
	check(fake.peripherals == kNone, "the accelerometer is off once connected");
	uint32_t from = fake.ms;
	while (fake.fps > 1 && fake.ms - from < 15000) frame();
	check(fake.fps == 1, "untouched for 10 s, it drops to 1 frame a second");
	press(kButtonUp);
	from = fake.ms;
	for (int i = 0; fake.fps > 1 && fake.ms - from < 15000; i++) { fake.crank = i % 2 ? 0.4f : -0.4f; frame(); }
	check(fake.fps == 1, "and a crank that only wavers doesn't stop it");
	fake.crank = 10;
	frame();
	check(fake.fps > 1, "but turning it wakes it");
	while (fake.fps > 1) frame();
	int draws = fake.draws, writes = fake.writes;
	for (int s = 0; s < 120; s++) {
		if (s % 15 == 0) fake_ssh_data(1, "{\"method\":\"heartbeat\"}\n");
		frame();
	}
	printf("     2 minutes untouched: %d draws, %d writes\n", fake.draws - draws, fake.writes - writes);
	check(fake.draws - draws <= 14, "untouched, it draws only when something arrives or a waiting time changes");
	check(fake.writes - writes >= 4 && fake.writes - writes <= 8, "and sends only a keepalive with each heartbeat");

	event();
	draws = fake.draws;
	list_arrives(runs("t1", "run-tests", 9), runs("t2", "new-one", 5));
	frame();
	check(shows("new-one"), "a new agent shows on the next frame");
	press(kButtonDown);
	check(fake.fps > 1, "a press wakes it");
	settle();

	press(kButtonA);
	check(shows("Approving new-one"), "a toast shows");
	frames(80);
	check(!shows("Approving new-one"), "and goes away by itself");
}

int main(void)
{
	test_answers();
	test_undo();
	test_list();
	test_screens();
	test_replies();
	test_menu();
	test_connection();
	test_setup();
	test_power();
	printf("%s\n", failures ? "FAILED" : "all passed");
	return failures != 0;
}
