/* SPDX-License-Identifier: GPL-2.0-only
 * nz-player - music that is computed, not decoded: tracker modules (libopenmpt), game
 * console music (libgme), C64 SID tunes (libsidplayfp, synth_sid.cpp) and PlayStation, DS,
 * GBA and N64 music (PSF, PSF2, 2SF, GSF, USF: nz-lib-xsf).
 *
 * Such a file reaches the rest of the player as plain sound: an FFmpeg input of raw 16-bit
 * stereo (48 kHz; 44.1 kHz for PSF and PSF2) whose bytes are rendered on demand (synth_avio).
 * Seeking, the clock, the visualizers and gapless playback then work as for any sound file.
 *
 * A file with several songs (an NSF, a SID with sub-tunes) plays one song per opening; the
 * song is given after the path as "#nzsong=N" (1 = first).  Music that would loop forever
 * gets a length (from the file, else 2:30 for console music, 3:00 for SID) and fades out.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
#include <libopenmpt/libopenmpt.h>
#include <gme/gme.h>
#include <nzxsf.h>
#include "nzp.h"

#define FADE_S 8.0

struct synth {
	int kind;                                /* SYN_MOD, SYN_GME, SYN_SID */
	openmpt_module *mod;
	Music_Emu *gme;
	struct sid *sid;
	nzxsf *xsf;
	int rate;                                /* frames per second */
	int song, songs;                         /* song: 0-based */
	long long pos, total;                    /* frames rendered so far, frames in all (0: unknown) */
	long long fade_from;                     /* frame where the fade-out begins (0: none) */
	char title[256], artist[256], album[256], date[128], format[48];
};

static int has_ext(const char *p, const char *list)
{
	const char *dot = strrchr(p, '.'); size_t n;
	if (!dot || strchr(dot, '/')) return 0;
	n = strlen(++dot);
	for (const char *s = list; *s; ) {
		const char *e = strchr(s, ' '); size_t l = e ? (size_t)(e - s) : strlen(s);
		if (l == n && !strncasecmp(s, dot, n)) return 1;
		s += l; while (*s == ' ') s++;
	}
	return 0;
}

#define MOD_EXT "mod xm it s3m mptm stm stx 669 amf ams c67 dbm digi dmf dsm dsym dtm far fmt gdm ice imf ims j2b m15 mdl med mms mo3 mt2 mtm mus nst okt plm psm pt36 ptm puma rtm sfx sfx2 smod st stk stp symmod ult umx wow xmf"
#define GME_EXT "nsf nsfe spc vgm vgz gbs hes kss ay sap gym"
#define SID_EXT "sid psid rsid"
#define XSF_EXT "psf minipsf psf2 minipsf2 2sf mini2sf gsf minigsf usf miniusf"

int synth_kind(const char *path)
{
	char p[1024]; char *h;
	snprintf(p, sizeof(p), "%s", path);
	if ((h = strstr(p, "#nzsong="))) *h = 0;
	if (is_url(p)) return 0;
	if (has_ext(p, MOD_EXT)) return SYN_MOD;
	if (has_ext(p, GME_EXT)) return SYN_GME;
	if (has_ext(p, SID_EXT)) return SYN_SID;
	if (has_ext(p, XSF_EXT)) return SYN_XSF;
	return 0;
}
const char *synth_extensions(void) { return MOD_EXT " " GME_EXT " " SID_EXT " " XSF_EXT; }

static void cp(char *d, size_t n, const char *s) { snprintf(d, n, "%s", s ? s : ""); }

static void *load(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb"); long sz; void *b;
	if (!f) return NULL;
	if (fseek(f, 0, SEEK_END) || (sz = ftell(f)) <= 0 || sz > (64 << 20) || fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
	if ((b = malloc((size_t)sz)) && fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); b = NULL; }
	fclose(f); *n = (size_t)sz;
	return b;
}

static void meta_mod(struct synth *s)
{
	static const char *const k[3] = { "title", "artist", "date" };
	char *d[3] = { s->title, s->artist, s->date };
	for (int i = 0; i < 3; i++) { const char *v = openmpt_module_get_metadata(s->mod, k[i]); cp(d[i], i == 2 ? sizeof(s->date) : sizeof(s->title), v); openmpt_free_string(v); }
	{ const char *v = openmpt_module_get_metadata(s->mod, "type_long");   /* "FastTracker II", "Impulse Tracker" */
	  cp(s->format, sizeof(s->format), v); openmpt_free_string(v); }
}

struct synth *synth_open(const char *url, char *err, size_t errn)
{
	char path[1024]; char *h; struct synth *s = calloc(1, sizeof(*s)); int want = 0;
	snprintf(path, sizeof(path), "%s", url);
	if ((h = strstr(path, "#nzsong="))) { want = atoi(h + 8) - 1; *h = 0; }
	if (want < 0) want = 0;
	if (!s) { snprintf(err, errn, "out of memory"); return NULL; }
	s->kind = synth_kind(path); s->rate = SYNTH_RATE;
	if (s->kind == SYN_MOD) {
		size_t n = 0; void *b = load(path, &n);
		if (b) s->mod = openmpt_module_create_from_memory2(b, n, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
		free(b);
		if (!s->mod) { snprintf(err, errn, "Not a module libopenmpt can play"); free(s); return NULL; }
		s->songs = openmpt_module_get_num_subsongs(s->mod);
		if (s->songs < 1) s->songs = 1;
		s->song = want < s->songs ? want : 0;
		if (s->songs > 1) openmpt_module_select_subsong(s->mod, s->song);
		openmpt_module_set_repeat_count(s->mod, 0);
		s->total = (long long)(openmpt_module_get_duration_seconds(s->mod) * SYNTH_RATE);
		meta_mod(s);
	} else if (s->kind == SYN_GME) {
		gme_info_t *in = NULL; gme_err_t e = gme_open_file(path, &s->gme, SYNTH_RATE);
		if (e || !s->gme) { snprintf(err, errn, "%s", e ? e : "Cannot open"); free(s); return NULL; }
		s->songs = gme_track_count(s->gme);
		if (s->songs < 1) s->songs = 1;
		s->song = want < s->songs ? want : 0;
		if ((e = gme_start_track(s->gme, s->song))) { snprintf(err, errn, "%s", e); gme_delete(s->gme); free(s); return NULL; }
		if (!gme_track_info(s->gme, &in, s->song) && in) {
			/* the length the file gives, or two loops after the intro, or 2:30 (libgme) */
			long long ms = in->length > 0 ? in->length : in->play_length;
			cp(s->title, sizeof(s->title), in->song); cp(s->album, sizeof(s->album), in->game);
			cp(s->artist, sizeof(s->artist), in->author); cp(s->date, sizeof(s->date), in->copyright);
			snprintf(s->format, sizeof(s->format), "%s", in->system && *in->system ? in->system : gme_type_system(gme_type(s->gme)));
			s->total = ms * SYNTH_RATE / 1000;
			if (in->length <= 0 || in->loop_length > 0) s->fade_from = s->total - (long long)(FADE_S * SYNTH_RATE);
			gme_free_info(in);
		}
		if (s->fade_from > 0) gme_set_fade(s->gme, (int)(s->fade_from * 1000 / SYNTH_RATE));
	} else if (s->kind == SYN_SID) {
		const char *t[3] = { NULL, NULL, NULL }; double len = 0;
		if (!(s->sid = sid_open(path, want, SYNTH_RATE, err, errn))) { free(s); return NULL; }
		s->songs = sid_songs(s->sid); s->song = sid_song(s->sid);
		sid_info(s->sid, &t[0], &t[1], &t[2], &len);
		cp(s->title, sizeof(s->title), t[0]); cp(s->artist, sizeof(s->artist), t[1]); cp(s->date, sizeof(s->date), t[2]);
		snprintf(s->format, sizeof(s->format), "C64 SID");
		s->total = (long long)((len > 0 ? len : 180.0) * SYNTH_RATE);
		if (len <= 0) s->fade_from = s->total - (long long)(5.0 * SYNTH_RATE);
	} else if (s->kind == SYN_XSF) {
		int code = 0, len, fade; const char *t;
		if (!(s->xsf = nzxsf_open(path, &code, err, errn))) { free(s); return NULL; }
		s->rate = nzxsf_rate(s->xsf); s->songs = 1;
		cp(s->title, sizeof(s->title), nzxsf_tag(s->xsf, "title"));
		cp(s->artist, sizeof(s->artist), nzxsf_tag(s->xsf, "artist"));
		cp(s->album, sizeof(s->album), nzxsf_tag(s->xsf, "game"));
		cp(s->date, sizeof(s->date), (t = nzxsf_tag(s->xsf, "year")) ? t : nzxsf_tag(s->xsf, "copyright"));
		cp(s->format, sizeof(s->format), nzxsf_system(s->xsf));
		len = nzxsf_length_ms(s->xsf); fade = nzxsf_fade_ms(s->xsf);
		if (len > 0) s->total = (long long)(len + (fade > 0 ? fade : 0)) * s->rate / 1000;   /* the library fades */
		else { s->total = 150LL * s->rate; s->fade_from = s->total - (long long)(FADE_S * s->rate); }
	} else { snprintf(err, errn, "Unknown format"); free(s); return NULL; }
	return s;
}

void synth_close(struct synth *s)
{
	if (!s) return;
	if (s->mod) openmpt_module_destroy(s->mod);
	if (s->gme) gme_delete(s->gme);
	if (s->sid) sid_close(s->sid);
	if (s->xsf) nzxsf_close(s->xsf);
	free(s);
}

/* frames of stereo s16 into buf; 0 at the end */
int synth_render(struct synth *s, int16_t *buf, int frames)
{
	int n = 0;
	if (s->total > 0 && s->pos >= s->total) return 0;
	if (s->total > 0 && s->pos + frames > s->total) frames = (int)(s->total - s->pos);
	if (s->kind == SYN_MOD) n = (int)openmpt_module_read_interleaved_stereo(s->mod, s->rate, (size_t)frames, buf);
	else if (s->kind == SYN_GME) { if (gme_track_ended(s->gme) || gme_play(s->gme, frames * 2, buf)) return 0; n = frames; }
	else if (s->kind == SYN_SID) n = sid_render(s->sid, buf, frames);
	else if (s->kind == SYN_XSF) n = nzxsf_render(s->xsf, buf, frames);
	if (n <= 0) return 0;
	if ((s->kind == SYN_SID || s->kind == SYN_XSF) && s->fade_from > 0 && s->pos + n > s->fade_from) {   /* libgme fades by itself */
		double len = (double)(s->total - s->fade_from);
		for (int i = 0; i < n; i++) {
			long long p = s->pos + i;
			if (p < s->fade_from) continue;
			double g = 1.0 - (double)(p - s->fade_from) / len; if (g < 0) g = 0;
			buf[i * 2] = (int16_t)(buf[i * 2] * g); buf[i * 2 + 1] = (int16_t)(buf[i * 2 + 1] * g);
		}
	}
	s->pos += n;
	return n;
}

/* to frame f; -1 if this music cannot go there */
int synth_seek(struct synth *s, long long f)
{
	if (f < 0) f = 0;
	if (s->kind == SYN_MOD) { openmpt_module_set_position_seconds(s->mod, (double)f / s->rate); s->pos = f; return 0; }
	if (s->kind == SYN_GME) { if (gme_seek(s->gme, (int)(f * 1000 / s->rate))) return -1; s->pos = f; return 0; }
	if (s->kind == SYN_SID || s->kind == SYN_XSF) {   /* only by playing it through, silently */
		int16_t tmp[4096 * 2];
		if (f < s->pos) { if (s->kind == SYN_SID ? sid_restart(s->sid) : nzxsf_restart(s->xsf)) return -1; s->pos = 0; }
		while (s->pos < f) {
			int k = f - s->pos > 4096 ? 4096 : (int)(f - s->pos);
			int n = s->kind == SYN_SID ? sid_render(s->sid, tmp, k) : nzxsf_render(s->xsf, tmp, k);
			if (n <= 0) return -1;
			s->pos += n;
		}
		return 0;
	}
	return -1;
}

/* ---- the FFmpeg input: raw s16le stereo rendered on demand ---- */
struct sav { struct synth *s; long long bpos; };   /* bpos: byte position of the reader */

static int sav_read(void *o, uint8_t *b, int n)
{
	struct sav *v = o; int fr = n / 4, got;
	if (fr <= 0) return AVERROR(EINVAL);
	if (v->bpos / 4 != v->s->pos && synth_seek(v->s, v->bpos / 4)) return AVERROR(EIO);
	got = synth_render(v->s, (int16_t *)b, fr);
	if (got <= 0) return AVERROR_EOF;
	v->bpos += (long long)got * 4;
	return got * 4;
}
static int64_t sav_seek(void *o, int64_t off, int whence)
{
	struct sav *v = o; long long total = v->s->total * 4;
	whence &= ~AVSEEK_FORCE;
	if (whence == AVSEEK_SIZE) return total > 0 ? total : AVERROR(ENOSYS);
	if (whence == SEEK_CUR) off += v->bpos;
	else if (whence == SEEK_END) { if (total <= 0) return AVERROR(ENOSYS); off += total; }
	off &= ~3LL;
	if (off < 0) return AVERROR(EINVAL);
	v->bpos = off;                           /* rendered from there at the next read */
	return off;
}

/* Opens url as an FFmpeg input of raw sound; 0 ok, else an error code with err set */
int synth_avio_open(AVFormatContext **ic, const char *url, char *err, size_t errn)
{
	struct synth *s = synth_open(url, err, errn); struct sav *v; AVIOContext *pb; uint8_t *buf;
	AVDictionary *o = NULL; char t[32]; int r;
	if (!s) return AVERROR_INVALIDDATA;
	v = av_mallocz(sizeof(*v)); buf = av_malloc(16384);
	if (!v || !buf || !(pb = avio_alloc_context(buf, 16384, 0, v, sav_read, NULL, sav_seek))) { av_free(v); av_free(buf); synth_close(s); snprintf(err, errn, "out of memory"); return AVERROR(ENOMEM); }
	v->s = s;
	pb->seekable = AVIO_SEEKABLE_NORMAL;
	if (!*ic && !(*ic = avformat_alloc_context())) { avio_context_free(&pb); av_free(buf); av_free(v); synth_close(s); return AVERROR(ENOMEM); }
	(*ic)->pb = pb; (*ic)->flags |= AVFMT_FLAG_CUSTOM_IO;
	snprintf(t, sizeof(t), "%d", s->rate);
	av_dict_set(&o, "sample_rate", t, 0); av_dict_set(&o, "ch_layout", "stereo", 0);
	r = avformat_open_input(ic, NULL, av_find_input_format("s16le"), &o);
	av_dict_free(&o);
	if (r < 0) { *ic = NULL; av_freep(&pb->buffer); avio_context_free(&pb); av_free(v); synth_close(s); snprintf(err, errn, "Cannot open"); return r; }
	if (s->title[0]) av_dict_set(&(*ic)->metadata, "title", s->title, 0);
	if (s->artist[0]) av_dict_set(&(*ic)->metadata, "artist", s->artist, 0);
	if (s->album[0]) av_dict_set(&(*ic)->metadata, "album", s->album, 0);
	if (s->date[0]) av_dict_set(&(*ic)->metadata, "date", s->date, 0);
	snprintf(t, sizeof(t), "%d/%d", s->song + 1, s->songs);
	if (s->songs > 1) av_dict_set(&(*ic)->metadata, "track", t, 0);
	av_dict_set(&(*ic)->metadata, "nz_format", s->format, 0);
	av_dict_set_int(&(*ic)->metadata, "nz_song", s->song + 1, 0);
	av_dict_set_int(&(*ic)->metadata, "nz_songs", s->songs, 0);
	if (s->total > 0) (*ic)->duration = s->total * AV_TIME_BASE / s->rate;
	return 0;
}

/* closes an input from avformat_open_input or synth_avio_open */
void synth_close_input(AVFormatContext **ic)
{
	AVIOContext *pb;
	if (!*ic) return;
	pb = ((*ic)->flags & AVFMT_FLAG_CUSTOM_IO) ? (*ic)->pb : NULL;
	avformat_close_input(ic);
	if (pb) { struct sav *v = pb->opaque; if (v) synth_close(v->s); av_free(v); av_freep(&pb->buffer); avio_context_free(&pb); }
}
