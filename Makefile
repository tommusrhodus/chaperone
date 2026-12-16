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

SRC = src/main.c src/stubs.c src/ssh.c src/sha256.c src/rng.c src/config.c src/pager.c src/pair.c src/b64.c \
      vendor/monocypher/monocypher.c vendor/monocypher/monocypher-ed25519.c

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

all device simulator pdx: $(FONTS) $(MONO)
