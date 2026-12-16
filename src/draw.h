// Text, icons and the parts every screen shares.
//
// Black ink on white paper, 8 px margins, a 26 px header and a 24 px footer.
// One solid black shape per screen marks what the buttons act on: the
// selected agent, the focused field, or a toast that just happened. Type is
// Roobert throughout: 11 Bold for names and titles, 11 Medium for reading,
// 10 Bold for small labels, 20 Medium for status headlines, and 11 Mono,
// drawn at twice its size, for the host key fingerprint. Agents' own text is
// in Chaperone Mono. Icons are drawn here rather than loaded, so each comes
// in black or white.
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
void icon_alert(int cx, int y, LCDColor c);                       // 40 x 40, centred on cx
void icon_wifi(int cx, int y, bool off, LCDColor c);
void icon_mug(int cx, int y, LCDColor c);
void spinner(int cx, int cy, int r);
int  key_mark(char key, int x, int y, LCDColor c);   // A, B, R, L, V (up and down), C (crank); returns its width

// Shared parts
typedef struct { char key; const char *label; } hint;
void draw_header(const char *title, const char *label, const char *pill);   // label and pill may be NULL
void draw_footer(const hint *hints, int n);      // the buttons, or a toast just after something happened
void scroll_bar(int y, int track, int thumb, int at, int last, LCDColor c);   // at: 0 to last

#endif
