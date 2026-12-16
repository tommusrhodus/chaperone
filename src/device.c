#include "app.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

int read_file(const char *name, void *buf, int cap)
{
	SDFile *f = pd->file->open(name, kFileReadData);
	if (!f) return -1;
	int n = pd->file->read(f, buf, (unsigned)cap);
	pd->file->close(f);
	return n;
}

bool write_file(const char *name, const void *buf, int len)
{
	SDFile *f = pd->file->open(name, kFileWrite);
	if (!f) return false;
	int n = pd->file->write(f, buf, (unsigned)len);
	int c = pd->file->close(f);
	return n == len && c == 0;
}

// One line to the console. Builds with LOG_FILE defined also append it to
// log.txt in the data folder, which can be read on the Mac through pdutil
// datadisk: build them with `make EXTRA_DEFS=-DLOG_FILE`.
void say(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	pd->system->logToConsole("chaperone: %s", line);
#ifdef LOG_FILE
	SDFile *f = pd->file->open("log.txt", kFileAppend);
	if (f) {
		char stamp[16];
		int n = snprintf(stamp, sizeof stamp, "%u ", (unsigned)now());
		pd->file->write(f, stamp, (unsigned)n);
		pd->file->write(f, line, (unsigned)strlen(line));
		pd->file->write(f, "\n", 1);
		pd->file->close(f);
	}
#endif
}

// ---------------------------------------------------------------- noise

// The noise is for choosing keys: during setup, and once at each launch, to
// mix with the saved seed. After that nothing reads it, so the accelerometer
// goes off, which saves power.
void gather_noise(void)
{
	bool want = app.phase == SETUP || app.link.pairing || (!app.random.ready && app.phase != BROKEN);
	if (want != app.random.gathering) {
		app.random.gathering = want;
		pd->system->setPeripheralsEnabled(want ? kAccelerometer : kNone);
	}
	if (want) stir();
}

void pool_add(const void *data, size_t size)
{
	crypto_blake2b_update(&app.random.pool, data, size);
}

// Everything that varies: clocks, the accelerometer's jitter, the crank, the
// buttons. Key presses on the keyboard add their timing.
void stir(void)
{
	struct {
		unsigned int ms, epoch, epoch_ms;
		float elapsed, battery, crank, ax, ay, az;
		int buttons;
	} n;
	PDButtons held, pushed, released;
	n.ms = now();
	n.epoch = pd->system->getSecondsSinceEpoch(&n.epoch_ms);
	n.elapsed = pd->system->getElapsedTime();
	n.battery = pd->system->getBatteryVoltage();
	n.crank = pd->system->getCrankAngle();
	pd->system->getAccelerometer(&n.ax, &n.ay, &n.az);
	pd->system->getButtonState(&held, &pushed, &released);
	n.buttons = (int)held;
	pool_add(&n, sizeof n);
}

void pool_digest(uint8_t out[32])
{
	crypto_blake2b_ctx copy = app.random.pool;
	crypto_blake2b_final(&copy, out);
}
