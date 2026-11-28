/* SPDX-License-Identifier: GPL-2.0-only
 * nz-player - playback engine on the FFmpeg libraries.
 *
 * Threads:
 *   reader   opens the input, reads packets into two queues (sound, picture), seeks
 *   sound    decodes, converts to 16 bit stereo, writes to the output; its progress is
 *            the clock everything else follows
 *   picture  decodes, scales each frame to the screen (RGB565), queues finished pictures
 *   caller   (the user interface) takes the picture that is due with pl_refresh()
 *
 * One mutex and one condition variable guard all shared state.  Every packet and picture
 * carries the "serial" of the seek it belongs to; a seek raises the serial and everything
 * older is thrown away wherever it is met.
 *
 * Network streams are collected for cfg.buffer_ms before they start and again whenever
 * the queues run dry ("buffering"); local files start at once.
 */
#include <math.h>
#include <pthread.h>
#include <dirent.h>
#include <strings.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include "nzp.h"

#define PQ_N        4                        /* finished pictures waiting for their time */
#define MAX_BYTES   (32 << 20)               /* packets held at most */
#define MAX_SUBS 16
#define MAX_SUB_FILES 4
#define LATE_S      0.06                     /* a frame later than this is not worth converting */
#define MAX_AUDIO   16

struct node { AVPacket *pkt; int serial; double dur; struct node *next; };
struct pktq { struct node *first, *last; int n; long long bytes; double dur; };
struct pic { uint16_t px[SCR_W * SCR_H]; double pts; int serial; };

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv;
static int cv_ready;

static struct {
	char url[2048], ua[200], ref[512], err[160];
	double start_pos;
	AVFormatContext *ic;
	int abort, opened, failed, net, live, seekable;
	double duration, start_time;
	int v_idx, a_idx, a_gen, n_audio, audio_ids[MAX_AUDIO];
	int s_idx, s_sel, n_subs, sub_ids[MAX_SUBS], n_sub_files; char sub_files[MAX_SUB_FILES][512];   /* s_sel: -1 off, then tracks in the file, then files next to it */
	int hw_fails, hw_lowmem; int sc_down;                             /* automatic: scaling with a cheaper filter because the decoder is behind */
	struct pktq aq, vq;
	int serial, eof, a_done, v_done;
	int seek_req, seek_gen; double seek_target, pos_hint;
	double skip_until; int skip_pending;   /* after a seek: decode but do not play up to the exact place */
	int buffering, user_paused;
	double clk_pts, clk_wall, nan_since; int clk_run;
	struct pic *pq; int pq_r, pq_n, shown_serial;
	pthread_t th_read, th_audio, th_video; int has_read, has_audio, has_video;
	int level;                               /* decoding short cuts in use, 0..4 */
	struct hwdec *hw; int hw_active;         /* H.264 on the GPU (hwdec.c) */
	unsigned long shown, dropped, dropped_disp, decoded, win_dec, win_late; double win_t0, win_late_sum;
	char vcodec[24], acodec[24], alang[8], sink[8]; int vw, vh, arate, ach; double fps;
	/* gapless: the file that follows (pl_set_next); once the reader reaches the end of this
	 * one it opens that and reads on from it (pend_ic, pend_a), and the sound thread changes
	 * over to it where its first packet begins (a marker packet in the sound queue) */
	/* the sound as written, for the visualizers: VZ frames of stereo before the volume, and
	 * where the device is in it (vz_mark frames written minus what it still held, at vz_mark_t) */
	int16_t vz[2 * 8192]; long long vz_fill, vz_written; double vz_mark, vz_mark_t; int vz_rate;
	char next_url[2048], pend_url[2048]; AVFormatContext *pend_ic; int pend_a, track, next_given;   /* next_given: track for which pl_set_next was called */
	double br_t0, br_kbps; unsigned long br_bytes;   /* data rate of the picture stream, from its time stamps */
} P;

static double position_locked(void);
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static void wait_ms(int ms)                  /* mutex held */
{
	struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
	t.tv_nsec += (long)ms * 1000000L; t.tv_sec += t.tv_nsec / 1000000000L; t.tv_nsec %= 1000000000L;
	pthread_cond_timedwait(&cv, &mx, &t);
}

/* ---------------- clock (mutex held) ---------------- */
static double clk_get(void)
{
	if (isnan(P.clk_pts)) return NAN;
	return P.clk_run ? P.clk_pts + (now_s() - P.clk_wall) : P.clk_pts;
}
static void clk_set(double pts) { P.clk_pts = pts; P.clk_wall = now_s(); }
static void clk_update_run(void)
{
	int run = !P.buffering && !P.user_paused;
	if (run == P.clk_run) return;
	if (!isnan(P.clk_pts)) clk_set(clk_get());
	P.clk_run = run;
	pthread_cond_broadcast(&cv);
}

static char gapless_mark;                    /* pkt->opaque of the marker packet: the next file begins here */

/* ---------------- packet queues (mutex held) ---------------- */
static void q_put(struct pktq *q, AVPacket *pkt, double dur)
{
	struct node *n = av_mallocz(sizeof(*n));
	if (!n) { av_packet_free(&pkt); return; }
	n->pkt = pkt; n->serial = P.serial; n->dur = dur;
	if (q->last) q->last->next = n; else q->first = n;
	q->last = n; q->n++; q->dur += dur;
	if (pkt) q->bytes += pkt->size + (long long)sizeof(*n);
}
static int q_get(struct pktq *q, AVPacket **pkt, int *serial)
{
	struct node *n = q->first;
	if (!n) return 0;
	q->first = n->next; if (!q->first) q->last = NULL;
	q->n--; q->dur -= n->dur; if (q->n == 0) q->dur = 0;
	if (n->pkt) q->bytes -= n->pkt->size + (long long)sizeof(*n);
	*pkt = n->pkt; *serial = n->serial; av_free(n);
	return 1;
}
static void q_flush(struct pktq *q)
{
	AVPacket *p; int s;
	while (q_get(q, &p, &s)) av_packet_free(&p);
}

/* seconds of stream waiting in the queues, as far as it matters for starting */
static double buffered(void)
{
	if (P.a_idx >= 0 && P.v_idx >= 0) return P.aq.dur > P.vq.dur - 1.5 ? P.aq.dur : P.vq.dur - 1.5;
	return P.a_idx >= 0 ? P.aq.dur : P.vq.dur;
}
static double buffer_need(void) { return P.net ? cfg.buffer_ms / 1000.0 : 0.15; }

static void check_buffering(void)
{
	if (!P.buffering || (P.skip_pending && !P.eof)) return;
	if (P.eof || P.aq.bytes + P.vq.bytes >= MAX_BYTES / 2 || buffered() >= buffer_need()) { P.buffering = 0; clk_update_run(); }
}

/* a decoder found its queue empty */
static void underrun(void)
{
	if (P.net && !P.eof && !P.buffering && P.opened && cfg.buffer_ms > 0) { P.buffering = 1; clk_update_run(); }
}

static int int_cb(void *opaque)
{
	int a;
	(void)opaque;
	pthread_mutex_lock(&mx); a = P.abort; pthread_mutex_unlock(&mx);
	return a;
}

static void set_err(const char *what, int code)
{
	char e[96] = "";
	if (code) av_strerror(code, e, sizeof(e));
	pthread_mutex_lock(&mx);
	snprintf(P.err, sizeof(P.err), "%s%s%s", what, code ? ": " : "", e);
	P.failed = 1;
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mx);
	fprintf(stderr, "nz-player: %s\n", P.err);
}

static AVCodecContext *open_decoder(AVStream *st, int video)
{
	const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
	AVCodecContext *ctx;
	if (!c || !(ctx = avcodec_alloc_context3(c))) return NULL;
	if (avcodec_parameters_to_context(ctx, st->codecpar) < 0) { avcodec_free_context(&ctx); return NULL; }
	ctx->pkt_timebase = st->time_base;
	if (video) { ctx->thread_count = 0; ctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE; }
	if (avcodec_open2(ctx, c, NULL) < 0) { avcodec_free_context(&ctx); return NULL; }
	return ctx;
}

/* ================= sound thread ================= */
/* The sound thread has reached the first packet of the next file: from here on it is the
 * file being played (its length, position, sound tracks). */
static int gapless_change_over(void)
{
	AVFormatContext *old;
	pthread_mutex_lock(&mx);
	old = P.ic;
	if (!P.pend_ic) { pthread_mutex_unlock(&mx); return 0; }   /* given up meanwhile (seek) */
	P.ic = P.pend_ic; P.a_idx = P.pend_a; P.pend_ic = NULL; P.a_gen++; P.track++;
	snprintf(P.url, sizeof(P.url), "%s", P.pend_url);
	P.n_audio = 0;
	for (unsigned i = 0; i < P.ic->nb_streams && P.n_audio < MAX_AUDIO; i++)
		if (P.ic->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) P.audio_ids[P.n_audio++] = (int)i;
	P.n_subs = P.n_sub_files = 0; P.s_idx = P.s_sel = -1;
	P.duration = P.ic->duration != AV_NOPTS_VALUE && P.ic->duration > 0 ? P.ic->duration / (double)AV_TIME_BASE : 0;
	P.live = P.duration <= 0;
	P.seekable = !P.live && !(P.ic->ctx_flags & AVFMTCTX_UNSEEKABLE);
	P.start_time = P.ic->start_time != AV_NOPTS_VALUE ? P.ic->start_time / (double)AV_TIME_BASE : 0;
	P.clk_pts = NAN; P.pos_hint = 0; P.skip_until = NAN;
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mx);
	synth_close_input(&old);
	fprintf(stderr, "nz-player: gapless: now playing the next file\n");
	return 1;
}

static void *audio_thread(void *arg)
{
	AVCodecContext *ctx = NULL; SwrContext *swr = NULL; AVFrame *fr = av_frame_alloc();
	int gen = -1, serial = -1, in_rate = 0, in_fmt = -1, out_rate = 0, was_paused = 0, keep_serial = 0;
	AVChannelLayout in_layout = {0}; int16_t *buf = NULL; int buf_frames = 0;
	double pts_end = NAN;
	/* The last half second written, so that what the device had not played yet when a
	 * pause began can be written again afterwards: the clock then goes on without a jump. */
	enum { RING = 24000 }; int16_t *ring = av_mallocz(RING * 4); int ring_w = 0, ring_n = 0, replay = 0;
	(void)arg;
#define PAUSE_SOUND() do { double l_ = aout_latency(); replay = out_rate && ring ? (int)(l_ * out_rate) : 0; if (replay > ring_n) replay = ring_n; aout_flush(); } while (0)
	for (;;) {
		AVPacket *pkt = NULL; int ps = 0, got;
		pthread_mutex_lock(&mx);
		for (;;) {
			if (P.abort) break;
			if (P.buffering || P.user_paused) {
				if (!was_paused) { was_paused = 1; pthread_mutex_unlock(&mx); PAUSE_SOUND(); pthread_mutex_lock(&mx); continue; }
				wait_ms(100); continue;
			}
			was_paused = 0;
			if (P.aq.n) break;
			if (!P.a_done) underrun();
			wait_ms(100);
		}
		if (P.abort) { pthread_mutex_unlock(&mx); break; }
		got = q_get(&P.aq, &pkt, &ps);
		if (gen != P.a_gen) {                /* first run, another sound track was chosen, or the next file (gapless) */
			AVStream *st = P.ic->streams[P.a_idx]; AVDictionaryEntry *l = av_dict_get(st->metadata, "language", NULL, 0);
			gen = P.a_gen; if (!keep_serial) serial = -1;   /* gapless: the device is not flushed */
			keep_serial = 0;
			avcodec_free_context(&ctx);
			pthread_mutex_unlock(&mx);
			ctx = open_decoder(st, 0);
			pthread_mutex_lock(&mx);
			snprintf(P.acodec, sizeof(P.acodec), "%s", ctx ? avcodec_get_name(ctx->codec_id) : "unsupported");
			snprintf(P.alang, sizeof(P.alang), "%s", l ? l->value : "");
			in_rate = 0;
		}
		pthread_cond_broadcast(&cv);         /* the reader may be waiting for room */
		pthread_mutex_unlock(&mx);
		if (!got) continue;
		int change_over = pkt && pkt->opaque == &gapless_mark;
		if (change_over) av_packet_free(&pkt);   /* drain this file's decoder, then change over (below) */
		if (!ctx && change_over) { keep_serial = gapless_change_over(); continue; }
		if (!ctx) { av_packet_free(&pkt); if (!pkt) { pthread_mutex_lock(&mx); P.a_done = 1; pthread_mutex_unlock(&mx); } continue; }
		if (ps != serial) { avcodec_flush_buffers(ctx); serial = ps; pts_end = NAN; aout_flush(); ring_n = replay = 0; if (swr) swr_close(swr), swr_init(swr); }
		if (replay > 0 && out_rate) {            /* after a pause: first what was cut off */
			int start = (ring_w - replay + RING) % RING, first = replay < RING - start ? replay : RING - start;
			aout_write(ring + start * 2, first);
			if (replay > first) aout_write(ring, replay - first);
		}
		replay = 0;
		if (avcodec_send_packet(ctx, pkt) < 0 && pkt) { av_packet_free(&pkt); continue; }
		int draining = !pkt;
		av_packet_free(&pkt);
		while (avcodec_receive_frame(ctx, fr) >= 0) {
			int n, stale;
			if (fr->sample_rate <= 0 || fr->ch_layout.nb_channels <= 0) { av_frame_unref(fr); continue; }
			if (fr->sample_rate != in_rate || fr->format != in_fmt || av_channel_layout_compare(&fr->ch_layout, &in_layout)) {
				AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO, src;
				int rate = fr->sample_rate > 48000 ? 48000 : fr->sample_rate;
				swr_free(&swr);
				if (fr->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&src, fr->ch_layout.nb_channels);
				else av_channel_layout_copy(&src, &fr->ch_layout);
				if (swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_S16, rate, &src, fr->format, fr->sample_rate, 0, NULL) < 0 || swr_init(swr) < 0) swr_free(&swr);
				av_channel_layout_uninit(&src);
				av_channel_layout_uninit(&in_layout); av_channel_layout_copy(&in_layout, &fr->ch_layout);
				in_rate = fr->sample_rate; in_fmt = fr->format;
				if (rate != out_rate) { out_rate = rate; aout_open(out_rate, 2); ring_n = replay = 0; }
				pthread_mutex_lock(&mx); P.arate = fr->sample_rate; P.ach = fr->ch_layout.nb_channels; snprintf(P.sink, sizeof(P.sink), "%s", aout_name()); pthread_mutex_unlock(&mx);
			}
			if (!swr) { av_frame_unref(fr); continue; }
			if (fr->best_effort_timestamp != AV_NOPTS_VALUE) pts_end = fr->best_effort_timestamp * av_q2d(ctx->pkt_timebase);
			if (!isnan(pts_end)) {
				double skip;
				pthread_mutex_lock(&mx); skip = serial == P.serial ? P.skip_until : NAN; pthread_mutex_unlock(&mx);
				if (!isnan(skip) && pts_end + (double)fr->nb_samples / fr->sample_rate < skip) { pts_end += (double)fr->nb_samples / fr->sample_rate; av_frame_unref(fr); continue; }
			}
			n = swr_get_out_samples(swr, fr->nb_samples);
			if (n > buf_frames) { int16_t *nb = av_realloc(buf, (size_t)n * 4); if (!nb) { av_frame_unref(fr); continue; } buf = nb; buf_frames = n; }
			n = swr_convert(swr, (uint8_t **)&buf, buf_frames, (const uint8_t **)fr->extended_data, fr->nb_samples);
			av_frame_unref(fr);
			if (n <= 0) continue;
			pthread_mutex_lock(&mx);             /* for the visualizers, before the volume */
			for (int i = 0; i < n; i++) { int k = (int)(P.vz_fill++ & 8191); P.vz[k * 2] = buf[i * 2]; P.vz[k * 2 + 1] = buf[i * 2 + 1]; }
			P.vz_rate = out_rate;
			pthread_mutex_unlock(&mx);
			if (cfg.volume < 100) {              /* square law: the lower half of the scale stays usable */
				int g = cfg.volume * cfg.volume * 32768 / 10000;
				for (int i = 0; i < n * 2; i++) buf[i] = (int16_t)((buf[i] * g) >> 15);
			}
			for (int off = 0; off < n; ) {       /* in pieces, so that pause and seek take effect at once */
				int piece = n - off > 1024 ? 1024 : n - off;
				pthread_mutex_lock(&mx);
				while (!P.abort && serial == P.serial && gen == P.a_gen && (P.buffering || P.user_paused)) {
					if (!was_paused) { was_paused = 1; pthread_mutex_unlock(&mx); PAUSE_SOUND(); pthread_mutex_lock(&mx); continue; }
					wait_ms(100);
				}
				was_paused = 0;
				stale = P.abort || serial != P.serial || gen != P.a_gen;
				pthread_mutex_unlock(&mx);
				if (stale) break;
				if (replay > 0) {
					int start = (ring_w - replay + RING) % RING, first = replay < RING - start ? replay : RING - start;
					aout_write(ring + start * 2, first);
					if (replay > first) aout_write(ring, replay - first);
					replay = 0;
				}
				aout_write(buf + off * 2, piece);
				for (int i = 0; ring && i < piece; i++) { ring[ring_w * 2] = buf[(off + i) * 2]; ring[ring_w * 2 + 1] = buf[(off + i) * 2 + 1]; ring_w = (ring_w + 1) % RING; }
				if (ring_n < RING) ring_n = ring_n + piece > RING ? RING : ring_n + piece;
				off += piece;
				if (!isnan(pts_end)) {
					double lat = aout_latency();
					pts_end += (double)piece / out_rate;
					if (getenv("NZP_DEBUG")) { static double last; double n_ = now_s(); if (n_ - last > 1) { last = n_; fprintf(stderr, "nz-player: [debug] t=%.2f sound pts %.3f, device holds %.0f ms\n", n_, pts_end, lat * 1000); } }
					pthread_mutex_lock(&mx);
					if (serial == P.serial && P.clk_run) clk_set(pts_end - lat + cfg.av_delay_ms / 1000.0);
					P.vz_written += piece; P.vz_mark = P.vz_written - lat * out_rate; P.vz_mark_t = now_s();
					pthread_mutex_unlock(&mx);
				}
			}
		}
		if (change_over) { keep_serial = gapless_change_over(); continue; }   /* what the device holds plays on */
		if (draining) {
			double lat = aout_latency();
			if (lat > 0 && lat < 1.0) usleep((useconds_t)(lat * 1e6));   /* let the last sound out */
			pthread_mutex_lock(&mx);
			if (serial == P.serial) P.a_done = 1;
			pthread_cond_broadcast(&cv);
			pthread_mutex_unlock(&mx);
		}
	}
#undef PAUSE_SOUND
	avcodec_free_context(&ctx); swr_free(&swr); av_frame_free(&fr); av_free(buf); av_free(ring); av_channel_layout_uninit(&in_layout);
	aout_close();
	return NULL;
}

/* ================= picture thread ================= */

/* Size of the scaled picture for the chosen aspect mode; it may be larger than the screen
 * in one direction ("fill"), the part outside is cut off afterwards. */
static void target_size_wh(int fw, int fh, AVRational sar, int *dw, int *dh)
{
	double dar = (double)fw / fh * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0);
	double w, h;
	if (cfg.aspect == 2) { *dw = SCR_W; *dh = SCR_H; return; }
	if ((dar > (double)SCR_W / SCR_H) == (cfg.aspect == 0)) { w = SCR_W; h = SCR_W / dar; }
	else { h = SCR_H; w = SCR_H * dar; }
	*dw = (int)(w + 0.5); *dh = (int)(h + 0.5);
	if (cfg.aspect == 0) { if (*dw > SCR_W) *dw = SCR_W; if (*dh > SCR_H) *dh = SCR_H; }
	/* a picture within 2 pixels of the screen size fills it: no hairline bars */
	if (abs(*dw - SCR_W) <= 2) *dw = SCR_W;
	if (abs(*dh - SCR_H) <= 2) *dh = SCR_H;
	if (*dw < 2) *dw = 2;
	if (*dh < 2) *dh = 2;
	if (*dw > 4096) *dw = 4096;
	if (*dh > 4096) *dh = 4096;
}

static void target_size(const AVFrame *f, int *dw, int *dh) { target_size_wh(f->width, f->height, f->sample_aspect_ratio, dw, dh); }

/* a scaled picture (w x h, RGB565) to its place on the screen: centred, the overhang cut off, black around it */
static void put_picture(struct pic *p, const uint8_t *src, int stride, int w, int h)
{
	int cw = w < SCR_W ? w : SCR_W, ch = h < SCR_H ? h : SCR_H;
	int sx = (w - cw) / 2, sy = (h - ch) / 2, ox = (SCR_W - cw) / 2, oy = (SCR_H - ch) / 2;
	if (cw < SCR_W || ch < SCR_H) memset(p->px, 0, sizeof(p->px));
	for (int y = 0; y < ch; y++) memcpy(p->px + (oy + y) * SCR_W + ox, src + (size_t)(sy + y) * stride + sx * 2, (size_t)cw * 2);
}

static void apply_level(AVCodecContext *ctx, int level)
{
	ctx->skip_loop_filter = level >= 2 ? AVDISCARD_ALL : level == 1 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
	ctx->skip_frame = level >= 4 ? AVDISCARD_NONKEY : level == 3 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
}

static void video_sw(AVCodecContext *ctx)
{
	AVFrame *fr = av_frame_alloc();
	struct SwsContext *sws = NULL; int sw = 0, sh = 0, sfmt = -1, sdw = 0, sdh = 0, sflags = -1, scs = -1, srange = -1;
	uint8_t *tmp = NULL; size_t tmp_len = 0;
	int serial = -1; double last_pts = NAN, frame_dur, last_conv = 0;
	int resync = 0, n_skipped = 0, calm = 0, calm_need = 4, base = P.vh > 360 ? 2 : 0; double last_resync = 0, last_down = -1e9, cl = NAN;
	int slow_ms = getenv("NZP_SLOW_SW_MS") ? atoi(getenv("NZP_SLOW_SW_MS")) : 0;
	AVRational fps = av_guess_frame_rate(P.ic, P.ic->streams[P.v_idx], NULL);
	frame_dur = fps.num > 0 && fps.den > 0 ? av_q2d(av_inv_q(fps)) : 0.04;
	for (;;) {
		AVPacket *pkt = NULL; int ps = 0, level;
		pthread_mutex_lock(&mx);
		while (!P.abort && !P.vq.n) { if (P.a_idx < 0 && !P.v_done) underrun(); wait_ms(100); }
		if (P.abort) { pthread_mutex_unlock(&mx); break; }
		q_get(&P.vq, &pkt, &ps);
		/* Automatic mode, judged every 3 s.
		 * More than a tenth of the frames came out of the decoder too late: one more short cut
		 * (bilinear scaling, then no deblocking, then frames nothing depends on left out).
		 * Fewer than a twentieth late for a while (12 s at first): one short cut less, down to
		 * where this video started.  If that brings the lateness straight back, the short cut
		 * returns and the next attempt waits twice as long (up to 5 minutes), so a video that
		 * needs the short cut does not flicker between the two.
		 * There is no "key frames only" step any more: a decoder that cannot keep up even with
		 * all short cuts jumps ahead to a key frame now and then instead (see "resync"). */
		if (cfg.speed == 0) {
			double now = now_s();
			if (now - P.win_t0 > 3.0) {
				if (P.win_dec > 20 && P.win_late * 10 > P.win_dec) {
					if (now - last_down < 15.0 && calm_need < 100) calm_need *= 2;
					calm = 0;
					if (!P.sc_down && cfg.scaler >= 2) { P.sc_down = 1; fprintf(stderr, "nz-player: decoder behind: scaling with the bilinear filter from here\n"); }
					else if (P.level < 3) { P.level++; fprintf(stderr, "nz-player: decoder behind: short cuts level %d\n", P.level); }
				} else if (P.win_dec > 20 && P.win_late * 20 < P.win_dec) {
					if (++calm >= calm_need && P.level > base) {
						P.level--; calm = 0; last_down = now;
						fprintf(stderr, "nz-player: decoder keeps up: short cuts level %d (next attempt after %d s of calm)\n", P.level, calm_need * 3);
					}
				} else calm = 0;
				P.win_t0 = now; P.win_dec = P.win_late = 0; P.win_late_sum = 0;
			}
			if (P.level > 3) P.level = 3;
		} else P.level = cfg.speed == 1 ? 0 : cfg.speed;
		cl = clk_get();
		level = P.level;
		pthread_cond_broadcast(&cv);
		pthread_mutex_unlock(&mx);
		if (ps != serial) {
			avcodec_flush_buffers(ctx); serial = ps; last_pts = NAN;
			pthread_mutex_lock(&mx); P.win_t0 = now_s() + 2.0; P.win_dec = P.win_late = 0; P.win_late_sum = 0;
			resync = 0;
			pthread_mutex_unlock(&mx);   /* the first moments after a seek do not count */
		}
		/* "resync": the picture is more than 1.5 s behind the sound although every short cut
		 * is in use.  Nothing is decoded until the first key frame that lies a little ahead of
		 * the sound; the picture stands still for that moment and then moves again, in step.
		 * (Before 0.3.8 the player decoded key frames only from then on, for good, and beyond
		 * ten seconds of delay stopped noticing the delay at all.) */
		if (resync && pkt) {
			double t = pkt->pts != AV_NOPTS_VALUE ? pkt->pts * av_q2d(ctx->pkt_timebase) : NAN;
			if (!(pkt->flags & AV_PKT_FLAG_KEY) || isnan(t) || (!isnan(cl) && t < cl + 0.3)) {
				n_skipped++; pthread_mutex_lock(&mx); P.dropped++; pthread_mutex_unlock(&mx);
				av_packet_free(&pkt); continue;
			}
			avcodec_flush_buffers(ctx); last_pts = NAN; resync = 0;
			fprintf(stderr, "nz-player: picture was behind the sound; left out %d frames and continued at the key frame at %.2f s\n", n_skipped, t);
			pthread_mutex_lock(&mx); P.win_t0 = now_s() + 1.0; P.win_dec = P.win_late = 0; P.win_late_sum = 0; pthread_mutex_unlock(&mx);
		}
		apply_level(ctx, level);
		if (avcodec_send_packet(ctx, pkt) < 0 && pkt) { av_packet_free(&pkt); continue; }
		int draining = !pkt;
		av_packet_free(&pkt);
		while (avcodec_receive_frame(ctx, fr) >= 0) {
			double pts, m, late, now; int dw, dh, slot, flags, cs, range, stale = 0;
			if (slow_ms) usleep((useconds_t)slow_ms * 1000);   /* test hook: a processor too slow for this video */
			struct pic *p; uint8_t *dst[4] = {0}; int dstride[4] = {0};
			if (fr->best_effort_timestamp != AV_NOPTS_VALUE) pts = fr->best_effort_timestamp * av_q2d(ctx->pkt_timebase);
			else pts = isnan(last_pts) ? 0 : last_pts + frame_dur;
			last_pts = pts;
			pthread_mutex_lock(&mx);
			P.decoded++;
			if (!isnan(P.skip_until) && serial == P.serial && pts < P.skip_until - 0.005) { pthread_mutex_unlock(&mx); av_frame_unref(fr); continue; }
			/* A frame that is already late: scaling it is wasted time, unless the screen has not
			 * changed for a while - a late picture is better than a frozen one. */
			m = clk_get(); now = now_s();
			late = P.clk_run && !isnan(m) && serial == P.serial ? m - pts : 0;
			if (late > 30.0) late = 0;           /* time stamps jumped; that is not lateness */
			if (resync) { pthread_mutex_unlock(&mx); av_frame_unref(fr); continue; }   /* still coming out of the decoder; of no use now */
			if (late > 1.5 && cfg.speed == 0 && level >= 3 && now >= P.win_t0 && now - last_resync > 4.0) {
				resync = 1; n_skipped = 0; last_resync = now; P.dropped++;
				pthread_mutex_unlock(&mx); av_frame_unref(fr); continue;
			}
			if (now >= P.win_t0) { P.win_dec++; if (late > LATE_S) { P.win_late++; P.win_late_sum += late; } }
			if (late > LATE_S && P.shown_serial == serial && now - last_conv < 0.15) { P.dropped++; pthread_mutex_unlock(&mx); av_frame_unref(fr); continue; }
			last_conv = now;
			while (!P.abort && serial == P.serial && P.pq_n == PQ_N) wait_ms(100);
			stale = P.abort || serial != P.serial;
			slot = (P.pq_r + P.pq_n) % PQ_N;
			pthread_mutex_unlock(&mx);
			if (stale || fr->width <= 0 || fr->height <= 0) { av_frame_unref(fr); continue; }

			target_size(fr, &dw, &dh);
			{ int sc = P.sc_down && cfg.speed == 0 && cfg.scaler > 1 ? 1 : cfg.scaler;   /* a fine filter only while the decoder keeps up */
			  flags = sc == 0 ? SWS_FAST_BILINEAR : sc == 2 ? SWS_BICUBIC : sc == 3 ? SWS_LANCZOS : SWS_BILINEAR; }
			cs = fr->colorspace != AVCOL_SPC_UNSPECIFIED ? fr->colorspace : fr->height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
			range = fr->color_range == AVCOL_RANGE_JPEG;
			if (!sws || sw != fr->width || sh != fr->height || sfmt != fr->format || sdw != dw || sdh != dh || sflags != flags || scs != cs || srange != range) {
				sws_freeContext(sws);
				sws = sws_getContext(fr->width, fr->height, fr->format, dw, dh, AV_PIX_FMT_RGB565LE, flags, NULL, NULL, NULL);
				if (sws) sws_setColorspaceDetails(sws, sws_getCoefficients(cs == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : cs == AVCOL_SPC_SMPTE240M ? SWS_CS_SMPTE240M : cs == AVCOL_SPC_BT2020_NCL ? SWS_CS_BT2020 : SWS_CS_ITU601),
					range, sws_getCoefficients(SWS_CS_ITU601), 1, 0, 1 << 16, 1 << 16);
				sw = fr->width; sh = fr->height; sfmt = fr->format; sdw = dw; sdh = dh; sflags = flags; scs = cs; srange = range;
				pthread_mutex_lock(&mx); P.vw = fr->width; P.vh = fr->height; pthread_mutex_unlock(&mx);
			}
			p = &P.pq[slot];
			if (!sws) { av_frame_unref(fr); continue; }
			{   /* scale into a scratch buffer (swscale may write a few pixels past the end of a
			     * line), then copy the part that is on the screen to its place, black around it */
				int stride = (dw + 32) * 2; size_t need = (size_t)stride * (dh + 1);
				if (need > tmp_len) { uint8_t *nt = av_realloc(tmp, need); if (!nt) { av_frame_unref(fr); continue; } tmp = nt; tmp_len = need; }
				dst[0] = tmp; dstride[0] = stride;
				sws_scale(sws, (const uint8_t *const *)fr->data, fr->linesize, 0, fr->height, dst, dstride);
				put_picture(p, tmp, stride, dw, dh);
			}
			av_frame_unref(fr);
			p->pts = pts; p->serial = serial;
			pthread_mutex_lock(&mx);
			if (serial == P.serial && slot == (P.pq_r + P.pq_n) % PQ_N) { P.pq_n++; pthread_cond_broadcast(&cv); }
			pthread_mutex_unlock(&mx);
		}
		if (draining) {
			pthread_mutex_lock(&mx);
			if (serial == P.serial) P.v_done = 1;
			pthread_cond_broadcast(&cv);
			pthread_mutex_unlock(&mx);
		}
	}
	sws_freeContext(sws); av_frame_free(&fr); av_free(tmp);
}

/* H.264: does nothing else depend on this frame?  (Every slice says so itself: two bits in
 * its first byte.)  Such frames, usually about half of a broadcast stream, can be left out
 * before decoding without damaging the pictures that follow. */
static int h264_disposable(const AVPacket *pkt, const AVCodecParameters *par)
{
	const uint8_t *d = pkt->data; int n = pkt->size, slices = 0;
	if (par->extradata_size >= 7 && par->extradata[0] == 1) {   /* MP4/MKV: each unit has its length in front */
		int ls = (par->extradata[4] & 3) + 1;
		while (n > ls) {
			unsigned len = 0;
			for (int i = 0; i < ls; i++) len = len << 8 | d[i];
			d += ls; n -= ls;
			if (!len || len > (unsigned)n) return 0;
			if ((d[0] & 31) == 5) return 0;
			if ((d[0] & 31) == 1) { if (d[0] & 0x60) return 0; slices++; }
			d += len; n -= (int)len;
		}
	} else {                                 /* broadcast: units begin with 00 00 01 */
		for (int i = 0; i + 3 < n; i++) {
			if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
			if ((d[i + 3] & 31) == 5) return 0;
			if ((d[i + 3] & 31) == 1) { if (d[i + 3] & 0x60) return 0; slices++; }
			i += 3;
		}
	}
	return slices > 0;
}

/* Collect the oldest picture the scaler is working on and queue it for the screen. */
static int hw_collect(struct hwdec *h, double pts, int serial, int vw, int vh)
{
	const uint8_t *px; int stride, gw, gh, slot, stale, r = hw_scale_end(h, &px, &stride, &gw, &gh); struct pic *p;
	if (r) return r < 0 ? -1 : 0;
	pthread_mutex_lock(&mx);
	while (!P.abort && serial == P.serial && P.pq_n == PQ_N) wait_ms(100);
	stale = P.abort || serial != P.serial;
	slot = (P.pq_r + P.pq_n) % PQ_N;
	pthread_mutex_unlock(&mx);
	if (stale) return 0;
	p = &P.pq[slot];
	put_picture(p, px, stride, gw, gh);
	p->pts = pts; p->serial = serial;
	pthread_mutex_lock(&mx);
	P.vw = vw; P.vh = vh;
	if (serial == P.serial && slot == (P.pq_r + P.pq_n) % PQ_N) { P.pq_n++; pthread_cond_broadcast(&cv); }
	pthread_mutex_unlock(&mx);
	return 0;
}

/* The same job with the GPU: decoder and scaler of hwdec.c.  The decoder works on its
 * own; this loop feeds it and collects pictures.  Returns 0 when playback is being closed,
 * -1 when the hardware failed (the caller goes on in software). */
static int video_hw(struct hwdec *h)
{
	AVStream *st = P.ic->streams[P.v_idx];
	AVRational sar = st->sample_aspect_ratio.num > 0 ? st->sample_aspect_ratio : st->codecpar->sample_aspect_ratio;
	int serial = -1, resync = 0, need_key = 1, n_wait = 0; unsigned n_late = 0; double thin_start = 0, thin_min = 0, thin_end = 0, late_cur = 0, last_trim = 0; int thin_on = 0; long n_thin = 0, n_trim = 0;
	int pend = 0, pend_serial = 0, pend_vw = 0, pend_vh = 0; double pend_pts = 0;   /* the picture the scaler is working on */ double last_resync = 0, clock_now = NAN;
	for (;;) {
		AVPacket *pkt = NULL; int ps = 0, got = 0, r; double pts;
		pthread_mutex_lock(&mx);
		if (P.abort) { pthread_mutex_unlock(&mx); return 0; }
		clock_now = clk_get();
		if (!P.vq.n && P.a_idx < 0 && !P.v_done) underrun();
		/* not too far ahead: what waits to be played should wait in the packet queue, where the buffering logic sees it */
		if (P.vq.n && (resync || hw_ended(h) || (hw_can_send(h) && hw_wants_more(h)))) { got = q_get(&P.vq, &pkt, &ps); pthread_cond_broadcast(&cv); }
		pthread_mutex_unlock(&mx);
		if (got) {
			if (ps != serial) {
				if (serial != -1 && hw_flush(h) < 0) { av_packet_free(&pkt); return -1; }
				pend = 0;
				serial = ps; need_key = 1; n_wait = 0; thin_on = 0; late_cur = 0;
				pthread_mutex_lock(&mx); P.win_t0 = now_s() + 2.0; P.win_dec = P.win_late = 0; P.win_late_sum = 0; pthread_mutex_unlock(&mx);
			}
			/* Far behind the sound and not catching up: leave out everything up to the next key
			 * frame that is not in the past, and start the decoder afresh there. */
			if (resync && pkt) {
				double t = pkt->pts != AV_NOPTS_VALUE ? pkt->pts * av_q2d(st->time_base) : NAN;
				if (!(pkt->flags & AV_PKT_FLAG_KEY) || isnan(t) || (!isnan(clock_now) && t < clock_now)) { av_packet_free(&pkt); continue; }
				if (hw_flush(h) < 0) { av_packet_free(&pkt); return -1; }
				resync = 0; pend = 0;
				fprintf(stderr, "nz-player: gpu: picture was behind the sound; continued at the key frame at %.2f s\n", t);
			}
			/* A stream joined in the middle begins with frames that cannot be decoded.  Seen on the
			 * device: fed those, the decoder took about a hundred and then stopped answering.  So
			 * nothing is sent before the first key frame (given up after 300 frames, for streams
			 * that never mark one). */
			if (need_key && pkt) {
				if (!(pkt->flags & AV_PKT_FLAG_KEY) && ++n_wait < 300) { av_packet_free(&pkt); continue; }
				if (n_wait) fprintf(stderr, "nz-player: gpu: left out %d frames before the first key frame\n", n_wait);
				need_key = 0;
			}
			/* Behind the sound (see below).  A little behind: one frame that nothing depends on
			 * is left out now and then, the more often the further behind (every 0.5 s at 0.04 s,
			 * every 0.1 s at 0.12 s); a single missing picture among sixty is hard to see, and it
			 * usually keeps the delay from growing.  Further behind: all such frames. */
			if (pkt && (thin_on || late_cur > 0.04) && h264_disposable(pkt, st->codecpar)) {
				double tn = now_s(), every = late_cur >= 0.12 ? 0.1 : 0.5 - (late_cur - 0.04) / 0.08 * 0.4;
				if (thin_on || tn - last_trim >= every) {
					if (thin_on) n_thin++; else { n_trim++; last_trim = tn; }
					pthread_mutex_lock(&mx); P.dropped++; pthread_mutex_unlock(&mx);
					av_packet_free(&pkt); continue;
				}
			}
			r = hw_send(h, pkt);
			av_packet_free(&pkt);
			if (r < 0) return -1;
		}
		if (resync) { if (!got) hw_wait(h, 10); continue; }   /* pictures still inside the decoder are of no use now */
		for (;;) {
			double m, late, now; int dw, dh, vw, vh, stale;
			r = hw_next(h, &pts);
			if (r < 0) return -1;
			/* nothing new from the decoder: finish the picture the scaler has */
			if (r != 1 && pend) { pend = 0; if (hw_collect(h, pend_pts, pend_serial, pend_vw, pend_vh) < 0) return -1; }
			if (r == 2) {
				pthread_mutex_lock(&mx);
				if (serial == P.serial) P.v_done = 1;
				pthread_cond_broadcast(&cv);
				pthread_mutex_unlock(&mx);
				break;
			}
			if (r == 0) break;
			pthread_mutex_lock(&mx);
			P.decoded++;
			if (!isnan(P.skip_until) && serial == P.serial && pts < P.skip_until - 0.005) { pthread_mutex_unlock(&mx); hw_skip(h); continue; }
			m = clk_get(); now = now_s();
			late = P.clk_run && !isnan(m) && serial == P.serial ? m - pts : 0;
			if (late > 10.0) late = 0;
			if (now >= P.win_t0) { P.win_dec++; if (late > LATE_S) { P.win_late++; P.win_late_sum += late; } }
			if (late > 1.0 && now >= P.win_t0 && now - last_resync > 5.0 && !P.seekable) {   /* live: see "resync" above */
				resync = 1; last_resync = now; P.dropped++;
				pthread_mutex_unlock(&mx); hw_skip(h); break;
			}
			/* The GPU decoder is made for 1080p at 30 pictures a second.  At 60 it is at its
			 * limit: it keeps up in calm scenes and falls a little short in busy ones, so the
			 * picture drifts behind the sound.  Leaving out pictures after decoding does not help
			 * (decoding is the limit), and a picture a tenth of a second late is better shown
			 * than dropped.  So: every decoded picture is shown, single frames are left out before decoding
			 * while the delay is small (see where packets are sent), and beyond 0.2 s the
			 * frames nothing depends on are not decoded until the picture has caught up, which
			 * takes well under a second; if that is needed again within 3 s, for at least twice
			 * as long as the last time (0.5 s at first, 30 s at most). */
			late_cur = now >= P.win_t0 ? late : 0;
			if (!thin_on && late > 0.2 && now >= P.win_t0) {
				thin_min = thin_end && now - thin_end < 3.0 ? (thin_min * 2 > 30.0 ? 30.0 : thin_min * 2) : 0.5;
				thin_on = 1; thin_start = now;
				fprintf(stderr, "nz-player: gpu: picture %.2f s behind the sound; decoding only the frames others depend on until it has caught up (at least %.1f s)\n", late, thin_min);
			} else if (thin_on && late < 0.03 && now - thin_start >= thin_min) {
				thin_on = 0; thin_end = now;
				fprintf(stderr, "nz-player: gpu: caught up after %.1f s (left out so far: %ld frames in catch-ups, %ld single frames)\n", now - thin_start, n_thin, n_trim);
			}
			/* far behind all the same (a stream without such frames): show every second picture,
			 * every fourth beyond half a second; "resync" above is for when even that fails */
			if (late > 0.3 && P.shown_serial == serial && (n_late++ % (late > 0.5 ? 4 : 2))) { P.dropped++; pthread_mutex_unlock(&mx); hw_skip(h); continue; }
			while (!P.abort && serial == P.serial && P.pq_n == PQ_N) wait_ms(100);
			stale = P.abort || serial != P.serial;
			pthread_mutex_unlock(&mx);
			if (stale) { hw_skip(h); continue; }
			hw_size(h, &vw, &vh);
			target_size_wh(vw, vh, sar, &dw, &dh);
			/* this picture goes to the scaler first, then the one before it is finished: its copy
			 * and colour conversion run while the scaler is busy with this one */
			r = hw_scale_begin(h, dw, dh);
			if (r == 1) {
				if (pend) { pend = 0; if (hw_collect(h, pend_pts, pend_serial, pend_vw, pend_vh) < 0) return -1; }
				r = hw_scale_begin(h, dw, dh);
			}
			if (r) return -1;
			if (pend && hw_collect(h, pend_pts, pend_serial, pend_vw, pend_vh) < 0) return -1;
			pend = 1; pend_pts = pts; pend_serial = serial; pend_vw = vw; pend_vh = vh;
		}
		if (!got) hw_wait(h, 10);
	}
}

static void *video_thread(void *arg)
{
	AVCodecContext *ctx = arg;               /* the software decoder: used when there is no GPU decoder for this video, or when it fails */
	if (P.hw) {
		int r = video_hw(P.hw);
		hw_close(P.hw);
		pthread_mutex_lock(&mx);
		P.hw = NULL; P.hw_active = 0;
		if (r < 0 && !P.abort) {
			fprintf(stderr, "nz-player: gpu: failed; continuing with the software decoder\n");
			P.hw_fails++;                    /* the screen says so too (the lock is held here) */
			if (P.seekable && !P.seek_req) { P.seek_target = position_locked(); P.seek_req = 1; P.seek_gen++; }   /* start again from a key frame */
			pthread_cond_broadcast(&cv);
		}
		pthread_mutex_unlock(&mx);
		if (r < 0) video_sw(ctx);
	} else video_sw(ctx);
	avcodec_free_context(&ctx);
	return NULL;
}

/* ================= reader thread ================= */
static int local_hls(const char *url)
{
	size_t n = strlen(url);
	return !is_url(url) && n > 5 && !strcasecmp(url + n - 5, ".m3u8");
}

static void choose_discard(void)
{
	for (unsigned i = 0; i < P.ic->nb_streams; i++)
		P.ic->streams[i]->discard = ((int)i == P.v_idx || (int)i == P.a_idx || (int)i == P.s_idx) ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
}

/* Subtitle files next to a local video: the same name with another ending, or with something
 * between the name and the ending ("film.en.srt"). */
static void find_sub_files(void)
{
	static const char *ext[] = { ".srt", ".ass", ".ssa", ".vtt", ".smi", ".sub", NULL };
	char dir[512], base[256]; const char *sl, *dot; DIR *d; struct dirent *e; size_t bl;
	if (is_url(P.url) || !sub_text_ok()) return;
	sl = strrchr(P.url, '/');
	snprintf(dir, sizeof(dir), "%.*s", sl ? (int)(sl - P.url) : 1, sl ? P.url : ".");
	if (sl && sl == P.url) snprintf(dir, sizeof(dir), "/");
	snprintf(base, sizeof(base), "%s", sl ? sl + 1 : P.url);
	if ((dot = strrchr(base, '.'))) base[dot - base] = 0;
	bl = strlen(base);
	if (!bl || !(d = opendir(dir))) return;
	while ((e = readdir(d)) && P.n_sub_files < MAX_SUB_FILES) {
		const char *x = strrchr(e->d_name, '.'); int ok = 0;
		if (!x || strncasecmp(e->d_name, base, bl) || (e->d_name[bl] != '.')) continue;
		for (int i = 0; ext[i]; i++) ok |= !strcasecmp(x, ext[i]);
		if (ok) snprintf(P.sub_files[P.n_sub_files++], sizeof(P.sub_files[0]), "%s/%s", dir, e->d_name);
	}
	closedir(d);
}

/* Make track number sel (-1 = none) the active one.  Called with the lock held. */
static int select_sub(int sel)
{
	sub_stop(); P.s_idx = -1; P.s_sel = -1;
	if (sel >= 0 && sel < P.n_subs) {
		AVStream *st = P.ic->streams[P.sub_ids[sel]];
		if (sub_start(st->codecpar, st->time_base.num, st->time_base.den) < 0) return -1;
		P.s_idx = P.sub_ids[sel]; P.s_sel = sel;
	} else if (sel >= P.n_subs && sel < P.n_subs + P.n_sub_files) {
		if (sub_load_file(P.sub_files[sel - P.n_subs]) < 0) return -1;
		P.s_sel = sel;
	}
	if (P.ic) choose_discard();
	return 0;
}

static int open_input(void)
{
	AVDictionary *o = NULL; AVCodecContext *vctx = NULL; int r, v, a;
	P.ic = avformat_alloc_context();
	if (!P.ic) { set_err("out of memory", 0); return -1; }
	P.ic->interrupt_callback.callback = int_cb;
	if (is_url(P.url)) {
		av_dict_set(&o, "user_agent", P.ua[0] ? P.ua : cfg.user_agent, 0);
		if (P.ref[0]) av_dict_set(&o, "referer", P.ref, 0);
		av_dict_set(&o, "reconnect", "1", 0);
		av_dict_set(&o, "reconnect_streamed", "1", 0);
		av_dict_set(&o, "reconnect_on_network_error", "1", 0);
		av_dict_set(&o, "reconnect_delay_max", "4", 0);
		av_dict_set(&o, "rw_timeout", "15000000", 0);
		P.ic->max_analyze_duration = 3 * AV_TIME_BASE;
	} else if (local_hls(P.url)) {
		av_dict_set(&o, "protocol_whitelist", "file,http,https,tcp,tls,crypto,data", 0);
		av_dict_set(&o, "allowed_extensions", "ALL", 0);
	}
	if (synth_kind(P.url)) {                 /* tracker, console or SID music: rendered sound */
		char e[120];
		av_dict_free(&o);
		if ((r = synth_avio_open(&P.ic, P.url, e, sizeof(e))) < 0) { P.ic = NULL; set_err(e, 0); return -1; }
	} else {
		r = avformat_open_input(&P.ic, P.url, NULL, &o);
		av_dict_free(&o);
		if (r < 0) { P.ic = NULL; set_err("Cannot open", r); return -1; }
	}
	P.ic->flags |= AVFMT_FLAG_GENPTS;
	if ((r = avformat_find_stream_info(P.ic, NULL)) < 0) { set_err("Unknown format", r); return -1; }

	v = av_find_best_stream(P.ic, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
	if (v >= 0 && (P.ic->streams[v]->disposition & AV_DISPOSITION_ATTACHED_PIC)) v = -1;   /* cover art of a music file */
	a = av_find_best_stream(P.ic, AVMEDIA_TYPE_AUDIO, -1, v, NULL, 0);
	if (v >= 0 && !(vctx = open_decoder(P.ic->streams[v], 1))) {
		fprintf(stderr, "nz-player: no decoder for the picture (%s)\n", avcodec_get_name(P.ic->streams[v]->codecpar->codec_id));
		v = -1;
	}
	if (a >= 0 && !avcodec_find_decoder(P.ic->streams[a]->codecpar->codec_id)) a = -1;
	if (v < 0 && a < 0) { set_err("Nothing playable in this file", 0); avcodec_free_context(&vctx); return -1; }

	pthread_mutex_lock(&mx);
	P.v_idx = v; P.a_idx = a;
	{   /* sound tracks that belong to the chosen programme (all of them if there are no programmes) */
		AVProgram *pr = v >= 0 ? av_find_program_from_stream(P.ic, NULL, v) : NULL;
		for (unsigned i = 0; i < P.ic->nb_streams && P.n_audio < MAX_AUDIO; i++) {
			int in = !pr;
			if (P.ic->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
			for (unsigned k = 0; pr && k < pr->nb_stream_indexes; k++) in |= pr->stream_index[k] == i;
			if (in) P.audio_ids[P.n_audio++] = (int)i;
		}
	}
	P.s_idx = -1; P.s_sel = -1;
	{   /* subtitle tracks of the same programme that can be shown here */
		AVProgram *pr = v >= 0 ? av_find_program_from_stream(P.ic, NULL, v) : NULL;
		for (unsigned i = 0; i < P.ic->nb_streams && P.n_subs < MAX_SUBS; i++) {
			int in = !pr;
			if (P.ic->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) continue;
			for (unsigned k = 0; pr && k < pr->nb_stream_indexes; k++) in |= pr->stream_index[k] == i;
			if (in && sub_can_show(P.ic->streams[i]->codecpar)) P.sub_ids[P.n_subs++] = (int)i;
		}
	}
	find_sub_files();
	P.net = is_url(P.url) || local_hls(P.url);
	P.duration = P.ic->duration != AV_NOPTS_VALUE && P.ic->duration > 0 ? P.ic->duration / (double)AV_TIME_BASE : 0;
	P.live = P.duration <= 0;
	P.seekable = !P.live && !(P.ic->ctx_flags & AVFMTCTX_UNSEEKABLE);
	P.start_time = P.ic->start_time != AV_NOPTS_VALUE ? P.ic->start_time / (double)AV_TIME_BASE : 0;
	if (v >= 0) {
		AVRational fr = av_guess_frame_rate(P.ic, P.ic->streams[v], NULL);
		snprintf(P.vcodec, sizeof(P.vcodec), "%s", avcodec_get_name(vctx->codec_id));
		P.vw = vctx->width; P.vh = vctx->height; P.fps = fr.num > 0 && fr.den > 0 ? av_q2d(fr) : 0;
	}
	/* Automatic: a picture shrunk to less than half its height does not show whether the
	 * decoder's deblocking filter ran, so it is left out from the start. */
	P.level = cfg.speed == 0 ? (P.vh > 360 ? 2 : 0) : cfg.speed == 1 ? 0 : cfg.speed;
	/* HEVC above 720 lines is beyond this processor at full quality (no GPU decoder for it):
	 * begin where the automatic steps would end up anyway, without the seconds of stutter on
	 * the way there: frames nothing depends on are not decoded, scaling is bilinear. */
	if (cfg.speed == 0 && v >= 0 && P.ic->streams[v]->codecpar->codec_id == AV_CODEC_ID_HEVC && P.vh > 720) { P.level = 3; P.sc_down = 1; }
	P.win_t0 = now_s();
	pthread_mutex_unlock(&mx);
	if (v >= 0 && hw_usable(P.ic->streams[v]->codecpar)) {
		int mb = hw_gpu_mem_mb();
		if (mb > 0 && mb < HW_MIN_GPU_MB) {
			/* not even tried: with too little memory the firmware fails in ways that cost
			 * seconds of black screen and can leave it stuck until the next start */
			fprintf(stderr, "nz-player: gpu: the GPU has %d MB of memory, its decoder needs %d (gpu_mem in config.txt); decoding in software\n", mb, HW_MIN_GPU_MB);
			pthread_mutex_lock(&mx); P.hw_lowmem = mb; pthread_mutex_unlock(&mx);
		} else {
			struct hwdec *h = hw_open(P.ic->streams[v]);
			pthread_mutex_lock(&mx); P.hw = h; P.hw_active = h != NULL; if (!h) P.hw_fails++; pthread_mutex_unlock(&mx);
			fprintf(stderr, "nz-player: gpu: %s\n", h ? "decoding and scaling this video on the GPU" : "could not be started for this video; decoding in software");
		}
	}
	if (cfg.subs && P.n_subs + P.n_sub_files > 0) select_sub(P.n_sub_files ? P.n_subs : 0);   /* a file next to the video first */
	choose_discard();
	{ AVDictionaryEntry *nf = av_dict_get(P.ic->metadata, "nz_format", NULL, 0), *ns = av_dict_get(P.ic->metadata, "nz_song", NULL, 0);
	if (ns) fprintf(stderr, "nz-player: song %s of %s\n", ns->value, av_dict_get(P.ic->metadata, "nz_songs", NULL, 0)->value);
	fprintf(stderr, "nz-player: %s: picture %s %dx%d, sound %s, %s, %.0f s\n", nf ? nf->value : P.ic->iformat->name, v >= 0 ? P.vcodec : "none", P.vw, P.vh,
		a >= 0 ? avcodec_get_name(P.ic->streams[a]->codecpar->codec_id) : "none", P.live ? "live" : "file", P.duration);
	}

	if (P.start_pos > 1 && P.seekable && P.start_pos < P.duration - 5)
		if (avformat_seek_file(P.ic, -1, INT64_MIN, (int64_t)((P.start_time + P.start_pos) * AV_TIME_BASE), INT64_MAX, 0) >= 0) {
			pthread_mutex_lock(&mx);
			P.pos_hint = P.start_pos; P.skip_until = P.start_time + P.start_pos; P.skip_pending = v >= 0;
			pthread_mutex_unlock(&mx);
		}

	if (v >= 0) { if (pthread_create(&P.th_video, NULL, video_thread, vctx)) { avcodec_free_context(&vctx); P.v_idx = -1; } else P.has_video = 1; }
	if (a >= 0) { if (pthread_create(&P.th_audio, NULL, audio_thread, NULL)) P.a_idx = -1; else P.has_audio = 1; }
	pthread_mutex_lock(&mx);
	P.opened = 1;
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mx);
	return 0;
}

static double pkt_seconds(const AVPacket *pkt, const AVStream *st)
{
	if (pkt->duration > 0) return pkt->duration * av_q2d(st->time_base);
	if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) return st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0 ? av_q2d(av_inv_q(st->avg_frame_rate)) : 0.04;
	if (st->codecpar->frame_size > 0 && st->codecpar->sample_rate > 0) return (double)st->codecpar->frame_size / st->codecpar->sample_rate;
	return 0;
}

/* gapless: open the next file; it must be a local file with sound and no picture */
static AVFormatContext *open_next(const char *url, int *a_out)
{
	AVFormatContext *ic = avformat_alloc_context(); int a, v;
	if (!ic) return NULL;
	ic->interrupt_callback.callback = int_cb;
	if (synth_kind(url)) { char e[120]; if (synth_avio_open(&ic, url, e, sizeof(e)) < 0) return NULL; }
	else if (avformat_open_input(&ic, url, NULL, NULL) < 0) return NULL;
	ic->flags |= AVFMT_FLAG_GENPTS;
	if (avformat_find_stream_info(ic, NULL) < 0) { synth_close_input(&ic); return NULL; }
	v = av_find_best_stream(ic, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
	if (v >= 0 && (ic->streams[v]->disposition & AV_DISPOSITION_ATTACHED_PIC)) v = -1;
	a = av_find_best_stream(ic, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
	if (v >= 0 || a < 0 || !avcodec_find_decoder(ic->streams[a]->codecpar->codec_id)) { synth_close_input(&ic); return NULL; }
	*a_out = a;
	return ic;
}
static void close_pending(void)              /* mutex held; gives up a change-over not yet reached */
{
	AVFormatContext *ic = P.pend_ic;
	if (!ic) return;
	P.pend_ic = NULL;
	snprintf(P.next_url, sizeof(P.next_url), "%s", P.pend_url);   /* tried again at the end */
	pthread_mutex_unlock(&mx); synth_close_input(&ic); pthread_mutex_lock(&mx);
}

static void *read_thread(void *arg)
{
	AVPacket *pkt = NULL; int drained = 0; double hold_since = 0;
	(void)arg;
	if (open_input() < 0) return NULL;
	for (;;) {
		int r, gen = 0, do_seek; double target = 0, cap;
		pthread_mutex_lock(&mx);
		for (;;) {
			long long bytes = P.aq.bytes + P.vq.bytes;
			if (P.abort || P.seek_req) break;
			/* computed music is rendered as it is read, much faster than it plays: kept short, so
			 * that muting a voice is heard soon */
			cap = P.net ? cfg.buffer_ms / 1000.0 + 4.0 : synth_of_input(P.pend_ic ? P.pend_ic : P.ic) ? 0.4 : 2.0;
			if (!P.eof && bytes < MAX_BYTES && !((P.a_idx < 0 || P.aq.dur > cap) && (P.v_idx < 0 || P.vq.dur > cap))) break;
			check_buffering();
			wait_ms(P.eof ? 100 : 20);
		}
		if (P.abort) { pthread_mutex_unlock(&mx); break; }
		if ((do_seek = P.seek_req)) { gen = P.seek_gen; target = P.seek_target; close_pending(); }
		/* what is read: this file, or (gapless) the next one already */
		AVFormatContext *ic = P.pend_ic ? P.pend_ic : P.ic;
		int ra = P.pend_ic ? P.pend_a : P.a_idx, rv = P.pend_ic ? -1 : P.v_idx, rs = P.pend_ic ? -1 : P.s_idx;
		pthread_mutex_unlock(&mx);

		if (do_seek) {
			int64_t ts = (int64_t)((P.start_time + target) * AV_TIME_BASE);
			r = avformat_seek_file(P.ic, -1, INT64_MIN, ts, INT64_MAX, 0);
			if (r < 0) r = av_seek_frame(P.ic, -1, ts, AVSEEK_FLAG_BACKWARD);
			pthread_mutex_lock(&mx);
			if (r >= 0) {
				q_flush(&P.aq); q_flush(&P.vq); sub_flush();
				P.serial++; P.eof = 0; P.a_done = P.v_done = 0; drained = 0;
				P.pq_n = 0; P.clk_pts = NAN; P.nan_since = 0; P.pos_hint = target;
				P.skip_until = P.start_time + target; P.skip_pending = P.v_idx >= 0;
				P.buffering = 1; clk_update_run();
			}
			if (gen == P.seek_gen) P.seek_req = 0;
			pthread_cond_broadcast(&cv);
			pthread_mutex_unlock(&mx);
			continue;
		}

		if (!pkt && !(pkt = av_packet_alloc())) { set_err("out of memory", 0); break; }
		r = av_read_frame(ic, pkt);
		if (r == AVERROR(EAGAIN)) { usleep(10000); continue; }
		pthread_mutex_lock(&mx);
		/* gapless: at the end of the next file before the sound thread has changed over to it, or
		 * before the caller has said what follows it: wait (at most 3 s) instead of ending */
		if (r == AVERROR_EOF && !P.abort && !drained && !P.seek_req && (P.pend_ic || P.next_given != P.track) && !P.net) {
			double t = now_s();
			if (!hold_since) hold_since = t;
			if (t - hold_since < 3.0) { wait_ms(20); pthread_mutex_unlock(&mx); continue; }
		}
		if (r != AVERROR_EOF) hold_since = 0;
		if (r == AVERROR_EOF && !P.abort && !drained && P.next_url[0] && !P.pend_ic && !P.seek_req && P.v_idx < 0 && P.a_idx >= 0 && !P.net) {
			/* gapless: read on from the next file; a marker tells the sound thread where it begins */
			char url[2048]; AVFormatContext *nic; int na = -1; AVPacket *m;
			snprintf(url, sizeof(url), "%s", P.next_url); P.next_url[0] = 0;
			pthread_mutex_unlock(&mx);
			nic = open_next(url, &na);
			m = nic ? av_packet_alloc() : NULL;
			pthread_mutex_lock(&mx);
			if (nic && m && !P.abort && !P.seek_req) {
				hold_since = 0;
				m->opaque = &gapless_mark;
				P.pend_ic = nic; P.pend_a = na; snprintf(P.pend_url, sizeof(P.pend_url), "%s", url);
				q_put(&P.aq, m, 0);
				pthread_cond_broadcast(&cv);
				pthread_mutex_unlock(&mx);
				fprintf(stderr, "nz-player: gapless: the next file is ready (%s)\n", url);
				continue;
			}
			fprintf(stderr, "nz-player: gapless: %s does not follow without a pause (not a sound file, or unreadable)\n", url);
			av_packet_free(&m);
			if (nic) { pthread_mutex_unlock(&mx); synth_close_input(&nic); pthread_mutex_lock(&mx); }
			if (P.abort || P.seek_req) { pthread_mutex_unlock(&mx); continue; }
		}
		if (r < 0) {
			if (!P.abort) {
				if (r != AVERROR_EOF) { char e[96]; av_strerror(r, e, sizeof(e)); fprintf(stderr, "nz-player: reading stopped: %s\n", e); }
				P.eof = 1;
				if (!drained) {                  /* an empty packet tells each decoder to give out what it still holds */
					if (ra >= 0) q_put(&P.aq, NULL, 0);
					if (rv >= 0) q_put(&P.vq, NULL, 0);
					drained = 1;
				}
				check_buffering();
				pthread_cond_broadcast(&cv);
			}
		} else {
			int idx = pkt->stream_index;
			if (idx == rv && P.skip_pending) {
				/* The demuxer went back to a key frame.  If that is close to the place asked for,
				 * the frames in between are decoded without being played; if it is far, play from
				 * the key frame (decoding seconds of video unseen would feel like a hang). */
				int64_t ts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
				if (ts == AV_NOPTS_VALUE || P.skip_until - ts * av_q2d(ic->streams[idx]->time_base) > 3.0) P.skip_until = NAN;
				P.skip_pending = 0;
			}
			if (idx == rv) {              /* data rate over the last second or so of video */
				int64_t ts = pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts;
				double t = ts != AV_NOPTS_VALUE ? ts * av_q2d(ic->streams[idx]->time_base) : NAN;
				P.br_bytes += (unsigned long)pkt->size;
				if (!isnan(t)) {
					if (isnan(P.br_t0) || t < P.br_t0 || t - P.br_t0 > 10.0) { P.br_t0 = t; P.br_bytes = 0; }
					else if (t - P.br_t0 >= 1.0) { P.br_kbps = P.br_bytes * 8.0 / (t - P.br_t0) / 1000.0; P.br_t0 = t; P.br_bytes = 0; }
				}
			}
			if (idx == rs) sub_packet(pkt, ic->streams[idx]->time_base.num, ic->streams[idx]->time_base.den);
			if (idx == ra || idx == rv) {
				q_put(idx == ra ? &P.aq : &P.vq, pkt, pkt_seconds(pkt, ic->streams[idx]));
				pkt = NULL;
				check_buffering();
				pthread_cond_broadcast(&cv);
			} else av_packet_unref(pkt);
		}
		pthread_mutex_unlock(&mx);
	}
	av_packet_free(&pkt);
	return NULL;
}

/* ================= interface for the caller ================= */
void pl_open(const char *url, const char *ua, const char *referer, double start_pos)
{
	if (!cv_ready) {
		pthread_condattr_t ca; pthread_condattr_init(&ca); pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
		pthread_cond_init(&cv, &ca); cv_ready = 1;
		av_log_set_level(getenv("NZP_DEBUG") ? AV_LOG_INFO : AV_LOG_ERROR);
		avformat_network_init();
	}
	pl_close();
	memset(&P, 0, sizeof(P));
	snprintf(P.url, sizeof(P.url), "%s", url);
	snprintf(P.ua, sizeof(P.ua), "%s", ua ? ua : "");
	snprintf(P.ref, sizeof(P.ref), "%s", referer ? referer : "");
	P.start_pos = start_pos; P.v_idx = P.a_idx = -1; P.clk_pts = NAN; P.skip_until = NAN; P.buffering = 1; P.shown_serial = -1;
	P.pq = av_mallocz(PQ_N * sizeof(*P.pq));
	if (!P.pq || pthread_create(&P.th_read, NULL, read_thread, NULL)) { snprintf(P.err, sizeof(P.err), "out of memory"); P.failed = 1; return; }
	P.has_read = 1;
	if (getenv("NZP_DEBUG")) fprintf(stderr, "nz-player: [debug] t=%.2f open %s\n", now_s(), url);
}

void pl_close(void)
{
	if (!cv_ready) return;
	pthread_mutex_lock(&mx);
	P.abort = 1;
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mx);
	if (P.has_read) pthread_join(P.th_read, NULL);
	if (P.has_audio) pthread_join(P.th_audio, NULL);
	if (P.has_video) pthread_join(P.th_video, NULL);
	P.has_read = P.has_audio = P.has_video = 0;
	q_flush(&P.aq); q_flush(&P.vq);
	sub_stop();
	if (P.ic) synth_close_input(&P.ic);
	if (P.pend_ic) synth_close_input(&P.pend_ic);
	av_freep(&P.pq);
	P.opened = 0; P.pq_n = 0;
}

enum pl_state pl_state(void)
{
	enum pl_state s;
	pthread_mutex_lock(&mx);
	if (P.failed) s = PL_ERROR;
	else if (!P.opened) s = PL_OPENING;
	else if (P.eof && !P.seek_req && !P.aq.n && !P.vq.n && (P.a_idx < 0 || P.a_done) && (P.v_idx < 0 || (P.v_done && !P.pq_n))) s = PL_ENDED;
	else if (P.user_paused) s = PL_PAUSED;
	else if (P.buffering || P.seek_req) s = PL_BUFFERING;
	else s = PL_PLAYING;
	pthread_mutex_unlock(&mx);
	return s;
}

const char *pl_error(void) { return P.err; }
void pl_set_next(const char *url)
{
	pthread_mutex_lock(&mx);
	snprintf(P.next_url, sizeof(P.next_url), "%s", url && !is_url(url) ? url : "");
	P.next_given = P.track;
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mx);
}
/* the n stereo frames the listener hears now (n <= 4096); the sample rate, 0 if none yet */
int pl_viz(int16_t *out, int n)
{
	int rate; long long end;
	pthread_mutex_lock(&mx);
	rate = P.vz_rate;
	end = (long long)(P.vz_mark + (P.user_paused || P.buffering ? 0 : (now_s() - P.vz_mark_t) * rate));
	if (end > P.vz_written) end = P.vz_written;
	if (end > P.vz_fill) end = P.vz_fill;
	if (end < P.vz_fill - 8192 + n) end = P.vz_fill - 8192 + n;
	if (!rate || end < n) { memset(out, 0, (size_t)n * 4); rate = rate ? rate : 0; }
	else for (int i = 0; i < n; i++) { int k = (int)((end - n + i) & 8191); out[i * 2] = P.vz[k * 2]; out[i * 2 + 1] = P.vz[k * 2 + 1]; }
	pthread_mutex_unlock(&mx);
	return rate;
}

/* titles of the file playing (empty where it has none) */
void pl_meta(struct pl_meta *m)
{
	static const char *const key[5] = { "title", "artist", "album", "track", "date" };
	char *dst[5] = { m->title, m->artist, m->album, m->track, m->date };
	memset(m, 0, sizeof(*m));
	pthread_mutex_lock(&mx);
	for (int k = 0; P.opened && P.ic && k < 5; k++) {
		AVDictionaryEntry *e = av_dict_get(P.ic->metadata, key[k], NULL, 0);
		if (!e && P.a_idx >= 0) e = av_dict_get(P.ic->streams[P.a_idx]->metadata, key[k], NULL, 0);
		if (!e && k == 1) e = av_dict_get(P.ic->metadata, "album_artist", NULL, 0);
		if (!e && k == 0) e = av_dict_get(P.ic->metadata, "StreamTitle", NULL, 0);   /* internet radio */
		if (e && e->value) snprintf(dst[k], sizeof(m->title), "%s", e->value);
	}
	pthread_mutex_unlock(&mx);
}

/* a picture (one packet of an image codec) fitted into size x size RGB565, black around it */
static int fit_picture(const AVPacket *pkt, const AVCodecParameters *par, uint16_t *out, int size)
{
	AVCodecContext *c = NULL; AVFrame *f = av_frame_alloc(); struct SwsContext *sw = NULL; int ok = 0;
	const AVCodec *dec = avcodec_find_decoder(par->codec_id);
	if (!f || !dec || !(c = avcodec_alloc_context3(dec)) || avcodec_parameters_to_context(c, par) < 0 || avcodec_open2(c, dec, NULL) < 0) goto done;
	if (avcodec_send_packet(c, pkt) < 0) goto done;
	avcodec_send_packet(c, NULL);
	if (avcodec_receive_frame(c, f) < 0 || f->width <= 0 || f->height <= 0) goto done;
	{
		int w = f->width >= f->height ? size : size * f->width / f->height, h = f->height >= f->width ? size : size * f->height / f->width;
		uint8_t *dst[4] = { NULL }; int ls[4] = { size * 2 };
		if (w < 1) w = 1;
		if (h < 1) h = 1;
		memset(out, 0, (size_t)size * size * 2);
		dst[0] = (uint8_t *)(out + (size - h) / 2 * size + (size - w) / 2);
		if (!(sw = sws_getContext(f->width, f->height, f->format, w, h, AV_PIX_FMT_RGB565, SWS_AREA, NULL, NULL, NULL))) goto done;
		ok = sws_scale(sw, (const uint8_t *const *)f->data, f->linesize, 0, f->height, dst, ls) > 0;
	}
done:
	sws_freeContext(sw); av_frame_free(&f); avcodec_free_context(&c);
	return ok;
}

/* the picture inside a music file (cover art), fitted into size x size; 1 if there is one */
int pl_cover(uint16_t *out, int size)
{
	AVPacket *pkt = NULL; AVCodecParameters *par = avcodec_parameters_alloc(); int ok = 0;
	if (!par) return 0;
	pthread_mutex_lock(&mx);
	for (unsigned i = 0; P.opened && P.ic && i < P.ic->nb_streams; i++) {
		AVStream *st = P.ic->streams[i];
		if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) && st->attached_pic.size > 0) {
			pkt = av_packet_clone(&st->attached_pic);
			avcodec_parameters_copy(par, st->codecpar);
			break;
		}
	}
	pthread_mutex_unlock(&mx);
	if (pkt) ok = fit_picture(pkt, par, out, size);
	avcodec_parameters_free(&par); av_packet_free(&pkt);
	return ok;
}

/* a JPEG or PNG file fitted into size x size; 1 if it could be read */
int pl_image_file(const char *path, uint16_t *out, int size)
{
	AVFormatContext *ic = NULL; AVPacket *pkt = av_packet_alloc(); int ok = 0;
	if (!pkt || avformat_open_input(&ic, path, NULL, NULL) < 0) { av_packet_free(&pkt); return 0; }
	if (avformat_find_stream_info(ic, NULL) >= 0) {
		int v = av_find_best_stream(ic, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
		while (v >= 0 && av_read_frame(ic, pkt) >= 0) {
			if (pkt->stream_index == v) { ok = fit_picture(pkt, ic->streams[v]->codecpar, out, size); break; }
			av_packet_unref(pkt);
		}
	}
	av_packet_free(&pkt); avformat_close_input(&ic);
	return ok;
}

int pl_track(void) { int t; pthread_mutex_lock(&mx); t = P.track; pthread_mutex_unlock(&mx); return t; }
double pl_duration(void)
{
	double d;
	pthread_mutex_lock(&mx); d = P.duration; pthread_mutex_unlock(&mx);
	return d;
}

static double position_locked(void)
{
	double m;
	if (P.seek_req) return P.seek_target;
	m = clk_get();
	if (!isnan(m)) { double p = m - P.start_time; P.pos_hint = p < 0 ? 0 : p; }
	return P.pos_hint;
}

double pl_position(void)
{
	double p;
	pthread_mutex_lock(&mx); p = position_locked(); pthread_mutex_unlock(&mx);
	return p;
}

static int seek_to(double t, int relative)
{
	int ok = -1;
	pthread_mutex_lock(&mx);
	if (P.opened && P.seekable) {
		if (relative) t += position_locked();
		if (t > P.duration - 2) t = P.duration - 2;
		if (t < 0) t = 0;
		P.seek_target = t; P.seek_req = 1; P.seek_gen++; ok = 0;
		pthread_cond_broadcast(&cv);
	}
	pthread_mutex_unlock(&mx);
	return ok;
}
int pl_seek_rel(double s) { return seek_to(s, 1); }
int pl_seek_abs(double s) { return seek_to(s, 0); }

void pl_pause(int on)
{
	pthread_mutex_lock(&mx);
	P.user_paused = on; clk_update_run();
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&mx);
}
int pl_paused(void)
{
	int p;
	pthread_mutex_lock(&mx); p = P.user_paused; pthread_mutex_unlock(&mx);
	return p;
}

/* Next subtitle track (off after the last).  Returns its number, 0 for off, -1 if there are
 * none; name gets the language or the file name. */
int pl_cycle_subs(char *name, size_t n)
{
	int total, sel, r = -1; double pos;
	if (n) name[0] = 0;
	pthread_mutex_lock(&mx);
	total = P.n_subs + P.n_sub_files;
	if (P.opened && total > 0) {
		sel = P.s_sel + 1;
		while (sel < total && select_sub(sel) < 0) sel++;   /* one that cannot be opened is passed over */
		if (sel >= total) { select_sub(-1); r = 0; }
		else {
			r = sel + 1;
			if (sel < P.n_subs) {
				AVDictionaryEntry *l = av_dict_get(P.ic->streams[P.sub_ids[sel]]->metadata, "language", NULL, 0), *t = av_dict_get(P.ic->streams[P.sub_ids[sel]]->metadata, "title", NULL, 0);
				snprintf(name, n, "%s", l && strcmp(l->value, "und") ? l->value : t ? t->value : "");
				/* its packets are read with the rest of the file: start again from here so
				 * that the ones for this moment come by */
				pos = position_locked();
				if (P.seekable) { P.seek_target = pos; P.seek_req = 1; P.seek_gen++; }
			} else { const char *f = strrchr(P.sub_files[sel - P.n_subs], '/'); snprintf(name, n, "%s", f ? f + 1 : P.sub_files[sel - P.n_subs]); }
		}
		pthread_cond_broadcast(&cv);
	}
	pthread_mutex_unlock(&mx);
	return r;
}

static double sub_clock(int *dx, int *dy, int *dw, int *dh, int *vw, int *vh)
{
	double t; AVRational one = { 1, 1 };
	pthread_mutex_lock(&mx);
	t = P.opened && P.s_sel >= 0 ? clk_get() : NAN;
	if (isnan(t) && P.opened && P.s_sel >= 0) t = P.start_time + P.pos_hint;   /* paused, or between a seek and the first sound */
	*vw = P.vw; *vh = P.vh;
	pthread_mutex_unlock(&mx);
	if (*vw > 0 && *vh > 0) target_size_wh(*vw, *vh, one, dw, dh); else { *dw = SCR_W; *dh = SCR_H; }
	*dx = (SCR_W - *dw) / 2; *dy = (SCR_H - *dh) / 2;
	return t;
}
int pl_sub_due(void) { int a, b, c, d, e, f; double t = sub_clock(&a, &b, &c, &d, &e, &f); return isnan(t) ? 0 : sub_due(t); }
void pl_sub_draw(uint16_t *fb, int lift) { int dx, dy, dw, dh, vw, vh; double t = sub_clock(&dx, &dy, &dw, &dh, &vw, &vh); if (!isnan(t)) sub_draw(fb, t, dx, dy, dw, dh, vw, vh, lift); }

int pl_cycle_audio(void)
{
	int no = 0, at = 0; double pos;
	pthread_mutex_lock(&mx);
	if (P.opened && P.has_audio && P.n_audio > 1 && !P.pend_ic) {
		for (int i = 0; i < P.n_audio; i++) if (P.audio_ids[i] == P.a_idx) at = i;
		at = (at + 1) % P.n_audio; no = at + 1;
		P.a_idx = P.audio_ids[at]; P.a_gen++;
		{ AVDictionaryEntry *l = av_dict_get(P.ic->streams[P.a_idx]->metadata, "language", NULL, 0); snprintf(P.alang, sizeof(P.alang), "%s", l ? l->value : ""); }
		q_flush(&P.aq);
		choose_discard();
		pos = position_locked();
		if (P.seekable) { P.seek_target = pos; P.seek_req = 1; P.seek_gen++; }   /* start both again from here, in step */
		pthread_cond_broadcast(&cv);
	}
	pthread_mutex_unlock(&mx);
	return no;
}

void pl_info(struct pl_info *i)
{
	memset(i, 0, sizeof(*i));
	pthread_mutex_lock(&mx);
	if (P.opened && P.ic) {                  /* computed music: its format and songs (synth.c) */
		AVDictionaryEntry *e = av_dict_get(P.ic->metadata, "nz_format", NULL, 0);
		if (e) snprintf(i->format, sizeof(i->format), "%s", e->value);
		if ((e = av_dict_get(P.ic->metadata, "nz_song", NULL, 0))) i->song = atoi(e->value);
		if ((e = av_dict_get(P.ic->metadata, "nz_songs", NULL, 0))) i->songs = atoi(e->value);
	}
	pthread_mutex_unlock(&mx);
	pthread_mutex_lock(&mx);
	snprintf(i->vcodec, sizeof(i->vcodec), "%s", P.vcodec); snprintf(i->acodec, sizeof(i->acodec), "%s", P.acodec);
	snprintf(i->alang, sizeof(i->alang), "%s", P.alang); snprintf(i->sink, sizeof(i->sink), "%s", P.sink);
	i->w = P.vw; i->h = P.vh; i->fps = P.fps; i->rate = P.arate; i->channels = P.ach;
	i->n_audio = P.n_audio; i->level = P.level; i->net = P.net; i->live = P.live; i->seekable = P.seekable;
	i->has_video = P.v_idx >= 0; i->has_audio = P.a_idx >= 0; i->hw = P.hw_active; i->v_kbps = P.br_kbps; i->hw_fails = P.hw_fails; i->hw_lowmem = P.hw_lowmem;
	for (int k = 0; k < P.n_audio; k++) if (P.audio_ids[k] == P.a_idx) i->audio_no = k + 1;
	i->buffered = P.opened ? (buffered() > 0 ? buffered() : 0) : 0; i->buffer_need = buffer_need();
	i->shown = P.shown; i->dropped = P.dropped; i->dropped_disp = P.dropped_disp; i->dropped_late = P.dropped - P.dropped_disp; i->decoded = P.decoded;
	pthread_mutex_unlock(&mx);
}

int pl_refresh(uint16_t *fb, int *wait_ms_out)
{
	int changed = 0, wait = 50;
	pthread_mutex_lock(&mx);
	if (P.opened && !P.pq_n && P.clk_run && P.v_idx >= 0) wait = 4;   /* a picture may arrive and be due any moment */
	while (P.opened && P.pq_n) {
		struct pic *p = &P.pq[P.pq_r]; double m, diff; int show = 0;
		if (p->serial != P.serial) { P.pq_r = (P.pq_r + 1) % PQ_N; P.pq_n--; continue; }
		m = clk_get();
		if (P.shown_serial != p->serial) {   /* first picture after opening or seeking: show at once */
			show = 1;
			if (P.a_idx < 0 || P.a_done) clk_set(p->pts);
		} else if (!P.clk_run) break;
		else if (isnan(m)) {                 /* sound has not started: wait a moment, then go by the picture */
			double now = now_s();
			if (P.a_idx < 0 || P.a_done) { clk_set(p->pts); show = 1; }
			else if (P.nan_since == 0) { P.nan_since = now; wait = 10; break; }
			else if (now - P.nan_since > 1.0) { clk_set(p->pts); show = 1; }
			else { wait = 10; break; }
		} else {
			P.nan_since = 0;
			diff = p->pts - m;
			if (fabs(diff) > 10.0) {         /* time stamps jumped (live streams do that) */
				show = 1;
				if (P.a_idx < 0 || P.a_done) clk_set(p->pts);
			} else if (diff > 0.002) { wait = (int)(diff * 1000) + 1; break; }
			else if (P.pq_n > 1 && P.pq[(P.pq_r + 1) % PQ_N].serial == P.serial && P.pq[(P.pq_r + 1) % PQ_N].pts <= m) {
				P.pq_r = (P.pq_r + 1) % PQ_N; P.pq_n--; P.dropped++; P.dropped_disp++;   /* the next one is due as well */
				continue;
			} else show = 1;
		}
		if (show) {
			memcpy(fb, p->px, sizeof(p->px));
			P.shown_serial = p->serial; P.shown++; changed = 1;
			P.pq_r = (P.pq_r + 1) % PQ_N; P.pq_n--;
			wait = 4;
			pthread_cond_broadcast(&cv);
			/* how long until the one after it? */
			if (P.pq_n && P.clk_run && !isnan(m = clk_get())) {
				diff = P.pq[P.pq_r].pts - m;
				wait = diff > 0.25 ? 250 : diff > 0.001 ? (int)(diff * 1000) : 1;
			}
		}
		break;
	}
	pthread_mutex_unlock(&mx);
	if (wait > 250) wait = 250;
	*wait_ms_out = wait;
	return changed;
}

/* ---- voices of computed music (synth.c): looked up under the lock, so that the input
 * cannot be closed meanwhile (gapless change-over, pl_close) ---- */
int pl_voices(struct synth_voices *v)
{
	struct synth *s;
	pthread_mutex_lock(&mx);
	if ((s = synth_of_input(P.ic))) synth_voices(s, (long long)(position_locked() * synth_rate(s)), v);
	else { memset(v, 0, sizeof(*v)); v->pattern = -1; }
	pthread_mutex_unlock(&mx);
	return v->n;
}
void pl_voice_mute(uint64_t mask)
{
	struct synth *s;
	pthread_mutex_lock(&mx);
	if ((s = synth_of_input(P.ic))) synth_set_mute(s, mask);
	pthread_mutex_unlock(&mx);
}
int pl_pattern(int p, int r0, int nr, int c0, int nc, uint8_t *cells)
{
	struct synth *s; int r = 0;
	pthread_mutex_lock(&mx);
	if ((s = synth_of_input(P.ic))) r = synth_pattern(s, p, r0, nr, c0, nc, cells);
	pthread_mutex_unlock(&mx);
	return r;
}
