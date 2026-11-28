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
#include <pthread.h>
#include <libavutil/mem.h>
#include <libopenmpt/libopenmpt.h>
#include <libopenmpt/libopenmpt_ext.h>
#include <gme/gme.h>
#include <nzxsf.h>
#include "nzp.h"

#define FADE_S 8.0
#define STEP 512                                 /* frames between two looks at the voices */
#define RING 512                                 /* looks kept: about 5 s, more than is buffered */
#define PAT_CELLS (4 << 20)                      /* patterns of bigger modules are not kept */

/* libgme with NimbleZero's patch 0002 (nz-lib-libgme 0.2.4); without it SPC, VGM and GYM
 * show their voices without levels */
extern int gme_voice_levels(Music_Emu *, int levels[], int max) __attribute__((weak));

struct snap { long long pos; uint16_t lv[SYNTH_VOICES]; int16_t order, pattern, row; };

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
	/* voices (synth_voices): a look after every STEP frames rendered, in ring */
	int nv, levels; char names[SYNTH_VOICES][12];
	openmpt_module_ext *mx; openmpt_module_ext_interface_interactive ia; int has_ia;
	Music_Emu *shadow;                       /* NSF, GBS, ...: a copy that renders each voice apart, for levels */
	int gme_lv;                              /* SPC, VGM, GYM: levels from gme_voice_levels */
	int16_t *sh;                             /* STEP frames of the copy's 8 stereo voices */
	float env[9]; int env_ph[9], gate[9];    /* SID: envelopes followed from the registers */
	pthread_mutex_t lk; struct snap *ring; int rn, rh;   /* looks kept, next place */
	uint64_t mute; int mute_dirty;
	int npat, nch; int *pat_rows; uint8_t **pat;   /* trackers: note and instrument of every cell */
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

/* tracker channels, and the notes of every pattern (read now, while nothing else uses the module) */
static void mod_voices(struct synth *s)
{
	long long cells = 0;
	s->nch = openmpt_module_get_num_channels(s->mod);
	s->nv = s->nch < SYNTH_VOICES ? s->nch : SYNTH_VOICES; s->levels = 1;
	for (int c = 0; c < s->nv; c++) snprintf(s->names[c], sizeof(s->names[c]), "Ch %d", c + 1);
	s->npat = openmpt_module_get_num_patterns(s->mod);
	for (int p = 0; p < s->npat; p++) cells += (long long)openmpt_module_get_pattern_num_rows(s->mod, p) * s->nch;
	if (s->npat <= 0 || s->nch <= 0 || cells > PAT_CELLS || !(s->pat = calloc((size_t)s->npat, sizeof(*s->pat))) || !(s->pat_rows = calloc((size_t)s->npat, sizeof(int)))) {
		free(s->pat); s->pat = NULL; s->npat = 0; return;
	}
	for (int p = 0; p < s->npat; p++) {
		int rows = openmpt_module_get_pattern_num_rows(s->mod, p); uint8_t *c;
		if (rows <= 0 || !(c = malloc((size_t)rows * s->nch * 2))) continue;
		for (int r = 0; r < rows; r++)
			for (int ch = 0; ch < s->nch; ch++) {
				c[(r * s->nch + ch) * 2] = openmpt_module_get_pattern_row_channel_command(s->mod, p, r, ch, OPENMPT_MODULE_COMMAND_NOTE);
				c[(r * s->nch + ch) * 2 + 1] = openmpt_module_get_pattern_row_channel_command(s->mod, p, r, ch, OPENMPT_MODULE_COMMAND_INSTRUMENT);
			}
		s->pat[p] = c; s->pat_rows[p] = rows;
	}
}

/* console voices: names, and how their levels are found */
static void gme_voices(struct synth *s, const char *path)
{
	int t[SYNTH_VOICES];
	s->nv = gme_voice_count(s->gme);
	if (s->nv > SYNTH_VOICES) s->nv = SYNTH_VOICES;
	for (int v = 0; v < s->nv; v++) cp(s->names[v], sizeof(s->names[v]), gme_voice_name(s->gme, v));
	if (gme_voice_levels && gme_voice_levels(s->gme, t, SYNTH_VOICES) > 0) { s->gme_lv = s->levels = 1; return; }
	s->shadow = gme_new_emu_multi_channel(gme_type(s->gme), s->rate);
	if (s->shadow && gme_multi_channel(s->shadow) && !gme_load_file(s->shadow, path) && !gme_start_track(s->shadow, s->song)
	    && (s->sh = malloc(STEP * 16 * sizeof(int16_t)))) {
		if (s->fade_from > 0) gme_set_fade(s->shadow, (int)(s->fade_from * 1000 / s->rate));
		s->levels = 1;
	} else if (s->shadow) { gme_delete(s->shadow); s->shadow = NULL; }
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
		if (b && (s->mx = openmpt_module_ext_create_from_memory(b, n, NULL, NULL, NULL, NULL, NULL, NULL, NULL)))
			s->mod = openmpt_module_ext_get_module(s->mx);
		free(b);
		if (!s->mod) { snprintf(err, errn, "Not a module libopenmpt can play"); free(s); return NULL; }
		s->has_ia = openmpt_module_ext_get_interface(s->mx, LIBOPENMPT_EXT_C_INTERFACE_INTERACTIVE, &s->ia, sizeof(s->ia)) != 0;
		s->songs = openmpt_module_get_num_subsongs(s->mod);
		if (s->songs < 1) s->songs = 1;
		s->song = want < s->songs ? want : 0;
		if (s->songs > 1) openmpt_module_select_subsong(s->mod, s->song);
		openmpt_module_set_repeat_count(s->mod, 0);
		s->total = (long long)(openmpt_module_get_duration_seconds(s->mod) * SYNTH_RATE);
		meta_mod(s);
		mod_voices(s);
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
		gme_voices(s, path);
	} else if (s->kind == SYN_SID) {
		const char *t[3] = { NULL, NULL, NULL }; double len = 0;
		if (!(s->sid = sid_open(path, want, SYNTH_RATE, err, errn))) { free(s); return NULL; }
		s->songs = sid_songs(s->sid); s->song = sid_song(s->sid);
		sid_info(s->sid, &t[0], &t[1], &t[2], &len);
		cp(s->title, sizeof(s->title), t[0]); cp(s->artist, sizeof(s->artist), t[1]); cp(s->date, sizeof(s->date), t[2]);
		snprintf(s->format, sizeof(s->format), "C64 SID");
		s->total = (long long)((len > 0 ? len : 180.0) * SYNTH_RATE);
		if (len <= 0) s->fade_from = s->total - (long long)(5.0 * SYNTH_RATE);
		s->nv = 3 * sid_chips(s->sid); s->levels = 1;
		for (int v = 0; v < s->nv; v++)
			if (s->nv == 3) snprintf(s->names[v], sizeof(s->names[v]), "Voice %d", v + 1);
			else snprintf(s->names[v], sizeof(s->names[v]), "SID%d v%d", v / 3 + 1, v % 3 + 1);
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
	pthread_mutex_init(&s->lk, NULL);
	s->ring = calloc(RING, sizeof(struct snap));
	if (!s->ring) s->nv = 0;
	return s;
}

void synth_close(struct synth *s)
{
	if (!s) return;
	if (s->mx) openmpt_module_ext_destroy(s->mx);
	else if (s->mod) openmpt_module_destroy(s->mod);
	if (s->gme) gme_delete(s->gme);
	if (s->shadow) gme_delete(s->shadow);
	for (int i = 0; i < s->npat; i++) free(s->pat[i]);
	free(s->pat); free(s->pat_rows); free(s->sh); free(s->ring);
	pthread_mutex_destroy(&s->lk);
	if (s->sid) sid_close(s->sid);
	if (s->xsf) nzxsf_close(s->xsf);
	free(s);
}

/* frames of stereo s16 into buf; 0 at the end */
static int render_part(struct synth *s, int16_t *buf, int frames)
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

static void apply_mute(struct synth *s, uint64_t m)
{
	if (s->gme) { gme_mute_voices(s->gme, (int)m); if (s->shadow) gme_mute_voices(s->shadow, (int)m); }
	if (s->mod && s->has_ia) for (int c = 0; c < s->nch; c++) s->ia.set_channel_mute_status(s->mx, c, c < 64 && ((m >> c) & 1));
	if (s->sid) sid_mute(s->sid, (unsigned)m);
}

/* SID: the envelope of each voice followed from its gate bit and ADSR registers (the chip
 * does not tell its envelopes); times from the SID data sheet */
static void sid_look(struct synth *s, struct snap *sn, double dt)
{
	static const float att[16] = { .002f, .008f, .016f, .024f, .038f, .056f, .068f, .080f, .1f, .25f, .5f, .8f, 1, 3, 5, 8 };
	static const float dec[16] = { .006f, .024f, .048f, .072f, .114f, .168f, .204f, .24f, .3f, .75f, 1.5f, 2.4f, 3, 9, 15, 24 };
	for (int c = 0; c < s->nv / 3; c++) {
		uint8_t r[32];
		if (sid_regs(s->sid, c, r)) continue;
		for (int k = 0; k < 3; k++) {
			int v = c * 3 + k, ctl = r[k * 7 + 4], ad = r[k * 7 + 5], sr = r[k * 7 + 6], g = ctl & 1;
			float sus = (sr >> 4) / 15.0f, e = s->env[v];
			if (g && !s->gate[v]) s->env_ph[v] = 0;               /* gate on: attack */
			if (!g) s->env_ph[v] = 2;                             /* release */
			s->gate[v] = g;
			if (s->env_ph[v] == 0) { e += (float)dt / att[ad >> 4]; if (e >= 1) { e = 1; s->env_ph[v] = 1; } }
			else if (s->env_ph[v] == 1) { if (e > sus) { e -= (float)dt / dec[ad & 15]; if (e < sus) e = sus; } }
			else { e -= (float)dt / dec[sr & 15]; if (e < 0) e = 0; }
			s->env[v] = e;
			sn->lv[v] = (ctl & 0xF0) && !(ctl & 8) ? (uint16_t)(e * ((r[0x18] & 15) / 15.0f) * 32767) : 0;
		}
	}
}

static void look(struct synth *s, int frames)
{
	struct snap sn; memset(&sn, 0, sizeof(sn)); sn.pos = s->pos; sn.pattern = -1;
	if (s->mod) {
		sn.order = (int16_t)openmpt_module_get_current_order(s->mod);
		sn.pattern = (int16_t)openmpt_module_get_current_pattern(s->mod);
		sn.row = (int16_t)openmpt_module_get_current_row(s->mod);
		for (int c = 0; c < s->nv; c++) { float u = openmpt_module_get_current_channel_vu_mono(s->mod, c); sn.lv[c] = (uint16_t)(u > 1 ? 32767 : u < 0 ? 0 : u * 32767); }
	} else if (s->gme_lv) {
		int t[SYNTH_VOICES], n = gme_voice_levels(s->gme, t, SYNTH_VOICES);
		for (int v = 0; v < n && v < s->nv; v++) sn.lv[v] = (uint16_t)(t[v] < 0 ? 0 : t[v] > 32767 ? 32767 : t[v]);
	} else if (s->shadow) {                  /* the copy plays the same frames, each voice apart */
		if (gme_play(s->shadow, frames * 16, s->sh)) { gme_delete(s->shadow); s->shadow = NULL; s->levels = 0; }
		else for (int v = 0; v < 8 && v < s->nv; v++) {
			int lo[2] = { 32767, 32767 }, hi[2] = { -32768, -32768 }, r;
			for (int i = 0; i < frames; i++) for (int ch = 0; ch < 2; ch++) { int x = s->sh[i * 16 + v * 2 + ch]; if (x < lo[ch]) lo[ch] = x; if (x > hi[ch]) hi[ch] = x; }
			r = hi[0] - lo[0] > hi[1] - lo[1] ? hi[0] - lo[0] : hi[1] - lo[1];
			sn.lv[v] = (uint16_t)(r / 2 > 32767 ? 32767 : r / 2);
		}
	} else if (s->sid) sid_look(s, &sn, (double)frames / s->rate);
	pthread_mutex_lock(&s->lk);
	s->ring[s->rh] = sn; s->rh = (s->rh + 1) % RING; if (s->rn < RING) s->rn++;
	pthread_mutex_unlock(&s->lk);
}

int synth_render(struct synth *s, int16_t *buf, int frames)
{
	int done = 0;
	if (s->nv) {
		uint64_t m = 0; int d;
		pthread_mutex_lock(&s->lk); d = s->mute_dirty; m = s->mute; s->mute_dirty = 0; pthread_mutex_unlock(&s->lk);
		if (d) apply_mute(s, m);
	}
	while (done < frames) {
		int k = frames - done > STEP ? STEP : frames - done, n = render_part(s, buf + done * 2, k);
		if (n <= 0) break;
		done += n;
		if (s->nv) look(s, n);
	}
	return done;
}

static void forget_looks(struct synth *s) { if (s->nv) { pthread_mutex_lock(&s->lk); s->rn = 0; pthread_mutex_unlock(&s->lk); } }

/* to frame f; -1 if this music cannot go there */
int synth_seek(struct synth *s, long long f)
{
	if (f < 0) f = 0;
	forget_looks(s);
	if (s->kind == SYN_MOD) { openmpt_module_set_position_seconds(s->mod, (double)f / s->rate); s->pos = f; return 0; }
	if (s->kind == SYN_GME) {
		if (gme_seek(s->gme, (int)(f * 1000 / s->rate))) return -1;
		if (s->shadow && gme_seek(s->shadow, (int)(f * 1000 / s->rate))) { gme_delete(s->shadow); s->shadow = NULL; s->levels = 0; }
		s->pos = f; return 0;
	}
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

/* ---- voices, for the voice and pattern views ---- */
struct synth *synth_of_input(AVFormatContext *ic)
{
	if (!ic || !(ic->flags & AVFMT_FLAG_CUSTOM_IO) || !ic->pb || ic->pb->read_packet != sav_read) return NULL;
	return ((struct sav *)ic->pb->opaque)->s;
}
int synth_rate(struct synth *s) { return s->rate; }

/* what the voices were doing at frame (the newest look not after it) */
void synth_voices(struct synth *s, long long frame, struct synth_voices *v)
{
	memset(v, 0, sizeof(*v)); v->pattern = -1;
	if (!s->nv) return;
	v->n = s->nv; v->levels = s->levels; v->patterns = s->npat > 0 && s->pat;
	memcpy(v->name, s->names, sizeof(v->name));
	pthread_mutex_lock(&s->lk);
	v->mute = s->mute;
	for (int i = 0; i < s->rn; i++) {
		struct snap *sn = &s->ring[(s->rh - 1 - i + RING) % RING];
		if (sn->pos <= frame + STEP / 2 || i == s->rn - 1) {
			memcpy(v->lv, sn->lv, sizeof(v->lv));
			v->order = sn->order; v->pattern = sn->pattern; v->row = sn->row;
			break;
		}
	}
	pthread_mutex_unlock(&s->lk);
	if (!s->levels) memset(v->lv, 0, sizeof(v->lv));
	if (v->pattern >= 0 && v->pattern < s->npat && s->pat && s->pat[v->pattern]) v->rows = s->pat_rows[v->pattern];
	else v->pattern = -1;
}

void synth_set_mute(struct synth *s, uint64_t mask)
{
	if (!s->nv) return;
	pthread_mutex_lock(&s->lk); s->mute = mask; s->mute_dirty = 1; pthread_mutex_unlock(&s->lk);
}

int synth_pattern(struct synth *s, int p, int r0, int nr, int c0, int nc, uint8_t *cells)
{
	if (p < 0 || p >= s->npat || !s->pat || !s->pat[p]) return 0;
	for (int r = 0; r < nr; r++)
		for (int c = 0; c < nc; c++) {
			int rr = r0 + r, cc = c0 + c; uint8_t *o = cells + (r * nc + c) * 2;
			if (rr < 0 || rr >= s->pat_rows[p] || cc < 0 || cc >= s->nch) { o[0] = o[1] = 0; continue; }
			o[0] = s->pat[p][(rr * s->nch + cc) * 2]; o[1] = s->pat[p][(rr * s->nch + cc) * 2 + 1];
		}
	return s->pat_rows[p];
}
