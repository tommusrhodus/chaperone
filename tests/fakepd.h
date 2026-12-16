// A pretend Playdate, so the whole app can run on the Mac in a test: the
// clock, buttons, files and TCP connection are the test's to control, and
// what the app draws is recorded as text. Only the calls the app makes exist.
#ifndef FAKEPD_H
#define FAKEPD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pd_api.h"

#define FAKE_EPOCH 818000000   // when the fake clock started, in seconds since 2000

typedef struct { char name[32]; uint8_t data[4096]; int len; } fake_file_data;

typedef struct {
	uint32_t  ms;              // the clock
	PDButtons pushed;          // pressed since the last frame; the test clears it after one
	float     crank;           // turned since the last frame
	bool      docked;          // the crank is in
	bool      stays_awake;     // auto-lock is off
	int       notes;           // sounds played
	struct { char title[24]; int value; PDMenuItemCallbackFunction *call; void *ud; } menu[4];
	int       menu_items;
	float     fps;             // what the app asked for
	PDPeripherals peripherals;

	int  draws;                // times the screen was cleared and drawn again
	int  gfx_calls;            // drawing calls of any kind
	char text[16384];          // what the last draw wrote, a line for each call

	TCPOpenCallback       *open_cb;     // set while a connection is opening
	TCPConnectionCallback *closed_cb;
	void   *open_ud;
	bool    connected;
	int     opens;             // connections tried
	uint8_t rx[65536];         // bytes the app can read
	size_t  rx_len;
	uint8_t tx[65536];         // bytes the app wrote
	size_t  tx_len;
	int     writes;

	fake_file_data files[8];
} fake_playdate;

extern fake_playdate fake;

PlaydateAPI *fake_start(void);                       // a fresh Playdate
void fake_file(const char *name, const void *data, int len);
void fake_opened(PDNetErr err);                      // answers open()

void fake_menu(const char *title);                   // picks an item in the Playdate's menu

// One SSH message carrying text for our channel, unencrypted.
void fake_ssh_data(uint32_t channel, const char *text);
bool fake_sent(const char *text);                    // did the app write this?
void fake_forget_sent(void);

#endif
