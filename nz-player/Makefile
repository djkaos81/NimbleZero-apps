# nz-player - media player for NimbleZero
#
#   make sim      desktop build in an SDL window (needs libsdl2-dev, libav*-dev, libasound2-dev)
#   make          cross-compile for the device   -> ./nz-player
#   make deb      package                        -> nz-player_<version>_arm64.deb
#   make check    scripted tests (see tests/run-tests.sh), also of the GPU code path with a stand-in decoder
#
# Device build.  The NimbleZero SDK of v0.1.0 has the compiler but not the FFmpeg headers,
# so three things are needed (see README.md, "Building"):
#   CROSS_COMPILE  prefix of the cross compiler            (SDK: .../bin/aarch64-linux-)
#   ROOTFS         root file system of the NimbleZero image the package is for (libraries)
#   FFMPEG_SRC     unpacked FFmpeg source of the version in that image (headers only)
#   MUSIC          headers (include/) and libraries (lib/) of libopenmpt, libgme,
#                  libsidplayfp and nz-lib-xsf as in the package set, where ROOTFS lacks them
# The desktop builds link ../nz-lib-xsf/build/libnzxsf.a (make -C ../nz-lib-xsf static).
NAME    = nz-player
VERSION = 0.5.6
CROSS_COMPILE ?= aarch64-linux-
ROOTFS  ?= /path/to/rootfs
FFMPEG_SRC ?= /path/to/ffmpeg-6.1.5
MUSIC   ?= /path/to/music
CFLAGS  ?= -O2 -g0
WARN    = -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -std=gnu11
SRC     = src/main.c src/player.c src/hwdec.c src/yuv565.c src/subs.c src/audio.c src/plat.c src/m3u.c src/config.c src/queue.c src/viz.c src/synth.c
CXXSRC  = src/synth_sid.cpp
HDR     = src/nzp.h src/synth.h nzui/nzui.h nzui/nzui_kit.h nzui/nzui_font_ascii.h nzui/nz_keymap.h
MLIBS   = -lopenmpt -lgme -lsidplayfp -lnzxsf -lstdc++
XSF     = ../nz-lib-xsf
LIBS    = -lavformat -lavcodec -lswscale -lswresample -lavutil -lasound -lpthread -ldl -lm

$(NAME): $(SRC) $(CXXSRC) $(HDR) build/include/libavutil/avconfig.h
	$(CROSS_COMPILE)g++ $(CFLAGS) -Wall -Isrc -I$(MUSIC)/include -c -o build/synth_sid.o $(CXXSRC)
	$(CROSS_COMPILE)gcc $(CFLAGS) $(WARN) -Inzui -Ibuild/include -I$(FFMPEG_SRC) -I$(MUSIC)/include -o $@ $(SRC) build/synth_sid.o \
		-L$(ROOTFS)/usr/lib -L$(MUSIC)/lib -Wl,-rpath-link=$(ROOTFS)/usr/lib:$(ROOTFS)/lib:$(MUSIC)/lib $(MLIBS) $(LIBS)
	$(CROSS_COMPILE)strip $@

# the one public FFmpeg header that its configure script generates
build/include/libavutil/avconfig.h:
	mkdir -p build/include/libavutil
	printf '#ifndef AVUTIL_AVCONFIG_H\n#define AVUTIL_AVCONFIG_H\n#define AV_HAVE_BIGENDIAN 0\n#define AV_HAVE_FAST_UNALIGNED 1\n#endif\n' > $@

# SIM_GME: a folder with include/gme/gme.h and lib/libgme.a of NimbleZero's libgme (with its
# patches: YM2413, voice levels), for the desktop builds instead of the system's libgme
PCLIBS  = libavformat libavcodec libswscale libswresample libavutil alsa libopenmpt libsidplayfp $(if $(SIM_GME),,libgme)
SIMGME  = $(if $(SIM_GME),-I$(SIM_GME)/include,)
SIMGMEL = $(if $(SIM_GME),$(SIM_GME)/lib/libgme.a,)
sim: $(SRC) $(CXXSRC) $(HDR)
	$(MAKE) -C $(XSF) static
	mkdir -p build && $(CXX) -O1 -g -Wall -Isrc $$(pkg-config --cflags libsidplayfp) -c -o build/synth_sid-host.o $(CXXSRC)
	$(CC) -O1 -g $(WARN) -DNZUI_SDL -Inzui $(SIMGME) $$(sdl2-config --cflags) $$(pkg-config --cflags $(PCLIBS)) \
		-I$(XSF) -o $(NAME)-sim $(SRC) build/synth_sid-host.o $(XSF)/build/libnzxsf.a $(SIMGMEL) $$(sdl2-config --libs) $$(pkg-config --libs $(PCLIBS)) -lz -lstdc++ -lpthread -ldl -lm

deb: $(NAME)
	./nz-mkdeb --name $(NAME) --version $(VERSION) --exec $(NAME) --title "Media Player" \
		--comment "Movies, music and streams" --section video \
		--description "Movies, music and streams: files, a queue, .m3u lists" \
		--depends "libc6 (>= 2.38), ffmpeg, libasound2t64 | libasound2, fonts-dejavu-core, libopenmpt0t64 | libopenmpt0, libgme0, libsidplayfp6, libnzxsf1"

# the player with a stand-in for the GPU decoder, to test that code path on a PC
fake: sim tests/hwdec_fake.c
	$(CC) -O1 -g $(WARN) -DNZUI_SDL -Inzui -Isrc $(SIMGME) $$(sdl2-config --cflags) $$(pkg-config --cflags $(PCLIBS)) \
		-I$(XSF) -o $(NAME)-fake $(filter-out src/hwdec.c,$(SRC)) build/synth_sid-host.o $(XSF)/build/libnzxsf.a $(SIMGMEL) tests/hwdec_fake.c $$(sdl2-config --libs) $$(pkg-config --libs $(PCLIBS)) -lz -lstdc++ -lpthread -ldl -lm

check: sim fake
	tests/run-tests.sh ./$(NAME)-sim
	NZP_TEST_FAKE=1 tests/run-tests.sh ./$(NAME)-fake

clean:
	rm -rf $(NAME) $(NAME)-sim $(NAME)-fake build *.deb

.PHONY: sim fake deb check clean
