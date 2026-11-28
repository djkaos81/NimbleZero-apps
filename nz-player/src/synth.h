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
#ifdef __cplusplus
}
#endif
#endif
