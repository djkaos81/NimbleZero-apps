# nz-commander - NimbleCommander for NimbleZero
#
#   make sim      desktop build in an SDL window (needs libsdl2-dev)  -> ./nz-commander-sim
#   make          cross-compile for the device                        -> ./nz-commander
#   make deb      package                                             -> nz-commander_<version>_arm64.deb
#   make check    scripted tests (see tests/run-tests.sh)
#
# CROSS_COMPILE: prefix of the cross compiler.  Package set 0.2 is built with the Bootlin
# toolchain aarch64--glibc--bleeding-edge-2025.08-1 (gcc 15.1, glibc 2.41): put its bin/ in
# PATH (prefix aarch64-linux-).  Any AArch64 glibc cross compiler whose glibc is not newer
# than 2.41 works too (Debian/Ubuntu: aarch64-linux-gnu-).  Nothing but the C library is needed.
# The kit in nzui/ is the NimbleZero SDK's, unchanged (https://github.com/djkaos81/NimbleZero-SDK).
#
# Simulator with the system font (UTF-8, key symbols): NZUI_FONT=/path/to/nz-8.nzf, built by
# the SDK's fonts/build-system-font.sh.  Without it only ASCII is drawn.
NAME    = nz-commander
VERSION = $(shell sed -n 's/^\#define N*Z*C*_*VERSION *"\(.*\)"/\1/p' src/*.[ch] | head -1)
CROSS_COMPILE ?= aarch64-linux-
CFLAGS  ?= -O2 -g0
WARN    = -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -Wno-unused-function -std=gnu11
SRC     = src/main.c src/ops.c src/view.c
HDR     = $(wildcard src/*.h nzui/*.h)
LIBS    = 

$(NAME): $(SRC) $(HDR)
	$(CROSS_COMPILE)gcc $(CFLAGS) $(WARN) -Inzui -Isrc -o $@ $(SRC) $(LIBS)
	$(CROSS_COMPILE)strip $@

sim: $(SRC) $(HDR)
	$(CC) -O1 -g $(WARN) -fsanitize=address,undefined -DNZUI_SDL -Inzui -Isrc $$(sdl2-config --cflags) -o $(NAME)-sim $(SRC) $$(sdl2-config --libs) $(LIBS)

deb: $(NAME)
	NZ_MAINTAINER="NimbleZero <https://github.com/djkaos81/NimbleZero>" sh ./nz-mkdeb --name $(NAME) --version $(VERSION) --exec $(NAME) \
		--title "NimbleCommander" --comment "Copy, move, view files" --section utils \
		--description "File manager with two panes: copy, move, rename, delete, view"

check: sim
	ASAN_OPTIONS=detect_leaks=0 tests/run-tests.sh $$PWD/$(NAME)-sim

clean:
	rm -f $(NAME) $(NAME)-sim *.deb

.PHONY: sim deb check clean
