// Text, icons and the parts every screen shares.
//
// Black ink on white paper, 8 px margins, a 26 px header and a 24 px footer.
// Black fill is the selected row, option or field, a toast, and the terminal
// panel. An outline is something that's there but not to be pressed, like an
// answered row. Dotted is a separator, or something not available yet.
//
// Type is Roobert: 11 Bold for names and titles, 11 Medium for reading, 10
// Bold for small labels, and 20 Medium for headlines. Agents' own text is in
// Chaperone Mono. Roobert 11 Mono draws the fingerprint's picture and, at
// twice its size, the address dial. Icons are drawn here rather than loaded,
// so each comes in black or white.
#ifndef DRAW_H
#define DRAW_H

#include "app.h"

#define W 400
#define H 240
#define MARGIN  8
#define HEAD_H  26
#define FOOT_Y  (H - 24)
#define LIST_Y      (HEAD_H + 2)    // the space between them
#define LIST_BOTTOM (FOOT_Y - 1)
#define KB_X    222                 // the system keyboard covers x >= 222
#define PITCH   19                  // line pitch for 11 pt Roobert
#define MONO_ASCENT 15              // px from the mono font's cell top to its baseline; Roobert's is 17

extern LCDPattern gray50;
#define GRAY ((LCDColor)(uintptr_t)gray50)

typedef struct { LCDFont *bold, *small, *tiny, *big, *mono, *fp; } font_set;
extern font_set font;   // mono: agent text; fp: the fingerprint
void load_fonts(void);

LCDColor other(LCDColor c);   // black for white, white for black

// Text. Lengths are in codepoints (cps), not bytes.
size_t   codepoints(const char *s);
size_t   byte_at(const char *s, size_t n);      // byte offset of codepoint n
uint32_t utf8_next(const char **p);
bool     has_glyph(LCDFont *f, uint32_t c);
int      width_of(LCDFont *f, const char *s);
int      pitch_of(LCDFont *f);
size_t   line_break(LCDFont *f, const char *s, size_t max, int w);   // how much of s goes on a line
int      count_lines(LCDFont *f, const char *s, int w, int max);
bool     fits_lines(LCDFont *f, const char *s, int w, int max);      // all of it, in max lines

void draw_cps(LCDFont *f, const char *s, size_t cps, int x, int y, LCDColor c);
void draw_text(LCDFont *f, const char *s, int x, int y, LCDColor c);
void draw_centred(LCDFont *f, const char *s, int cx, int y, LCDColor c);
// One line, cut with an ellipsis to fit; draw_line_end cuts the start
// instead. Both return the width drawn.
int  draw_line(LCDFont *f, const char *s, int x, int y, int width, LCDColor c);
int  draw_line_end(LCDFont *f, const char *s, int x, int y, int width, LCDColor c);
// Word-wrapped, at most max lines. align is kAlignTextLeft, or
// kAlignTextCenter with x the centre.
void draw_para(LCDFont *f, const char *s, int x, int y, int w, int max, LCDColor c, PDTextAlignment align);

// Icons
void icon_kind(const pager_item *it, int x, int y, LCDColor c);   // 16 x 16: what an agent waits for
void icon_tick(int x, int y, LCDColor c);                         // 16 x 16
void icon_cross(int x, int y, LCDColor c);
void icon_warn(int x, int y, LCDColor c);
void icon_alert(int cx, int y, LCDColor c);                       // 40 x 40, centred on cx
void icon_mug(int cx, int y, LCDColor c);
void spinner(int cx, int cy, int r);
int  key_mark(char key, int x, int y, LCDColor c);   // A, B, R, L or C (crank); returns its width

// Shared parts
typedef enum { PILL_BLACK, PILL_OUTLINE } pill_kind;
void draw_header(const char *title, const char *label, const char *pill, pill_kind kind);   // label and pill may be NULL

// The footer: what Ⓐ and Ⓑ do, and on the right, one arrow. Or, when the
// buttons do nothing, a short line of text. Each may be left out, and with
// nothing at all the footer isn't drawn. Just after something happens, a
// toast takes its place.
typedef struct {
	const char *a, *b, *text;
	char        arrow;   // 'R' or 'L'
	const char *arrow_does;
} legend;
void draw_footer(legend l);

void draw_field(int x, int y, int w, const char *text, bool secret, bool focused, bool editing);   // 26 px tall
void draw_chip(const char *label, int x, int y, LCDColor c);   // a tool's name; chip_width says how wide
int  chip_width(const char *label);
void draw_progress(int x, int y, int w, int done, int of);
void scroll_bar(int x, int y, int track, int thumb, int at, int last, LCDColor c);   // at: 0 to last

#endif
