#include "fakepd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

fake_playdate fake;

static void missing(const char *what) { fprintf(stderr, "fake Playdate: %s\n", what); abort(); }

// ---- system

static void *sys_realloc(void *p, size_t n) { if (n) return realloc(p, n); free(p); return NULL; }
static void sys_log(const char *fmt, ...) { (void)fmt; }
static unsigned sys_ms(void) { return fake.ms; }
static unsigned sys_epoch(unsigned *ms) { if (ms) *ms = fake.ms % 1000; return FAKE_EPOCH + fake.ms / 1000; }
static float sys_elapsed(void) { return (float)fake.ms / 1000; }
static float sys_battery(void) { return 4.0f; }
static float sys_percentage(void) { return 80; }
static float sys_crank_angle(void) { return 0; }
static float sys_crank_change(void) { float c = fake.crank; fake.crank = 0; return c; }
static void sys_accelerometer(float *x, float *y, float *z) { *x = *y = 0; *z = 1; }
static void sys_peripherals(PDPeripherals mask) { fake.peripherals = mask; }
static void sys_buttons(PDButtons *held, PDButtons *pushed, PDButtons *released)
{
	*held = *pushed = fake.pushed;
	*released = 0;
}
static PDMenuItem *sys_check(const char *t, int value, PDMenuItemCallbackFunction *f, void *ud)
{
	int i = fake.menu_items++;
	if (i == 3) missing("a game can add only three menu items");
	snprintf(fake.menu[i].title, sizeof fake.menu[i].title, "%s", t);
	fake.menu[i].value = value;
	fake.menu[i].call = f;
	fake.menu[i].ud = ud;
	return (PDMenuItem *)&fake.menu[i];
}
static PDMenuItem *sys_menu(const char *t, PDMenuItemCallbackFunction *f, void *ud) { return sys_check(t, 0, f, ud); }
static int sys_menu_value(PDMenuItem *m) { for (int i = 0; i < 3; i++) if ((void *)m == (void *)&fake.menu[i]) return fake.menu[i].value; missing("menu item"); return 0; }
void fake_menu(const char *title)
{
	for (int i = 0; i < fake.menu_items; i++) {
		if (strcmp(fake.menu[i].title, title)) continue;
		fake.menu[i].value = !fake.menu[i].value;
		fake.menu[i].call(fake.menu[i].ud);
		return;
	}
	missing(title);
}
static void sys_autolock(int off) { fake.stays_awake = off; }
static int sys_docked(void) { return fake.docked; }
static void sys_menu_image(LCDBitmap *b, int x) { if (!b || x) missing("menu image"); }

// ---- sound

static PDSynth *snd_new(void) { return (PDSynth *)&fake; }
static void snd_wave(PDSynth *s, SoundWaveform w) { (void)s; (void)w; }
static void snd_release(PDSynth *s, float t) { (void)s; (void)t; }
static void snd_play(PDSynth *s, float f, float v, float l, uint32_t when) { (void)s; (void)f; (void)v; (void)l; (void)when; fake.notes++; }
static uint32_t snd_time(void) { return fake.ms * 44; }

// ---- display and graphics

static void dsp_rate(float fps) { fake.fps = fps; }

static void note_text(const void *s, size_t cps)
{
	const char *p = s;
	size_t at = strlen(fake.text);
	while (cps > 0 && *p && at + 6 < sizeof fake.text) {
		do fake.text[at++] = *p++; while (((unsigned char)*p & 0xC0) == 0x80);
		cps--;
	}
	fake.text[at++] = '\n';
	fake.text[at] = 0;
}
static void g_clear(LCDColor c) { (void)c; fake.draws++; fake.gfx_calls++; fake.text[0] = 0; }
static LCDBitmapDrawMode g_mode(LCDBitmapDrawMode m) { fake.gfx_calls++; return m; }
static void g_font(LCDFont *f) { (void)f; fake.gfx_calls++; }
static int g_text(const void *s, size_t n, PDStringEncoding e, int x, int y) { (void)e; (void)x; (void)y; fake.gfx_calls++; note_text(s, n); return 0; }
static int g_width(LCDFont *f, const void *s, size_t n, PDStringEncoding e, int t) { (void)f; (void)s; (void)e; (void)t; fake.gfx_calls++; return (int)n * 9; }
static void g_rect(int x, int y, int w, int h, LCDColor c) { (void)x; (void)y; (void)w; (void)h; (void)c; fake.gfx_calls++; }
static void g_line(int a, int b, int c, int d, int w, LCDColor k) { (void)a; (void)b; (void)c; (void)d; (void)w; (void)k; fake.gfx_calls++; }
static void g_triangle(int a, int b, int c, int d, int e, int f, LCDColor k) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)k; fake.gfx_calls++; }
static void g_ellipse(int x, int y, int w, int h, int l, float a, float b, LCDColor c) { (void)x; (void)y; (void)w; (void)h; (void)l; (void)a; (void)b; (void)c; fake.gfx_calls++; }
static void g_fill_ellipse(int x, int y, int w, int h, float a, float b, LCDColor c) { (void)x; (void)y; (void)w; (void)h; (void)a; (void)b; (void)c; fake.gfx_calls++; }
static void g_round(int x, int y, int w, int h, int r, int l, LCDColor c) { (void)x; (void)y; (void)w; (void)h; (void)r; (void)l; (void)c; fake.gfx_calls++; }
static void g_fill_round(int x, int y, int w, int h, int r, LCDColor c) { (void)x; (void)y; (void)w; (void)h; (void)r; (void)c; fake.gfx_calls++; }
static void g_clip(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
static void g_noclip(void) { }
static LCDFont *g_load(const char *path, const char **err) { (void)err; return (LCDFont *)strdup(path); }
static LCDFontPage *g_page(LCDFont *f, uint32_t c) { (void)f; return c < 0x250 ? (LCDFontPage *)&fake : NULL; }
static LCDFontGlyph *g_glyph(LCDFontPage *p, uint32_t c, LCDBitmap **b, int *a) { (void)c; (void)b; (void)a; return (LCDFontGlyph *)p; }
static uint8_t g_height(LCDFont *f) { (void)f; return 18; }
static LCDBitmap *g_bitmap(int w, int h, LCDColor c) { (void)w; (void)h; (void)c; return (LCDBitmap *)&fake; }
static void g_clear_bitmap(LCDBitmap *b, LCDColor c) { (void)b; (void)c; }
static void g_push(LCDBitmap *b) { (void)b; }
static void g_pop(void) { }
static void g_scaled(LCDBitmap *b, int x, int y, float sx, float sy) { (void)b; (void)x; (void)y; (void)sx; (void)sy; fake.gfx_calls++; }

// ---- files

void fake_file(const char *name, const void *data, int len)
{
	for (int i = 0; i < 8; i++) {
		if (fake.files[i].name[0] && strcmp(fake.files[i].name, name)) continue;
		snprintf(fake.files[i].name, sizeof fake.files[i].name, "%s", name);
		memcpy(fake.files[i].data, data, (size_t)len);
		fake.files[i].len = len;
		return;
	}
	missing("too many files");
}
static SDFile *f_open(const char *name, FileOptions mode)
{
	if (mode == kFileWrite) fake_file(name, "", 0);
	for (int i = 0; i < 8; i++) if (!strcmp(fake.files[i].name, name)) return (SDFile *)&fake.files[i];
	return NULL;
}
static int f_read(SDFile *f, void *buf, unsigned n)
{
	int len = ((fake_file_data *)f)->len;
	if ((unsigned)len < n) n = (unsigned)len;
	memcpy(buf, ((fake_file_data *)f)->data, n);
	return (int)n;
}
static int f_write(SDFile *f, const void *buf, unsigned n)
{
	fake_file_data *file = (fake_file_data *)f;
	memcpy(file->data + file->len, buf, n);
	file->len += (int)n;
	return (int)n;
}
static int f_close(SDFile *f) { (void)f; return 0; }
static int f_unlink(const char *name, int r) { (void)r; for (int i = 0; i < 8; i++) if (!strcmp(fake.files[i].name, name)) fake.files[i].name[0] = 0; return 0; }

// ---- network

static void n_enabled(bool on, void (*cb)(PDNetErr)) { if (on && cb) cb(NET_OK); }
static enum accessReply t_access(const char *h, int p, bool s, const char *why, AccessRequestCallback *cb, void *ud) { (void)h; (void)p; (void)s; (void)why; (void)cb; (void)ud; return kAccessAllow; }
static TCPConnection *t_new(const char *h, int p, bool s) { (void)h; (void)p; (void)s; return (TCPConnection *)&fake; }
static void t_release(TCPConnection *c) { if (!c) missing("release(NULL)"); }
static void t_timeout(TCPConnection *c, int ms) { (void)c; (void)ms; }
static void t_closed_cb(TCPConnection *c, TCPConnectionCallback *cb) { (void)c; fake.closed_cb = cb; }
static PDNetErr t_open(TCPConnection *c, TCPOpenCallback cb, void *ud) { (void)c; fake.open_cb = cb; fake.open_ud = ud; fake.opens++; return NET_OK; }
static PDNetErr t_close(TCPConnection *c) { if (!c) missing("close(NULL)"); fake.connected = false; fake.open_cb = NULL; return NET_OK; }
static size_t t_avail(TCPConnection *c) { if (!c) missing("getBytesAvailable(NULL)"); return fake.rx_len; }
static int t_read(TCPConnection *c, void *buf, size_t n)
{
	if (!c) missing("read(NULL)");
	if (n > fake.rx_len) n = fake.rx_len;
	memcpy(buf, fake.rx, n);
	memmove(fake.rx, fake.rx + n, fake.rx_len - n);
	fake.rx_len -= n;
	return (int)n;
}
static int t_write(TCPConnection *c, const void *buf, size_t n)
{
	if (!c) missing("write(NULL)");
	if (fake.tx_len + n > sizeof fake.tx) fake.tx_len = 0;
	memcpy(fake.tx + fake.tx_len, buf, n);
	fake.tx_len += n;
	fake.writes++;
	return (int)n;
}

void fake_opened(PDNetErr err)
{
	TCPOpenCallback *cb = fake.open_cb;
	if (!cb) missing("nothing is opening");
	fake.open_cb = NULL;
	fake.connected = err == NET_OK;
	cb((TCPConnection *)&fake, err, fake.open_ud);
}

static uint8_t *put32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i));
	return p + 4;
}

void fake_ssh_data(uint32_t channel, const char *text)
{
	size_t n = strlen(text), payload = 9 + n, pad = 8 - (5 + payload) % 8;
	if (pad < 4) pad += 8;
	if (fake.rx_len + 5 + payload + pad > sizeof fake.rx) missing("too much to read");
	uint8_t *p = put32(fake.rx + fake.rx_len, (uint32_t)(1 + payload + pad));
	*p++ = (uint8_t)pad;
	*p++ = 94;   // SSH_MSG_CHANNEL_DATA
	p = put32(p, channel);
	p = put32(p, (uint32_t)n);
	memcpy(p, text, n);
	memset(p + n, 0, pad);
	fake.rx_len += 5 + payload + pad;
}

bool fake_sent(const char *text) { return memmem(fake.tx, fake.tx_len, text, strlen(text)) != NULL; }
void fake_forget_sent(void) { fake.tx_len = 0; }

PlaydateAPI *fake_start(void)
{
	static struct playdate_sys sys;
	static struct playdate_file file;
	static struct playdate_graphics gfx;
	static struct playdate_display display;
	static struct playdate_tcp tcp;
	static struct playdate_network network;
	static struct playdate_sound_synth synth;
	static struct playdate_sound sound;
	static PlaydateAPI api;

	memset(&fake, 0, sizeof fake);
	fake.ms = 1000;

	sys.realloc = sys_realloc;
	sys.logToConsole = sys_log;
	sys.getCurrentTimeMilliseconds = sys_ms;
	sys.getSecondsSinceEpoch = sys_epoch;
	sys.getElapsedTime = sys_elapsed;
	sys.getBatteryVoltage = sys_battery;
	sys.getBatteryPercentage = sys_percentage;
	sys.getCrankAngle = sys_crank_angle;
	sys.getCrankChange = sys_crank_change;
	sys.getAccelerometer = sys_accelerometer;
	sys.setPeripheralsEnabled = sys_peripherals;
	sys.getButtonState = sys_buttons;
	sys.addMenuItem = sys_menu;
	sys.addCheckmarkMenuItem = sys_check;
	sys.getMenuItemValue = sys_menu_value;
	sys.setAutoLockDisabled = sys_autolock;
	sys.isCrankDocked = sys_docked;
	sys.setMenuImage = sys_menu_image;

	synth.newSynth = snd_new;
	synth.setWaveform = snd_wave;
	synth.setReleaseTime = snd_release;
	synth.playNote = snd_play;
	sound.synth = &synth;
	sound.getCurrentTime = snd_time;

	display.setRefreshRate = dsp_rate;

	gfx.clear = g_clear;
	gfx.setDrawMode = g_mode;
	gfx.setFont = g_font;
	gfx.drawText = g_text;
	gfx.getTextWidth = g_width;
	gfx.fillRect = g_rect;
	gfx.drawLine = g_line;
	gfx.fillTriangle = g_triangle;
	gfx.drawEllipse = g_ellipse;
	gfx.fillEllipse = g_fill_ellipse;
	gfx.drawRoundRect = g_round;
	gfx.fillRoundRect = g_fill_round;
	gfx.setClipRect = g_clip;
	gfx.clearClipRect = g_noclip;
	gfx.loadFont = g_load;
	gfx.getFontPage = g_page;
	gfx.getPageGlyph = g_glyph;
	gfx.getFontHeight = g_height;
	gfx.newBitmap = g_bitmap;
	gfx.clearBitmap = g_clear_bitmap;
	gfx.pushContext = g_push;
	gfx.popContext = g_pop;
	gfx.drawScaledBitmap = g_scaled;

	file.open = f_open;
	file.read = f_read;
	file.write = f_write;
	file.close = f_close;
	file.unlink = f_unlink;

	tcp.requestAccess = t_access;
	tcp.newConnection = t_new;
	tcp.release = t_release;
	tcp.setConnectTimeout = t_timeout;
	tcp.setConnectionClosedCallback = t_closed_cb;
	tcp.open = t_open;
	tcp.close = t_close;
	tcp.getBytesAvailable = t_avail;
	tcp.read = t_read;
	tcp.write = t_write;

	network.tcp = &tcp;
	network.setEnabled = n_enabled;

	api.system = &sys;
	api.file = &file;
	api.graphics = &gfx;
	api.display = &display;
	api.network = &network;
	api.sound = &sound;
	return &api;
}
