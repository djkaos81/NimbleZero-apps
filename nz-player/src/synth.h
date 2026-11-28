/* SPDX-License-Identifier: GPL-2.0-only
 * nz-player - computed music (synth.c, synth_sid.cpp) */
#ifndef NZP_SYNTH_H
#define NZP_SYNTH_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SYNTH_RATE 48000
enum { SYN_MOD = 1, SYN_GME, SYN_SID, SYN_XSF };
struct AVFormatContext;
int  synth_kind(const char *path);                 /* 0 if not computed music */
const char *synth_extensions(void);                /* space-separated */
int  synth_avio_open(struct AVFormatContext **ic, const char *url, char *err, size_t errn);
void synth_close_input(struct AVFormatContext **ic);

struct sid;
struct sid *sid_open(const char *path, int song, int rate, char *err, size_t errn);
void sid_close(struct sid *s);
int  sid_songs(struct sid *s);
int  sid_song(struct sid *s);
void sid_info(struct sid *s, const char **title, const char **author, const char **released, double *len);
int  sid_restart(struct sid *s);
int  sid_render(struct sid *s, int16_t *buf, int frames);
int  sid_chips(struct sid *s);                     /* SID chips the tune uses, 1 to 3 */
int  sid_regs(struct sid *s, int chip, uint8_t regs[32]);
void sid_mute(struct sid *s, unsigned mask);       /* bit 3 * chip + voice */

/* ---- voices: what each voice (chip channel, tracker channel) is doing, for the voice and
 * pattern views; times are frames of the music (synth.c) ---- */
#define SYNTH_VOICES 64
struct synth;
struct synth_voices {
	int n;                                   /* voices, 0 if this music has none to show */
	int levels;                              /* 1 if lv is known (else only names and muting) */
	uint16_t lv[SYNTH_VOICES];               /* 0 to 32767 */
	uint64_t mute;                           /* bit v: voice v muted */
	char name[SYNTH_VOICES][12];
	int order, pattern, row, rows;           /* trackers: where the music is; pattern -1 otherwise */
	int patterns;                            /* 1 if the pattern view can show this music */
};
struct synth *synth_of_input(struct AVFormatContext *ic);   /* NULL if not computed music */
int  synth_rate(struct synth *s);
void synth_voices(struct synth *s, long long frame, struct synth_voices *v);
void synth_set_mute(struct synth *s, uint64_t mask);
/* trackers: rows r0 .. r0 + nr - 1 of pattern p, channels c0 .. c0 + nc - 1, as note (0 none,
 * 1-120 C-0.., 254 cut, 255 off) and instrument per cell, into cells (2 bytes each); rows of the
 * pattern, 0 if it has none */
int  synth_pattern(struct synth *s, int p, int r0, int nr, int c0, int nc, uint8_t *cells);
#ifdef __cplusplus
}
#endif
#endif
