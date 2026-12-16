// Checks menu_find against the menus Claude Code draws, and
// menu_find_suggestion against its input box. Run it with `make test`.
#include "menu.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void expect(const char *name, const char *screen, int count, int cursor, const char *first, const char *last,
                   const char *starts_with)
{
	menu o;
	bool found = menu_find(screen, &o);
	bool ok = found == (count > 0) && o.count == count;
	if (ok && count) {
		ok = o.cursor == cursor && !strcmp(o.label[0], first) && !strcmp(o.label[count - 1], last) &&
		     !strncmp(screen + o.start, starts_with, strlen(starts_with));
	}
	printf("%s %s\n", ok ? "ok  " : "FAIL", name);
	if (!ok) {
		failures++;
		printf("     found=%d count=%d cursor=%d first='%s' last='%s' start='%.20s'\n", found, o.count, o.cursor,
		       o.count ? o.label[0] : "", o.count ? o.label[o.count - 1] : "", screen + o.start);
	}
}

static void suggestion(const char *name, const char *screen, const char *want, const char *starts_with)
{
	char out[MENU_SUGGESTION];
	size_t start;
	bool found = menu_find_suggestion(screen, out, sizeof out, &start);
	bool ok = want ? found && !strcmp(out, want) && !strncmp(screen + start, starts_with, strlen(starts_with))
	               : !found;
	printf("%s %s\n", ok ? "ok  " : "FAIL", name);
	if (!ok) {
		failures++;
		printf("     found=%d text='%s' start='%.40s'\n", found, out, found ? screen + start : "");
	}
}

int main(void)
{
	expect("question, cursor on 1",
	       "Earlier output:\n  1. This numbered list is prose.\n  2. Not options.\n\n"
	       "────────────\n ☐ Fruit\n\nWhich fruit?\n\n"
	       "❯ 1. Pear (Recommended)\n     A ripe one.\n  2. Apple\n     Crunchy.\n  3. Plum\n  4. Type something.\n"
	       "────────────\n  5. Chat about this\n\nEnter to select · ↑/↓ to navigate · Esc to cancel\n",
	       5, 0, "Pear (Recommended)", "Chat about this", "❯ 1. Pear");

	expect("question, cursor on 3",
	       "Which fruit?\n\n  1. Pear\n  2. Apple\n❯ 3. Plum\n  4. Type something.\n",
	       4, 2, "Pear", "Type something.", "  1. Pear");

	expect("permission prompt in a box",
	       "╭──────────╮\n│ Bash command                 │\n│   npm test                   │\n"
	       "│ Do you want to proceed?      │\n│ ❯ 1. Yes                     │\n"
	       "│   2. Yes, and don't ask again │\n│   3. No, and tell Claude what to do differently (esc)    │\n"
	       "╰──────────╯\n",
	       3, 0, "Yes", "No, and tell Claude what to do differently (esc)", "│ ❯ 1. Yes");

	expect("prose only: no cursor",
	       "❯ do the thing\n\n  1. First I will read.\n  2. Then I will write.\n\n❯ \n", 0, 0, "", "", "");

	expect("cursor with one option is not a menu", "❯ 1. Only\n", 0, 0, "", "", "");

	expect("numbering broken above the cursor", "  1. A\n  3. C\n❯ 2. B\n", 0, 0, "", "", "");

	expect("lowest menu wins",
	       "❯ 1. Old\n  2. Older\n\nlater:\n  1. New\n❯ 2. Newer\n  3. Newest\n",
	       3, 1, "New", "Newest", "  1. New");

	expect("no trailing newline", "Pick one\n❯ 1. Yes\n  2. No", 2, 0, "Yes", "No", "❯ 1. Yes");

	// As Claude Code 2.1.348 drew it, shortened.
	expect("a menu with no numbers",
	       " Accessing workspace:\n\n /tmp/example\n\n Claude Code'll be able to read, edit, and execute files here.\n\n"
	       " ❯ No, exit\n   Yes, I trust this folder\n\n enter to confirm · esc to cancel\n",
	       2, 0, "No, exit", "Yes, I trust this folder", " ❯ No, exit");
	expect("its cursor on the last one", "  One\n  Two\n❯ Three\n\nEnter to select\n", 3, 2, "One", "Three", "  One");
	expect("a prompt that wrapped is not a menu", "❯ write the tests for the\n  parser next\n\n⏺ Done.\n", 0, 0, "", "", "");

	char big[32 * 1024];
	size_t n = 0;
	for (int i = 0; i < 600; i++) n += (size_t)snprintf(big + n, sizeof big - n, "line %d\n", i);
	snprintf(big + n, sizeof big - n, "❯ 1. Yes\n  2. No\n");
	expect("menu under 600 lines of history", big, 2, 0, "Yes", "No", "❯ 1. Yes");

	// Claude Code's input box: rules of ─ around "❯" and a no-break space.
#define RULE "──────────────────────────────\n"
#define BELOW "  Model: Example | Ctx: 1k\n  ⏵⏵ auto mode on (shift+tab to cycle)\n"
	suggestion("suggested reply", "Done. Want me to open the PR?\n\n" RULE "❯ open the pr please\n" RULE BELOW,
	           "open the pr please", RULE "❯");
	suggestion("empty box", "Done.\n" RULE "❯ \n" RULE BELOW, NULL, NULL);
	suggestion("plain space, wrapped onto two lines",
	           "Done.\n" RULE "❯ write the tests for the\n  parser next\n" RULE BELOW, "write the tests for the parser next",
	           RULE "❯ write");
	suggestion("text above the box doesn't count", "❯ not this\n" RULE "❯ \n" RULE, NULL, NULL);
	suggestion("no box", "Just some output\n❯ 1. Yes\n  2. No\n", NULL, NULL);
	suggestion("a box but no prompt", RULE "  Some panel\n" RULE, NULL, NULL);
	suggestion("no trailing newline", RULE "❯ yes\n" RULE "  Model: Example", "yes", RULE "❯");

	printf("%s\n", failures ? "FAILED" : "all passed");
	return failures != 0;
}
