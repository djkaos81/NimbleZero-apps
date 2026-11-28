/* SPDX-License-Identifier: GPL-2.0-only
 * nz-player - movie and IPTV player for NimbleZero.  Shared declarations. */
#ifndef NZP_H
#define NZP_H
#include <stddef.h>
#include <stdint.h>
#include "synth.h"
#include "nzui_kit.h"   /* nzui.h and the shared look of NimbleZero apps (SDK) */

#define NZP_VERSION "0.5.5"
#define SCR_W 320
#define SCR_H 170

/* ---------------- settings (config.c) ---------------- */
struct config {
	int buffer_ms;     /* how much of a network stream is collected before it plays */
	int reconnect;     /* reopen a live stream that ends or fails */
	int scaler;        /* 0 fast bilinear, 1 bilinear, 2 bicubic, 3 Lanczos */
	int aspect;        /* 0 fit, 1 fill (crop), 2 stretch */
	int speed;         /* 0 auto, 1 full quality, 2 fast, 3 fastest */
	int seek_s;        /* seconds per left/right press */
	int resume;        /* continue videos where they were stopped */
	int resume_music;  /* continue sound files where they were stopped */
	int av_delay_ms;   /* > 0: sound later against the picture, < 0: earlier */
	int volume;        /* 0..100, applied to this player's sound only */
	int show_info;     /* technical overlay */
	int subs;          /* subtitles on when a video starts */
	int sub_size;      /* 0 small, 1 normal, 2 large */
	int hwdec;         /* decode H.264 on the GPU when the system offers it */
	int move_on_min;   /* a live stream played from the queue gives way to the next entry after this (0: never) */
	int viz;           /* Now Playing: the view a song starts in, VIZ_COVER (cover art or its titles) .. VIZ_VU */
	int mini_viz;      /* the small visualizer under the titles in the cover view: VIZ_SPECTRUM .. VIZ_PATTERN, 0 none (saved as mini_view) */
	int gapless;       /* sound files from the queue follow each other without a pause */
	int screen_off_play;   /* the screen may switch off while sound without a picture plays */
	char user_agent[160];
	char dir[2][512];  /* last folder of tab Browse; [1] is no longer used */
};
extern struct config cfg;
void   cfg_load(void);
void   cfg_save(void);
double resume_get(const char *path);
void   resume_set(const char *path, double pos);   /* pos <= 0 forgets the entry */
void   cfg_path(char *out, size_t n, const char *name);  /* a file in the settings folder (made if missing) */

/* ---------------- lists of things to play (queue.c) ---------------- */
struct item { char *url, *title, *ua, *ref; };
struct ilist { struct item *it; int n, cap; };
extern struct ilist queue;               /* tab Playlist */
extern int queue_cur;                    /* entry of the queue playing or played last, -1 none */
int  il_add(struct ilist *l, const char *url, const char *title, const char *ua, const char *ref);   /* 0 ok */
void il_del(struct ilist *l, int i);
void il_clear(struct ilist *l);
int  il_swap(struct ilist *l, int i, int j);
int  il_add_m3u(struct ilist *l, const char *path, const char *group);   /* added, -1 unreadable; group NULL: all */
int  il_add_dir(struct ilist *l, const char *dir, int depth);           /* playable files, sub-folders too */
int  il_save_m3u(const struct ilist *l, const char *path);
int  is_media(const char *name);         /* a file name the player plays */
int  is_list(const char *name);          /* .m3u, .m3u8 */
void queue_load(void);
void queue_save(void);

/* ---------------- screen and keys (plat.c) ---------------- */
int  plat_init(void);
void plat_quit(void);
void plat_present(void);                                /* nzui_fb -> screen */
void plat_present_stats(double *avg_ms, double *max_ms); /* since the last call */
int  plat_poll(struct nzui_event *ev, int timeout_ms);  /* 1 key, 0 nothing, -1 leave */
const char *plat_output(void);
void plat_allow_idle(int ok);                            /* may the screen switch off when no key is pressed? */
int    plat_screen_off(void);         /* the screen is off (nothing needs drawing) */

/* ---------------- sound output (audio.c) ---------------- */
int    aout_open(int rate, int channels);               /* signed 16 bit; never fails: falls back to "none" */
void   aout_close(void);
void   aout_write(const int16_t *s, int frames);        /* blocks while the device is full */
double aout_latency(void);                              /* seconds written but not heard yet */
void   aout_flush(void);
const char *aout_name(void);

/* ---------------- playlists (m3u.c) ---------------- */
struct chan { char *name, *group, *url, *ua, *ref; };
struct m3u { struct chan *c; int n; char **groups; int ngroups; };
int  m3u_load(const char *path, struct m3u *out);       /* 0 ok, 1 it is an HLS stream description, -1 unreadable */
void m3u_free(struct m3u *m);
int  is_url(const char *s);

/* ---------------- GPU decoder and scaler (hwdec.c) ---------------- */
struct hwdec; struct AVCodecParameters; struct AVStream; struct AVPacket;
int  hw_usable(const struct AVCodecParameters *par);
struct hwdec *hw_open(const struct AVStream *st);
void hw_close(struct hwdec *h);
int  hw_can_send(struct hwdec *h);
int  hw_wants_more(struct hwdec *h);
int  hw_ended(struct hwdec *h);
int  hw_send(struct hwdec *h, const struct AVPacket *pkt);
int  hw_next(struct hwdec *h, double *pts);
void hw_skip(struct hwdec *h);
void hw_size(struct hwdec *h, int *w, int *hgt);
int  hw_gpu_mem_mb(void);
#define HW_MIN_GPU_MB 64     /* GPU memory the decoder needs (gpu_mem in config.txt) */
int  hw_scale_begin(struct hwdec *h, int w, int hgt);
int  hw_scale_end(struct hwdec *h, const uint8_t **px, int *stride, int *got_w, int *got_h);
int  hw_flush(struct hwdec *h);
void hw_wait(struct hwdec *h, int ms);

/* subs.c */
struct AVCodecParameters; struct AVPacket;
int  sub_text_ok(void);
int  sub_can_show(const struct AVCodecParameters *par);
int  sub_start(const struct AVCodecParameters *par, int tb_num, int tb_den);
void sub_stop(void);
void sub_packet(const struct AVPacket *pkt, int tb_num, int tb_den);
void sub_flush(void);
int  sub_load_file(const char *path);
int  sub_due(double t);
void sub_draw(uint16_t *fb, double t, int dx, int dy, int dw, int dh, int vw, int vh, int lift);

void rgb24_to_rgb565(uint16_t *dst, int dstride_px, const uint8_t *src, int sstride, int w, int h);
void yuv420_to_rgb565(uint16_t *dst, int dstride_px, const uint8_t *y, int ystride, const uint8_t *u, const uint8_t *v, int cstride,
                      int w, int h, int bt709, int full_range);   /* yuv565.c */

/* ---------------- playback engine (player.c) ---------------- */
enum pl_state { PL_OPENING, PL_BUFFERING, PL_PLAYING, PL_PAUSED, PL_ENDED, PL_ERROR };
struct pl_info {
	char vcodec[24], acodec[24], alang[8], sink[8];
	int w, h, rate, channels, n_audio, audio_no, level, net, live, seekable, has_video, has_audio, hw;
	int hw_fails;      /* times the GPU decoder gave up on this video (the software decoder took over) */
	int hw_lowmem;     /* MB of GPU memory, if that is too little for the GPU decoder and why this video is decoded in software; else 0 */
	double fps, buffered, buffer_need, v_kbps;
	unsigned long shown, dropped, dropped_late, dropped_disp, decoded;
	char format[48];   /* computed music: "XM module", "Nintendo NES", "C64 SID"; else empty */
	int song, songs;   /* computed music with several songs: this one (1..) and how many */   /* late: out of the decoder too late; disp: the screen loop came too late */
};
void   pl_open(const char *url, const char *ua, const char *referer, double start_pos);
void   pl_close(void);
struct pl_meta { char title[256], artist[256], album[256], track[256], date[256]; };
void   pl_meta(struct pl_meta *m);      /* titles of the file playing */
int    pl_cover(uint16_t *out, int size);   /* cover art fitted into size x size RGB565; 1 if there is one */
int    pl_image_file(const char *path, uint16_t *out, int size);   /* a JPEG or PNG fitted the same way; 1 ok */
int    pl_viz(int16_t *stereo, int n);  /* the n frames heard now; returns the sample rate (0: none yet) */
void   pl_set_next(const char *url);
struct synth_voices;
int    pl_voices(struct synth_voices *v);    /* voices of the music heard now (synth.h); their number, 0 none */
void   pl_voice_mute(uint64_t mask);         /* bit v: voice v muted */
int    pl_pattern(int p, int r0, int nr, int c0, int nc, uint8_t *cells);   /* see synth_pattern */
/* visualizers (viz.c) */
enum { VIZ_COVER, VIZ_SPECTRUM, VIZ_SCOPE, VIZ_VU, VIZ_VOICES, VIZ_PATTERN, VIZ_COUNT };
int    viz_available(int kind);           /* 0 if the music heard now has nothing to show in it */
#define VIZ_GROUP 9                       /* voices the digit keys reach: those of group viz_group */
extern int viz_group;
extern const char *const viz_names[VIZ_COUNT];
void   viz_draw(int kind, int x, int y, int w, int h);    /* gapless: a local sound file to read on with at the end (NULL: none) */
int    pl_track(void);                  /* counts the changes to the next file made that way */
enum pl_state pl_state(void);
const char *pl_error(void);
double pl_position(void);            /* seconds from the start */
double pl_duration(void);            /* 0 if unknown (live) */
int    pl_seek_rel(double seconds);  /* -1 if the stream cannot seek */
int    pl_seek_abs(double seconds);
void   pl_pause(int on);
int    pl_paused(void);
int    pl_cycle_subs(char *name, size_t n);   /* next subtitle track: its number, 0 = off, -1 = the video has none */
int    pl_sub_due(void);             /* the subtitle on the screen needs redrawing */
void   pl_sub_draw(uint16_t *fb, int lift);   /* draw it over the picture, text raised by lift lines */
int    pl_cycle_audio(void);         /* number of the sound track now selected, 0 if there is only one */
void   pl_info(struct pl_info *i);
/* Copy the picture that is due into fb (SCR_W x SCR_H, RGB565).  Returns 1 if fb changed;
 * *wait_ms is how long until the next picture is due. */
int    pl_refresh(uint16_t *fb, int *wait_ms);
#endif
