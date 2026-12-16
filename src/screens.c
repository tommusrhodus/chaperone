// The list of agents, the connection checklist, and the choice of screen.
// Setup's screens are in setup.c, and an agent's own in peek.c.
#include "draw.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------- the list

int find_item(const char *address)
{
	for (int i = 0; i < app.pg->count; i++)
		if (strcmp(app.pg->items[i].address, address) == 0) return i;
	return -1;
}

bool is_question(const pager_item *it) { return !strcmp(it->kind, "question"); }
bool is_auth(const pager_item *it) { return !strcmp(it->kind, "auth"); }

#define ROW_H      44
#define ANSWERED_H 24                   // an answered one is a single line
#define TEXT_X     34
#define DETAIL_W   (W - 22 - TEXT_X)    // fits beside the scroll bar too

static bool sending(const pager_item *it) { return pager_holds(app.pg, it); }
static bool one_line(const pager_item *it) { return it->answered && !sending(it); }

// What a tool does, for its chip.
static const char *verb(const char *tool)
{
	static const char *known[][2] = { { "Bash", "RUN" }, { "Update", "EDIT" } };
	for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
		if (!strcmp(tool, known[i][0])) return known[i][1];
	static char upper[16];
	size_t n = 0;
	for (; tool[n] && n + 1 < sizeof upper; n++) upper[n] = (char)toupper((unsigned char)tool[n]);
	upper[n] = 0;
	return upper;
}

static const char *detail_of(const pager_item *it, bool selected)
{
	if (is_auth(it)) return selected ? "Signed out. Sign in on the Mac to carry on." : "Sign in on the Mac";
	if (it->msg[0]) return it->msg;
	if (it->finished) return "Finished its turn.";
	if (is_question(it)) return "Has a question for you.";
	return "Wants your permission to go on.";
}

// A command or a path is set in the mono font, after its chip; the rest is prose.
static LCDFont *detail_font(const pager_item *it) { return it->tool[0] ? font.mono : font.small; }
static int detail_indent(const pager_item *it) { return it->tool[0] ? chip_width(verb(it->tool)) + 5 : 0; }

// A request that isn't all on its row, or isn't in a form we know, is read
// before it's answered.
bool needs_review(const pager_item *it)
{
	return !it->tool[0] || it->cut || !fits_lines(font.mono, it->msg, DETAIL_W - detail_indent(it), 2);
}

static int row_height(const pager_item *it, bool selected)
{
	if (one_line(it)) return ANSWERED_H;
	if (!selected) return ROW_H;
	return 24 + PITCH * count_lines(detail_font(it), detail_of(it, true), DETAIL_W - detail_indent(it), 2) + 5;
}

static int rows_height(int a, int b, int sel)   // of rows a to b, not counting b
{
	int h = 0;
	for (int i = a; i < b; i++) h += row_height(&app.pg->items[i], i == sel);
	return h;
}

// How long an agent has waited, as "40s", "6m" or "2h", and how soon that
// will read differently.
static void waited(const pager_item *it, char out[12], uint32_t *changes_in)
{
	unsigned ms;
	uint64_t since_2000 = pd->system->getSecondsSinceEpoch(&ms);
	int64_t clock = (int64_t)(since_2000 + EPOCH_2000) * 1000 + ms - app.list.clock_ahead;
	int64_t s = (clock - (int64_t)it->status_ms) / 1000;
	if (s < 0) s = 0;
	int64_t step = s < 60 ? 10 : s < 3600 ? 60 : 3600;   // seconds go up in tens, to draw less
	if (s < 60) snprintf(out, 12, "%ds", (int)(s - s % 10));
	else if (s < 3600) snprintf(out, 12, "%dm", (int)(s / 60));
	else snprintf(out, 12, "%dh", (int)(s / 3600 > 999 ? 999 : s / 3600));
	*changes_in = (uint32_t)(step - s % step) * 1000;
}

static void draw_row(const pager_item *it, int y, int h, bool selected, int right)
{
	bool solid = selected && !it->answered;
	LCDColor c = solid ? kColorWhite : kColorBlack;
	if (solid) pd->graphics->fillRoundRect(4, y, right - 4, h - 2, 7, kColorBlack);
	else if (selected || sending(it)) pd->graphics->drawRoundRect(4, y, right - 4, h - 2, 7, 1, kColorBlack);
	else pd->graphics->drawLine(8, y + h - 1, right - 4, y + h - 1, 1, GRAY);

	char side[16] = "";
	uint32_t changes_in;
	if (sending(it)) snprintf(side, sizeof side, "sending");
	else if (it->answered) snprintf(side, sizeof side, "answered");
	else if (selected && it->options) snprintf(side, sizeof side, "%d options", it->options);
	else if (!is_auth(it)) { waited(it, side, &changes_in); redraw_in(changes_in); }
	int tr = right - 10, sw = width_of(font.tiny, side);
	draw_text(font.tiny, side, tr - sw, y + 5, c);
	icon_kind(it, 12, y + 4, c);
	draw_line(one_line(it) ? font.small : font.bold, pager_name(it), TEXT_X, y + 1, tr - sw - 10 - TEXT_X, c);
	if (one_line(it)) return;

	int x = TEXT_X + detail_indent(it), dy = y + 21;
	if (it->tool[0]) draw_chip(verb(it->tool), TEXT_X, dy + 2, c);
	// Roobert's baseline is 17 px down its cell; put the mono font's there too.
	if (it->tool[0]) dy += 17 - MONO_ASCENT;
	const char *detail = detail_of(it, selected);
	if (selected) draw_para(detail_font(it), detail, x, dy, TEXT_X + DETAIL_W - x, 2, c, kAlignTextLeft);
	else draw_line(detail_font(it), detail, x, dy, tr - x, c);
}

static void draw_empty_list(void)
{
	bool none = app.pg->agents == 0;
	icon_mug(W / 2, 54, kColorBlack);
	draw_centred(font.big, none ? "No agents running" : "Nobody's waiting", W / 2, 112, kColorBlack);
	char detail[96];
	if (none) snprintf(detail, sizeof detail, "Start one in Herdr and it shows up here.");
	else snprintf(detail, sizeof detail, "Watching %d agent%s. Any that need an answer show up here.",
	              app.pg->agents, app.pg->agents == 1 ? "" : "s");
	draw_para(font.small, detail, W / 2, 146, W - 40, 2, kColorBlack, kAlignTextCenter);
	draw_footer((legend){0});
}

static void draw_list(void)
{
	pager *p = app.pg;
	int waiting = 0;
	for (int i = 0; i < p->count; i++) waiting += pager_needs_answer(&p->items[i]);
	char label[32], pill[32];
	snprintf(label, sizeof label, "%d agent%s", p->agents, p->agents == 1 ? "" : "s");
	snprintf(pill, sizeof pill, "%d waiting", waiting);
	draw_header("Chaperone", label, waiting ? pill : NULL, PILL_BLACK);
	if (p->count == 0) { draw_empty_list(); return; }

	int sel = find_item(app.list.selected);
	if (sel < 0) sel = 0;
	const pager_item *it = &p->items[sel];

	// Scroll so the selected row fits, then fill the space below.
	int area = LIST_BOTTOM - LIST_Y, *top = &app.list.top;
	if (*top > sel) *top = sel;
	while (*top < sel && rows_height(*top, sel + 1, sel) > area) ++*top;
	while (*top > 0 && rows_height(*top - 1, p->count, sel) <= area) --*top;
	int all = rows_height(0, p->count, sel);
	bool scrolls = all > area;

	pd->graphics->setClipRect(0, LIST_Y, W, area);
	int y = LIST_Y + 2;
	for (int i = *top; i < p->count && y < LIST_BOTTOM; i++) {
		int h = row_height(&p->items[i], i == sel);
		draw_row(&p->items[i], y, h, i == sel, scrolls ? W - 8 : W - 4);
		y += h;
	}
	pd->graphics->clearClipRect();
	if (scrolls) scroll_bar(W - 4, LIST_Y + 2, area - 4, (area - 4) * area / all, sel, p->count - 1, kColorBlack);

	legend l = { .arrow = 'R', .arrow_does = "Screen" };
	if (it->answered || is_auth(it)) l.text = "Nothing to answer here";
	else if (it->finished) { l.a = "Reply"; l.b = "Dismiss"; }
	else if (is_question(it)) { l.a = "Options"; l.b = "Dismiss"; }
	else { l.a = needs_review(it) ? "Review" : "Approve"; l.b = "Deny"; }
	draw_footer(l);
}

// ---------------------------------------------------------------- connecting

static int current_step(void)
{
	switch (app.phase) {
	case DOWN:    return app.link.failed;
	case OPENING: return STEP_FIND;
	case RUNNING: return app.ssh->state < SSH_OPEN ? STEP_SIGN_IN : STEP_HERDR;
	default:      return STEP_NETWORK;
	}
}

// Four steps, ticked off as they're done. One that failed says why, and when
// it'll be tried again.
static void draw_checklist(void)
{
	bool down = app.phase == DOWN;
	int at = current_step();
	draw_header("Chaperone", down ? "Offline" : "Connecting", NULL, PILL_BLACK);

	char find[160], found[160];
	snprintf(find, sizeof find, "Find %s", app.cfg.host);
	snprintf(found, sizeof found, "Found %s", app.cfg.host);
	const char *pending[] = { "Allow network access", find, "Sign in", "Find Herdr" };
	const char *active[] = { app.phase == ASKING ? "Waiting for network permission…" : "Starting…", "Looking for your Mac…",
	                         "Signing in…", "Finding Herdr…" };
	const char *done[] = { "Network allowed", found, "Signed in", "" };
	const char *under = down ? app.message
	                  : app.phase == ASKING ? "Chaperone needs it to reach your Mac."
	                  : app.link.pairing && at == STEP_SIGN_IN ? "Adding this Playdate's key. Password used once." : NULL;

	enum { X = 36, WIDE = W - X - 46 };
	int lines = !under ? 0 : down ? count_lines(font.small, under, WIDE, 3) : 1;
	int extra = down ? lines * PITCH + (app.link.retry_wait ? 18 : 0) : lines * 15;
	int y = HEAD_H + (FOOT_Y - HEAD_H - STEP_COUNT * 28 - extra) / 2 + 3;
	for (int i = 0; i < STEP_COUNT; i++) {
		if (i < at) {
			icon_tick(X, y + 2, kColorBlack);
			draw_line(font.small, done[i], X + 24, y, WIDE, kColorBlack);
		} else if (i > at) {
			pd->graphics->drawEllipse(X + 2, y + 4, 12, 12, 2, 0, 360, GRAY);
			draw_line(font.small, pending[i], X + 24, y, WIDE, kColorBlack);
		} else if (down) {
			icon_cross(X, y + 2, kColorBlack);
			draw_line(font.bold, app.headline, X + 24, y, WIDE, kColorBlack);
			draw_para(font.small, under, X + 24, y + PITCH + 1, WIDE, 3, kColorBlack, kAlignTextLeft);
			y += lines * PITCH;
			if (app.link.retry_wait) {
				int left = past(app.link.retry_at) ? 0 : (int)(app.link.retry_at - now()), wait = (int)app.link.retry_wait;
				char again[40];
				snprintf(again, sizeof again, "Trying again in %d s", (left + 999) / 1000);
				draw_progress(X + 24, y + PITCH + 8, 90, wait - left, wait);
				draw_text(font.tiny, again, X + 24 + 98, y + PITCH + 4, kColorBlack);
				redraw_in(left % 1000 + 1);
				y += 18;
			}
		} else {
			spinner(X + 8, y + 10, 7);
			draw_line(font.bold, active[i], X + 24, y, WIDE, kColorBlack);
			if (under) { draw_text(font.tiny, under, X + 24, y + PITCH + 1, kColorBlack); y += 15; }
		}
		y += 28;
	}
	if (!down) draw_footer((legend){ .b = "Cancel" });
	else draw_footer((legend){ .a = app.link.retry_wait ? "Try now" : "Try again", .b = "Change Mac" });
}

// Something only a restart or new setup can fix.
static void draw_stopped(void)
{
	draw_header("Chaperone", "Stopped", NULL, PILL_BLACK);
	icon_alert(W / 2, 62, kColorBlack);
	draw_centred(font.big, "Chaperone stopped", W / 2, 114, kColorBlack);
	draw_para(font.small, app.message, W / 2, 146, W - 72, 3, kColorBlack, kAlignTextCenter);
}

void draw_screen(void)
{
	pd->graphics->clear(kColorWhite);
	pd->graphics->setDrawMode(kDrawModeCopy);
	if (app.phase == SETUP) draw_setup();
	else if (app.phase == BROKEN) draw_stopped();
	else if (list_ready()) { if (app.peek.open) peek_draw(); else draw_list(); }
	else if (app.phase == RUNNING && app.ssh->state == SSH_HOSTKEY) draw_fingerprint();
	else draw_checklist();
}

// The menu covers the right half.
LCDBitmap *draw_menu_image(void)
{
	static LCDBitmap *image;
	if (!image) image = pd->graphics->newBitmap(W, H, kColorWhite);
	if (!image) return NULL;
	pd->graphics->pushContext(image);
	pd->graphics->clear(kColorWhite);
	draw_text(font.big, "Chaperone", 12, 10, kColorBlack);
	static const struct { char key; const char *does; } keys[] = {
		{ 'A', "Yes, do it" }, { 'B', "No, undo" }, { 'R', "Open" }, { 'L', "Back" }, { 'C', "Scroll" },
	};
	for (int i = 0; i < 5; i++) {
		key_mark(keys[i].key, 12 + (keys[i].key == 'R' || keys[i].key == 'L' ? 4 : 0), 49 + i * 28, kColorBlack);
		draw_text(font.small, keys[i].does, 36, 47 + i * 28, kColorBlack);
	}
	char about[200];
	if (list_ready()) snprintf(about, sizeof about, "%s • %d agent%s", app.cfg.host, app.pg->agents, app.pg->agents == 1 ? "" : "s");
	else snprintf(about, sizeof about, "%s", app.cfg.host);
	draw_line(font.tiny, about, 12, 194, 180, kColorBlack);
	pd->graphics->popContext();
	return image;
}
