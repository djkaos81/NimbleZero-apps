# nz-lib-xsf - PSF, PSF2, 2SF, GSF and USF in one library (libnzxsf.so.1) for NimbleZero
#
#   make                        libnzxsf.so.1.0.0 for this machine
#   make CROSS=aarch64-linux-   for the Cardputer Zero (NimbleZero SDK compiler)
#   make install DESTDIR=...    /usr/lib/libnzxsf.so*, /usr/include/nzxsf.h
#   make static                 libnzxsf.a (for the desktop simulator of the Media Player)
CROSS   ?=
CC      = $(CROSS)gcc
CXX     = $(CROSS)g++
OPT     ?= -O2
CFLAGS  = $(OPT) -fPIC -w -Isrc -Isrc/usf -DNDEBUG
CXXFLAGS = $(OPT) -fPIC -w -std=gnu++17 -Icompat -Isrc -Isrc/psf -Isrc/2sf -Isrc/gsf/vbam -DNDEBUG
B       = build$(if $(CROSS),-cross,)

PSF = src/psf/corlett.cc src/psf/eng_psf.cc src/psf/eng_psf2.cc src/psf/psx.cc src/psf/psx_hw.cc \
      src/psf/peops/spu.cc src/psf/peops2/dma.cc src/psf/peops2/registers.cc src/psf/peops2/spu.cc
NDS = src/2sf/XSFFile.cc src/2sf/sndif2sf.cc $(addprefix src/2sf/desmume/,armcpu.cc arm_instructions.cc bios.cc cp15.cc \
      emufile.cc FIFO.cc firmware.cc mc.cc metaspu.cc MMU.cc NDSSystem.cc readwrite.cc slot1.cc slot1_retail.cc SPU.cc \
      thumb_instructions.cc) $(wildcard src/2sf/spu/*.cc)
GBA = $(wildcard src/gsf/vbam/apu/*.cpp) $(addprefix src/gsf/vbam/gba/,Sound.cpp GBA.cpp GBA-thumb.cpp GBA-arm.cpp bios.cpp)
N64 = $(addprefix src/usf/,ai/ai_controller.c api/callbacks.c debugger/dbg_decoder.c main/main.c main/rom.c main/savestates.c \
      main/util.c memory/memory.c pi/cart_rom.c pi/pi_controller.c r4300/cached_interp.c r4300/cp0.c r4300/cp1.c \
      r4300/exception.c r4300/interupt.c r4300/mi_controller.c r4300/pure_interp.c r4300/r4300.c r4300/r4300_core.c \
      r4300/recomp.c r4300/reset.c r4300/tlb.c r4300/empty_dynarec.c rdp/rdp_core.c ri/rdram.c ri/rdram_detection_hack.c \
      ri/ri_controller.c rsp/rsp_core.c rsp_hle/alist.c rsp_hle/alist_audio.c rsp_hle/alist_naudio.c rsp_hle/alist_nead.c \
      rsp_hle/audio.c rsp_hle/cicx105.c rsp_hle/hle.c rsp_hle/hvqm.c rsp_hle/jpeg.c rsp_hle/memory.c rsp_hle/mp3.c \
      rsp_hle/musyx.c rsp_hle/plugin.c rsp_hle/re2.c rsp_lle/rsp.c si/cic.c si/game_controller.c si/n64_cic_nus_6105.c \
      si/pif.c si/si_controller.c usf/usf.c usf/barray.c usf/resampler.c vi/vi_controller.c)
LIB = src/psflib/psflib.c
SRC = nzxsf.cc $(PSF) $(NDS) $(GBA) $(N64) $(LIB)
OBJ = $(patsubst %,$(B)/%.o,$(SRC))

all: $(B)/libnzxsf.so.1.0.0
static: $(B)/libnzxsf.a

$(B)/%.c.o: %.c
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -c -o $@ $<
$(B)/%.cc.o: %.cc
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS) -c -o $@ $<
$(B)/%.cpp.o: %.cpp
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS) -c -o $@ $<

$(B)/libnzxsf.so.1.0.0: $(OBJ) nzxsf.map
	$(CXX) -shared -Wl,-soname,libnzxsf.so.1 -Wl,--version-script=nzxsf.map -Wl,--no-undefined -o $@ $(OBJ) -lz -lm
$(B)/libnzxsf.a: $(OBJ)
	rm -f $@; $(CROSS)ar rcs $@ $(OBJ)

install: $(B)/libnzxsf.so.1.0.0
	install -D -m 755 $< $(DESTDIR)/usr/lib/libnzxsf.so.1.0.0
	ln -sf libnzxsf.so.1.0.0 $(DESTDIR)/usr/lib/libnzxsf.so.1
	ln -sf libnzxsf.so.1 $(DESTDIR)/usr/lib/libnzxsf.so
	install -D -m 644 nzxsf.h $(DESTDIR)/usr/include/nzxsf.h

clean:
	rm -rf build build-cross
.PHONY: all static install clean
