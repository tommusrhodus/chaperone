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
