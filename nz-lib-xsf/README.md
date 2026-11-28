# nz-lib-xsf

PSF, PSF2, 2SF, GSF and USF in one library for NimbleZero: the music of the PlayStation 1
and 2, Nintendo DS, Game Boy Advance and Nintendo 64, including "mini" files with their
libraries (`.minipsf` + `.psflib`, and so on). The Media Player (`nz-player`) uses it;
package `nz-lib-xsf` (`libnzxsf.so.1`).

One C interface, `nzxsf.h`: open a file, render 16-bit stereo, read its tags (title,
artist, game, year, length, fade). The library ends and fades the song as the file's tags
say; a file without a length plays on until the caller stops it.

| Format | Engine | Rate | Source |
|---|---|---|---|
| PSF, PSF2 | Audacious `psf` plugin: Audio Overload SDK (MIPS R3000, IOP), P.E.Op.S. SPU and SPU2 | 44100 Hz | audacious-plugins 4.6.2 (`419f26c`), `src/psf` |
| 2SF | Audacious `xsf` plugin: DeSmuME 0.9.9 (modified) | 48000 Hz | audacious-plugins 4.6.2, `src/xsf` |
| GSF | viogsf: VisualBoyAdvance-M GBA core | 48000 Hz | https://gitlab.com/kode54/viogsf `6c43a99` (2018-01-30) |
| USF | lazyusf2: mupen64plus core, cached interpreter, audio microcode by high-level emulation | 48000 Hz | https://gitlab.com/kode54/lazyusf2 `421f00b` (2022-03-09) |
| (all but PSF) | psflib: the PSF container, tags, `_lib` files | | https://gitlab.com/kode54/psflib `3bea757` (2022-01-30) |

No PlayStation BIOS is needed: the Audio Overload engine emulates what the music uses of the
BIOS and the IOP itself (Highly Experimental, the reference player, needs a Sony BIOS).

The PlayStation and DS engines keep their state in global variables, so only one file of
each of those kinds can be open at a time (`nzxsf_open` answers `NZXSF_BUSY`); the GBA
and N64 engines have no such limit.

## Building

    make                          # libnzxsf.so.1.0.0 for this machine (build/)
    make CROSS=aarch64-linux-     # for the Cardputer Zero with the NimbleZero SDK on PATH (build-cross/)
    make static                   # build/libnzxsf.a, for the desktop build of the Media Player
    make install DESTDIR=...      # /usr/lib/libnzxsf.so*, /usr/include/nzxsf.h

Needs zlib and a C++17 compiler.

## Changes to the sources taken in

- `compat/libaudcore/`: the few pieces of Audacious' libaudcore the PSF and 2SF code use
  (`Index<char>`, `strcmp_nocase`, byte-order macros).
- `src/psf/eng_psf.cc`, `eng_psf2.cc`: `psf_step()` / `psf2_step()`, one video frame of
  emulation (the body of the engines' own play loop), so that the library can render on
  demand. The Audacious plugin files (`plugin.cc`) and the SPX engine are not included.
- `src/psf/psx_hw.cc`: an interrupt routine of the emulated PS2 sound program that never
  returns (it ends in the IOP's "null" state; seen with the Final Fantasy X set) marks the
  emulation as failed instead of hanging; `nzxsf_open` tries the first half second and
  refuses such a file, `nzxsf_render` ends it.
- `src/psf/peops2/spu.cc`: silence is handed out too. The PSF2 sound chip left out every
  video frame of near silence, which put songs out of time (the PSF one does not).
- `src/2sf/`: the plugin file (`plugin.cc`) is not included; `nzxsf.cc` does its loading.
- `src/usf/rsp_hle/plugin.c`: `HleShowCFB` returned a value from a void function (an error
  for newer compilers).
- `src/usf/r4300/x86*/`: only their headers are used (the structures of the x86
  recompilers); the code runs on the cached interpreter.

## Licence

GPL-2.0-or-later as a whole (`COPYING`): DeSmuME, VisualBoyAdvance-M, mupen64plus and
P.E.Op.S. are GPL-2.0-or-later; Audio Overload, the Audacious plugin code and the 2SF
plugin code are BSD-3-Clause; psflib is MIT. Their licence texts are in their folders.
`nzxsf.h`, `nzxsf.cc`, `compat/` and the build files: GPL-2.0-or-later, NimbleZero.
