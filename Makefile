HEAP_SIZE  = 8388208
STACK_SIZE = 61800

PRODUCT = Chaperone.pdx

SDK = ${PLAYDATE_SDK_PATH}
ifeq ($(SDK),)
	SDK = $(shell egrep '^\s*SDKRoot' ~/.Playdate/config | head -n 1 | cut -c9-)
endif
ifeq ($(SDK),)
$(error SDK path not found; set ENV value PLAYDATE_SDK_PATH)
endif

VPATH += src:vendor/monocypher

CRYPTO = vendor/monocypher/monocypher.c vendor/monocypher/monocypher-ed25519.c
# The parts that don't use the Playdate, shared with tools/harness.c
CORE = src/ssh.c src/sha256.c src/rng.c src/config.c src/hex.c src/b64.c src/pager.c src/menu.c src/pair.c src/randomart.c $(CRYPTO)
APP = src/main.c src/device.c src/link.c src/input.c src/draw.c src/setup.c src/screens.c src/peek.c src/demo.c
SRC = $(APP) src/stubs.c $(CORE)

UINCDIR = src vendor/monocypher vendor/jsmn
UASRC =
UDEFS = $(EXTRA_DEFS)
UADEFS =
ULIBDIR =
ULIBS =

include $(SDK)/C_API/buildsupport/common.mk

# The fingerprint font comes from the Playdate SDK at build time. The SDK's
# licence doesn't allow passing on its files, so they aren't in this repo.
FONT_SRC = $(SDK)/Resources/Fonts/Roobert
FONTS = Source/fonts/Roobert-11-Mono-Condensed.fnt Source/fonts/Roobert-11-Mono-Condensed-table-8-16.png

Source/fonts/%: $(FONT_SRC)/%
	@mkdir -p Source/fonts
	cp "$<" "$@"

# Agents' text is in Chaperone Mono: Terminus Font 18 Bold, converted by
# tools/bdf2pd.py. Its licence (fonts/OFL.txt) goes into the app with it.
MONO = Source/fonts/chaperone-mono-18b.fnt Source/fonts/chaperone-mono-18b-table-10-18.png Source/fonts/OFL.txt

Source/fonts/%: fonts/%
	@mkdir -p Source/fonts
	cp "$<" "$@"

# The licences that ask to go with the app, beside the font's.
LICENCES = Source/licences.txt

$(LICENCES): LICENSE vendor/jsmn/LICENSE
	(echo "Chaperone"; echo; cat LICENSE; echo; echo "jsmn"; echo; cat vendor/jsmn/LICENSE) > $@

all device simulator pdx: $(FONTS) $(MONO) $(LICENCES)

# common.mk doesn't give the Simulator's build EXTRA_DEFS, or rebuild it when
# a header changes, or rebuild anything when EXTRA_DEFS changes. Without the
# last, a release could keep a debug build's objects. What was built is
# deleted, since make compares times only to the second.
SIMCOMPILER += $(EXTRA_DEFS)
FLAGS = $(OBJDIR)/extra-defs
$(shell mkdir -p $(OBJDIR); echo '$(EXTRA_DEFS)' | cmp -s - $(FLAGS) || { rm -rf $(OBJDIR)/src $(OBJDIR)/vendor $(OBJDIR)/pdex.*; echo '$(EXTRA_DEFS)' > $(FLAGS); })
$(OBJDIR)/pdex.$(DYLIB_EXT): $(wildcard src/*.h)

# A Simulator build that steps through every screen with made-up data.
demo:
	$(MAKE) simulator EXTRA_DEFS="-DDEMO -DFRAME_DUMP" PRODUCT=$(OBJDIR)/Demo.pdx

# Tests, and a tool to try the SSH and pager code against a real hc. All run
# on the Mac.
HOSTCC = cc -std=gnu11 -g -Wall -Wextra -Isrc -Ivendor/monocypher -Ivendor/jsmn
T = build-mac
HEADERS = $(wildcard src/*.h tests/*.h)

# Each test launches the app afresh, leaking the last one's memory, so leaks
# aren't checked (they would be on Linux).
test: $(T)/sha256_test $(T)/menu_test $(T)/randomart_test $(T)/app_test
	$(T)/sha256_test
	$(T)/menu_test
	$(T)/randomart_test
	ASAN_OPTIONS=detect_leaks=0 $(T)/app_test

$(T)/sha256_test: tests/sha256_test.c src/sha256.c $(HEADERS)
	@mkdir -p $(T)
	$(HOSTCC) $(filter %.c,$^) -o $@

$(T)/menu_test: tests/menu_test.c src/menu.c $(HEADERS)
	@mkdir -p $(T)
	$(HOSTCC) $(filter %.c,$^) -o $@

$(T)/randomart_test: tests/randomart_test.c src/randomart.c $(HEADERS)
	@mkdir -p $(T)
	$(HOSTCC) $(filter %.c,$^) -o $@

# The whole app, on a pretend Playdate.
$(T)/app_test: tests/app_test.c tests/fakepd.c $(APP) $(CORE) $(HEADERS)
	@mkdir -p $(T)
	$(HOSTCC) -fsanitize=address,undefined -DTARGET_EXTENSION=1 -DTARGET_SIMULATOR=1 -Itests -isystem $(SDK)/C_API $(filter %.c,$^) -o $@

harness: $(T)/harness
$(T)/harness: tools/harness.c $(CORE) $(HEADERS)
	@mkdir -p $(T)
	$(HOSTCC) $(filter %.c,$^) -o $@

.PHONY: demo test harness
