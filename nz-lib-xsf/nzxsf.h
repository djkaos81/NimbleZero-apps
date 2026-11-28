/* SPDX-License-Identifier: GPL-2.0-or-later
 * nz-lib-xsf - playing PSF, PSF2, 2SF, GSF and USF files (PlayStation 1 and 2, Nintendo DS,
 * Game Boy Advance and Nintendo 64 music), and their mini files with libraries.
 *
 * One C interface over the engines of other projects (see README.md):
 *   PSF, PSF2  Audacious' psf plugin (Audio Overload, P.E.Op.S. SPU)   44100 Hz
 *   2SF        Audacious' xsf plugin (DeSmuME)                          48000 Hz
 *   GSF        viogsf (VisualBoyAdvance-M)                              48000 Hz
 *   USF        lazyusf2 (mupen64plus), audio by its high-level emulation 48000 Hz
 * The PlayStation and DS engines keep their state in global variables: only one file of each
 * of those kinds can be open at a time (nzxsf_open says so with NZXSF_BUSY).
 */
#ifndef NZXSF_H
#define NZXSF_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define NZXSF_VERSION "1.0.1"
#define NZXSF_BUSY (-2)

typedef struct nzxsf nzxsf;

/* The kind of file by its first bytes: 0x01 PSF, 0x02 PSF2, 0x24 2SF, 0x22 GSF, 0x21 USF; 0 none. */
int nzxsf_probe(const char *path);

/* Opens a file (libraries are looked up next to it).  NULL on failure, with *err set to a short
 * reason (and *code to NZXSF_BUSY if another file of the same kind is open). */
nzxsf *nzxsf_open(const char *path, int *code, char *err, size_t errn);
void nzxsf_close(nzxsf *x);

int nzxsf_rate(const nzxsf *x);                     /* samples per second of the output */
/* Up to frames stereo frames of signed 16-bit sound; 0 at the end (or on an emulation error). */
int nzxsf_render(nzxsf *x, int16_t *buf, int frames);
/* Back to the start (for seeking back). 0 ok. */
int nzxsf_restart(nzxsf *x);

/* Tags of the file: "title", "artist", "game", "year", "copyright", ... (NULL if absent). */
const char *nzxsf_tag(const nzxsf *x, const char *name);
int nzxsf_length_ms(const nzxsf *x);                /* -1 if the file gives none */
int nzxsf_fade_ms(const nzxsf *x);                  /* -1 if the file gives none */
const char *nzxsf_system(const nzxsf *x);           /* "PlayStation", "Nintendo DS", ... */

#ifdef __cplusplus
}
#endif
#endif
