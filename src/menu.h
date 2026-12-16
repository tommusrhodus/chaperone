// Reads what an agent is asking off its screen's text: a numbered menu, or
// the suggested reply in Claude Code's input box.
#ifndef MENU_H
#define MENU_H

#include <stdbool.h>
#include <stddef.h>

#define MENU_MAX_OPTIONS 9
#define MENU_LABEL_SIZE  160
#define MENU_SUGGESTION  160

// A numbered menu, like Claude Code's "❯ 1. Yes / 2. No": the options, and
// the one the cursor is on.
typedef struct {
	int    count;       // 0: none found
	int    cursor;      // 0-based
	size_t start;       // where the menu's first line starts in the screen text
	char   label[MENU_MAX_OPTIONS][MENU_LABEL_SIZE];
} menu;

// Finds the menu nearest the bottom of a screen: a line "❯ N. label" (or
// › or >, inside a box or not) and its numbered neighbours from 1 up.
// With no numbers, as in "❯ No, exit / Yes, I trust this folder", the options
// are the lines around the cursor's that start in the same column.
// Returns false when there's no cursor line or fewer than two options.
bool menu_find(const char *screen, menu *m);

// The text in Claude Code's input box at the bottom of a screen: what
// follows "❯ " between the last two rules. A suggested reply and a draft
// typed at the Mac read the same here. Returns false when the box is empty
// or missing; start is where the box's top rule starts in the screen, or
// the screen's length without a box.
bool menu_find_suggestion(const char *screen, char *out, size_t cap, size_t *start);

#endif
