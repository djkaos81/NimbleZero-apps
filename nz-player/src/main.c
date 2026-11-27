/* SPDX-License-Identifier: GPL-2.0-only
 * nz-player - movie and IPTV player for NimbleZero (M5Stack Cardputer Zero, 320x170).
 *
 * Screens: file selector (two modes, Tab switches) -> channel list (IPTV) -> playback;
 * Options and Help from the selector, Options also during playback.
 *
 * Keys follow the NimbleZero launcher: F/X/Z/C are up/down/left/right without Fn; real
 * arrow keys work as well.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <linux/input-event-codes.h>
#include "nzp.h"

/* Everything outside the picture is drawn with the kit of the NimbleZero SDK (nzui_kit.h,
 * see its STYLE.md): colours NZK_*, sizes from the system font's cell (nzui_cw x nzui_ch). */
#define OSD_H     (2 * nzui_ch + 14)       /* 30: the bar at the bottom during playback */
#define OSD_Y1    (nzui_h - OSD_H + 3)     /* its first line: state and title */
#define OSD_Y2    (nzui_h - nzui_ch - 5)   /* its second line: time and position */
#define INFO_LH   (nzui_ch + 1)            /* line of the technical overlay */

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

/* ---------------- drawing helpers ---------------- */
static void dim(int x, int y, int w, int h)
{
	for (int j = y < 0 ? 0 : y; j < y + h && j < SCR_H; j++)
		for (int i = x < 0 ? 0 : x; i < x + w && i < SCR_W; i++) nzui_fb[j * SCR_W + i] = (nzui_fb[j * SCR_W + i] >> 2) & 0x39E7;
}
static void fmt_time(char *b, size_t n, double s, int hours)
{
	long t = s < 0 ? 0 : (long)s;
	if (hours) snprintf(b, n, "%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60);
	else snprintf(b, n, "%02ld:%02ld", t / 60, t % 60);
}

/* ---------------- options ---------------- */
static const int buf_steps[] = { 0, 500, 1000, 2000, 3000, 5000, 8000, 10000, 15000, 20000, 30000 };
static const int seek_steps[] = { 5, 10, 15, 30, 60, 120 };
static const char *scaler_names[] = { "Fast (rough)", "Bilinear", "Bicubic (sharper)", "Lanczos (sharpest)" };
static const char *aspect_names[] = { "Fit (whole picture)", "Fill (crop edges)", "Stretch" };
static const char *speed_names[] = { "Automatic", "Full quality", "Fast", "Fastest" };

static int step_in(const int *t, int n, int cur, int d)
{
	int i, best = 0;
	for (i = 0; i < n; i++) if (abs(t[i] - cur) < abs(t[best] - cur)) best = i;
	best += d; if (best < 0) best = 0; if (best >= n) best = n - 1;
	return t[best];
}

enum { O_BUFFER, O_RECONNECT, O_HWDEC, O_SCALER, O_ASPECT, O_SPEED, O_SEEK, O_RESUME, O_AVDELAY, O_VOLUME, O_INFO, O_SUBS, O_SUBSIZE, O_COUNT };
static const char *opt_names[O_COUNT] = { "Stream buffer", "Reconnect live streams", "GPU decoding", "Scaling filter", "Picture shape", "Decoding",
	"Seek step", "Resume movies", "Sound timing", "Volume", "Technical overlay", "Subtitles at start", "Subtitle size" };

static void opt_value(int o, char *b, size_t n)
{
	switch (o) {
	case O_BUFFER: if (cfg.buffer_ms) snprintf(b, n, "%.1f s", cfg.buffer_ms / 1000.0); else snprintf(b, n, "Off"); break;
	case O_RECONNECT: snprintf(b, n, "%s", cfg.reconnect ? "On" : "Off"); break;
	case O_HWDEC: snprintf(b, n, "%s", cfg.hwdec ? "Automatic" : "Off"); break;
	case O_SUBS: snprintf(b, n, "%s", cfg.subs ? "On" : "Off"); break;
	case O_SUBSIZE: snprintf(b, n, "%s", cfg.sub_size == 0 ? "Small" : cfg.sub_size == 2 ? "Large" : "Normal"); break;
	case O_SCALER: snprintf(b, n, "%s", scaler_names[cfg.scaler]); break;
	case O_ASPECT: snprintf(b, n, "%s", aspect_names[cfg.aspect]); break;
	case O_SPEED: snprintf(b, n, "%s", speed_names[cfg.speed]); break;
	case O_SEEK: snprintf(b, n, "%d s", cfg.seek_s); break;
	case O_RESUME: snprintf(b, n, "%s", cfg.resume ? "On" : "Off"); break;
	case O_AVDELAY: if (cfg.av_delay_ms) snprintf(b, n, "%+d ms (%s)", cfg.av_delay_ms, cfg.av_delay_ms > 0 ? "later" : "earlier"); else snprintf(b, n, "0 ms"); break;
	case O_VOLUME: snprintf(b, n, "%d %%", cfg.volume); break;
	case O_INFO: snprintf(b, n, "%s", cfg.show_info ? "On" : "Off"); break;
	}
}
static const char *opt_help(int o)
{
	switch (o) {
	case O_BUFFER: return "Network streams: collected before play";
	case O_RECONNECT: return "Reopen a live stream that stops";
	case O_HWDEC: return "H.264 up to 1080p; from the next video";
	case O_SCALER: return "Software decoding only: how it shrinks";
	case O_ASPECT: return "Key A changes this during playback";
	case O_SPEED: return "Software decoding only: short cuts";
	case O_SEEK: return "Seconds per left/right press";
	case O_RESUME: return "Continue a movie where it was stopped";
	case O_AVDELAY: return "Sound against picture; keys J and K";
	case O_VOLUME: return "This player only; system: Options menu";
	case O_INFO: return "Codec, frames, buffer; key I";
	}
	return "";
}
static void opt_change(int o, int d)
{
	switch (o) {
	case O_BUFFER: cfg.buffer_ms = step_in(buf_steps, sizeof(buf_steps) / sizeof(int), cfg.buffer_ms, d); break;
	case O_RECONNECT: cfg.reconnect = !cfg.reconnect; break;
	case O_HWDEC: cfg.hwdec = !cfg.hwdec; break;
	case O_SCALER: cfg.scaler = (cfg.scaler + 4 + d) % 4; break;
	case O_ASPECT: cfg.aspect = (cfg.aspect + 3 + d) % 3; break;
	case O_SPEED: cfg.speed = (cfg.speed + 4 + d) % 4; break;
	case O_SEEK: cfg.seek_s = step_in(seek_steps, sizeof(seek_steps) / sizeof(int), cfg.seek_s, d); break;
	case O_RESUME: cfg.resume = !cfg.resume; break;
	case O_AVDELAY: cfg.av_delay_ms += d * 25; if (cfg.av_delay_ms > 1000) cfg.av_delay_ms = 1000; if (cfg.av_delay_ms < -1000) cfg.av_delay_ms = -1000; break;
	case O_VOLUME: cfg.volume += d * 5; if (cfg.volume > 100) cfg.volume = 100; if (cfg.volume < 0) cfg.volume = 0; break;
	case O_INFO: cfg.show_info = !cfg.show_info; break;
	case O_SUBS: cfg.subs = !cfg.subs; break;
	case O_SUBSIZE: cfg.sub_size = (cfg.sub_size + 3 + d) % 3; break;
	}
}

/* returns -1 if the program should leave */
static int options_screen(void)
{
	static int sel; struct nzk_option o[O_COUNT]; int r;
	for (int k = 0; k < O_COUNT; k++) { o[k].name = opt_names[k]; o[k].help = opt_help(k); o[k].value = opt_value; o[k].change = opt_change; }
	r = nzk_options("Options", o, O_COUNT, &sel);
	cfg_save();
	return r;
}

static int help_screen(void)
{
	static const char *const l[] = {
		"Lists    F/X up/down   Z/C page",
		"         \u21B5 open   \u232B folder above",
		"         \u21E5 Movies/IPTV   O options",
		"Playing  Z/C seek      F/X volume",
		"         \u2423 pause       \u238B back",
		"         A picture shape   M mute",
		"         N/P next/previous  I details",
		"         T sound track  S subtitles",
		"         J/K sound earlier/later",
		"         1-9 jump to 10%-90%",
		"         \u21B5 show/hide the bar",
		"Arrow keys (Fn) work like F/X/Z/C.",
	};
	return nzk_help("Keys", "v" NZP_VERSION, l, (int)(sizeof(l) / sizeof(l[0])));
}

/* ---------------- playback ---------------- */
enum { PLAY_BACK, PLAY_NEXT, PLAY_PREV, PLAY_QUIT };

static void draw_icon(int x, int y, enum pl_state st)
{
	const int h = nzui_ch;                  /* the icon is one text cell */
	if (st == PL_PAUSED) { nzui_rect(x, y, h * 3 / 8, h, NZK_TEXT); nzui_rect(x + h * 5 / 8, y, h * 3 / 8, h, NZK_TEXT); }
	else if (st == PL_PLAYING) for (int i = 0; i < h / 2; i++) nzui_rect(x + i * 2, y + i, 2, h - i * 2, NZK_TEXT);
	else nzui_rect(x + 1, y + 1, h - 2, h - 2, NZK_HI);
}

static void draw_osd(const char *title, enum pl_state st, const struct pl_info *in, double pos, double dur, double live_since, int reconnects)
{
	char a[24], b[24]; const uint16_t track = NZUI_RGB(70, 70, 70);
	dim(0, nzui_h - OSD_H, nzui_w, OSD_H);
	draw_icon(4, OSD_Y1, st);
	nzk_text_scroll(4 + nzui_cw + 6, OSD_Y1, NZK_TEXT, NZK_COLS - 3, title, 1);
	if (dur > 0) {
		int hours = dur >= 3600, x0, x1, fill;
		fmt_time(a, sizeof(a), pos, hours); fmt_time(b, sizeof(b), dur, hours);
		x0 = 4 + nzui_cw * nzui_cells(a) + 6; x1 = nzui_w - 4 - nzui_cw * nzui_cells(b) - 6;
		nzk_text(4, OSD_Y2, NZK_TEXT, NZK_COLS, a); nzk_text(x1 + 6, OSD_Y2, NZK_TEXT, NZK_COLS, b);
		nzui_rect(x0, OSD_Y2 + 2, x1 - x0, 4, track);
		fill = (int)((x1 - x0) * (pos / dur)); if (fill > x1 - x0) fill = x1 - x0;
		nzui_rect(x0, OSD_Y2 + 2, fill, 4, NZK_HI); nzui_rect(x0 + fill - 1, OSD_Y2, 3, nzui_ch, NZK_TEXT);
	} else {
		int bw = 10 * nzui_cw, x0 = nzui_w - 4 - bw, lw = 4 * nzui_cw + 4, tx = 4 + lw + 6, fill;
		nzui_rect(4, OSD_Y2 - 1, lw, nzui_ch + 2, NZK_RED); nzk_text(6, OSD_Y2, NZK_TEXT, 4, "LIVE");
		fmt_time(a, sizeof(a), now_s() - live_since, now_s() - live_since >= 3600);
		nzk_text(tx, OSD_Y2, NZK_TEXT, NZK_COLS, a);
		if (reconnects) nzui_text(tx + nzui_cw * (nzui_cells(a) + 1), OSD_Y2, NZK_MUTED, "r%d", reconnects);
		if (in->net && in->buffer_need > 0) {      /* how full the stream buffer is */
			double f = in->buffered / in->buffer_need; if (f > 1) f = 1;
			fill = (int)(bw * f);
			nzui_text(x0 - nzui_cw * 9, OSD_Y2, NZK_MUTED, "buf %3.1fs", in->buffered > 99 ? 99.0 : in->buffered);
			nzui_rect(x0, OSD_Y2 + 2, bw, 4, track); nzui_rect(x0, OSD_Y2 + 2, fill, 4, f < 0.3 ? NZK_RED : NZK_GREEN);
		}
	}
}

/* a box in the middle of the picture: one or two centred lines of at most 28 cells */
static void draw_box(const char *l1, const char *l2)
{
	const int maxc = 28; int w = (maxc + 2) * nzui_cw, h = l2 ? 3 * nzui_ch + 12 : 2 * nzui_ch + 8, x = (nzui_w - w) / 2, y = (nzui_h - h) / 2 - nzui_ch;
	int c1 = nzui_cells(l1), c2 = l2 ? nzui_cells(l2) : 0;
	dim(x, y, w, h);
	if (c1 > maxc) c1 = maxc;
	if (c2 > maxc) c2 = maxc;
	nzk_text_scroll(x + (w - nzui_cw * c1) / 2, y + nzui_ch, NZK_TEXT, maxc, l1, 0);
	if (l2) nzk_text_scroll(x + (w - nzui_cw * c2) / 2, y + 2 * nzui_ch + 4, NZK_MUTED, maxc, l2, 0);
}

static void draw_info(const struct pl_info *in)
{
	static unsigned long last_shown, last_dec; static double last_t, fps_out, fps_dec, gap_max, gap_show, pres_avg, pres_max, last_call;
	static const char *lv[] = { "full quality", "less deblocking", "no deblocking", "no deblock, B-frames", "key frames only" };
	double t = now_s(); int y = 2;
	/* longest time between two passes of the screen loop: a stall here costs pictures */
	if (last_call > 0 && t - last_call > gap_max && t - last_call < 5) gap_max = t - last_call;
	last_call = t;
	if (t - last_t >= 1.0 || in->shown < last_shown) {
		if (last_t > 0 && in->shown >= last_shown) { fps_out = (in->shown - last_shown) / (t - last_t); fps_dec = (in->decoded - last_dec) / (t - last_t); }
		last_shown = in->shown; last_dec = in->decoded; last_t = t;
		plat_present_stats(&pres_avg, &pres_max); gap_show = gap_max * 1000; gap_max = 0;
	}
	dim(0, 0, 35 * nzui_cw, 6 + INFO_LH * 7);
	if (in->has_video) {
		if (in->v_kbps >= 1000) nzui_text(4, y, NZK_TEXT, "%s %dx%d %.4g fps %.1f Mb/s", in->vcodec, in->w, in->h, in->fps, in->v_kbps / 1000);
		else if (in->v_kbps > 0) nzui_text(4, y, NZK_TEXT, "%s %dx%d %.4g fps %.0f kb/s", in->vcodec, in->w, in->h, in->fps, in->v_kbps);
		else nzui_text(4, y, NZK_TEXT, "%s %dx%d %.4g fps", in->vcodec, in->w, in->h, in->fps);
		y += INFO_LH;
	}
	if (in->has_audio) nzui_text(4, y, NZK_TEXT, "%s %d Hz %d ch  out:%s", in->acodec, in->rate, in->channels, in->sink), y += INFO_LH;
	if (in->has_video) {
		nzui_text(4, y, NZK_TEXT, "shown %.0f/s decoded %.0f/s", fps_out, fps_dec), y += INFO_LH;
		nzui_text(4, y, in->dropped ? NZK_HI : NZK_TEXT, "skipped: late %lu, screen %lu", in->dropped_late, in->dropped_disp), y += INFO_LH;
		nzui_text(4, y, NZK_TEXT, "decoding: %s", in->hw ? "GPU (and scaling)" : lv[in->level > 4 ? 4 : in->level]), y += INFO_LH;
		nzui_text(4, y, NZK_TEXT, "draw %.1f/%.1f ms  loop %.0f ms", pres_avg, pres_max, gap_show), y += INFO_LH;
	}
	nzui_text(4, y, NZK_TEXT, "buffer %.1f s  screen:%s", in->buffered, plat_output());
}

/* Play one item.  local_path is set for a file of the user (resume applies). */
static int play(const char *url, const char *title, const char *ua, const char *ref, const char *local_path)
{
	static uint16_t vframe[SCR_W * SCR_H];
	struct nzui_event ev; struct pl_info in; enum pl_state st;
	double osd_until, toast_until = 0, last_draw = 0, opened_at = 0, live_since = now_s(), retry_at = 0, start = 0;
	char toast[80] = ""; int result = PLAY_BACK, muted_vol = -1, osd_pinned = 0, reconnects = 0, played = 0, fails = 0, wait = 20, resumed = 0;

	if (local_path && cfg.resume) start = resume_get(local_path);
	memset(vframe, 0, sizeof(vframe));
	plat_allow_idle(0);
	pl_open(url, ua, ref, start);
	osd_until = now_s() + 4;
	if (start > 1) { char t[16]; fmt_time(t, sizeof(t), start, start >= 3600); snprintf(toast, sizeof(toast), "Resumed at %s  0:restart", t); toast_until = now_s() + 4; resumed = 1; }
#define TOAST(...) do { snprintf(toast, sizeof(toast), __VA_ARGS__); toast_until = now_s() + 1.8; } while (0)

	int hw_fails_seen = 0; static int lowmem_told;
	for (;;) {
		int changed, r; double t, pos, dur;
		st = pl_state();
		changed = pl_refresh(vframe, &wait);
		t = now_s();
		pl_info(&in);
		if (in.hw_fails > hw_fails_seen) { TOAST("GPU decoder failed: software"); toast_until = now_s() + 5.0; }
		if (in.hw_lowmem && !lowmem_told) { TOAST("Need %dMB VRAM for HW decode: Using SW", HW_MIN_GPU_MB);   /* 38 characters: the most one line holds */ toast_until = now_s() + 6.0; lowmem_told = 1; }   /* once per start of the player */
		hw_fails_seen = in.hw_fails;
		if (st == PL_PLAYING) { if (!opened_at) opened_at = t; if (t - opened_at > 20) { played = 1; fails = 0; } }

		/* a live stream that stopped: open it again (a few times) */
		if ((st == PL_ERROR || st == PL_ENDED) && !retry_at) {
			int live = st == PL_ERROR ? is_url(url) && !local_path : in.live && in.net;
			if (live && cfg.reconnect && fails < (played ? 5 : 1)) { fails++; retry_at = t + 1.5; }
			else if (st == PL_ERROR) { char e[160]; snprintf(e, sizeof(e), "%s", pl_error()); pl_close(); plat_allow_idle(1); nzk_message("Cannot play", title, e); return PLAY_BACK; }
			else { if (local_path) resume_set(local_path, 0); result = PLAY_BACK; break; }
		}
		if (retry_at && t >= retry_at) { retry_at = 0; opened_at = 0; reconnects++; pl_close(); pl_open(url, ua, ref, 0); continue; }

		pos = pl_position(); dur = pl_duration();
		if (changed || t - last_draw > 0.2 || pl_sub_due()) {
			int bar = osd_pinned || t < osd_until || st != PL_PLAYING || !in.has_video;
			memcpy(nzui_fb, vframe, sizeof(vframe));
			pl_sub_draw(nzui_fb, bar && in.has_video ? OSD_H : 0);   /* above the bar while it is shown */
			if (!in.has_video && in.has_audio && st != PL_OPENING && st != PL_ERROR) {
				nzui_clear(NZUI_BLACK);
				for (int i = 0; i < 5; i++) {      /* a few bars so the screen is not empty */
					int h = 8 + (int)((i * 37 + (long)(t * 6) * (i + 3)) % 30) * (st == PL_PLAYING);
					nzui_rect(nzui_w / 2 - 30 + i * 13, nzui_h / 2 + 5 - h, 9, h, NZK_BAR);
				}
				nzk_text((nzui_w - nzui_cw * nzui_cells("Sound only")) / 2, nzui_h / 2 + 15, NZK_MUTED, NZK_COLS, "Sound only");
			}
			if (retry_at) draw_box(played ? "Stream stopped" : "No answer yet", played ? "Reconnecting..." : "Trying once more...");
			else if (st == PL_OPENING) draw_box("Opening...", "Esc: cancel");
			else if (st == PL_BUFFERING && in.net && in.buffer_need > 0.2) {
				char b[32]; double f = in.buffered / in.buffer_need;
				snprintf(b, sizeof(b), "Buffering %d%%", f > 1 ? 100 : (int)(f * 100));
				draw_box(b, NULL);
			}
			if (cfg.show_info && st != PL_OPENING) draw_info(&in);
			if (t < toast_until) {             /* at the top right, under the technical overlay if it is shown */
				int c = nzui_cells(toast), w, ty = cfg.show_info ? 9 + INFO_LH * 7 : 2;
				if (c > NZK_COLS - 1) c = NZK_COLS - 1;
				w = nzui_cw * c + 8;
				dim(nzui_w - w - 2, ty, w, nzui_ch + 4); nzk_text(nzui_w - w + 2, ty + 2, NZK_HI, c, toast);
			}
			if (bar) draw_osd(title, retry_at ? PL_BUFFERING : st, &in, pos, dur, live_since, reconnects);
			plat_present();
			last_draw = t;
		}

		plat_allow_idle(st == PL_PAUSED);
		r = plat_poll(&ev, wait < 1 ? 1 : wait > 100 ? 100 : wait);
		if (r < 0) { result = PLAY_QUIT; break; }
		if (r != 1 || !ev.value) continue;
		osd_until = now_s() + 3; last_draw = 0;
		switch (ev.key) {
		case KEY_ESC: case KEY_BACKSPACE: case KEY_Q: if (ev.value == 1) goto leave; break;
		case KEY_SPACE: if (ev.value == 1 && st != PL_OPENING) pl_pause(!pl_paused()); break;
		case KEY_LEFT: case KEY_Z: case KEY_RIGHT: case KEY_C:
			if (pl_seek_rel((ev.key == KEY_LEFT || ev.key == KEY_Z) ? -cfg.seek_s : cfg.seek_s) < 0 && st != PL_OPENING) TOAST("Live: cannot seek");
			break;
		case KEY_UP: case KEY_F: case KEY_DOWN: case KEY_X:
			cfg.volume += (ev.key == KEY_UP || ev.key == KEY_F) ? 5 : -5;
			if (cfg.volume > 100) cfg.volume = 100;
			if (cfg.volume < 0) cfg.volume = 0;
			muted_vol = -1; TOAST("Volume %d%%", cfg.volume);
			break;
		case KEY_M: if (ev.value == 1) { if (muted_vol >= 0) { cfg.volume = muted_vol; muted_vol = -1; TOAST("Volume %d%%", cfg.volume); } else { muted_vol = cfg.volume; cfg.volume = 0; TOAST("Muted"); } } break;
		case KEY_A: if (ev.value == 1) { cfg.aspect = (cfg.aspect + 1) % 3; TOAST("%s", aspect_names[cfg.aspect]); } break;
		case KEY_I: if (ev.value == 1) cfg.show_info = !cfg.show_info; break;
		case KEY_T: if (ev.value == 1) { int n = pl_cycle_audio(); if (n) { struct pl_info i2; pl_info(&i2); if (i2.alang[0]) TOAST("Sound track %d of %d (%s)", n, in.n_audio, i2.alang); else TOAST("Sound track %d of %d", n, in.n_audio); } else TOAST("One sound track"); } break;
		case KEY_S: if (ev.value == 1) { char nm[40]; int n = pl_cycle_subs(nm, sizeof(nm)); if (n < 0) TOAST("No subtitles"); else if (!n) TOAST("Subtitles off"); else if (nm[0]) TOAST("Subtitles %d: %s", n, nm); else TOAST("Subtitles %d", n); } break;
		case KEY_J: case KEY_K: case KEY_COMMA: case KEY_DOT:
			cfg.av_delay_ms += ev.key == KEY_DOT || ev.key == KEY_K ? 25 : -25;
			if (cfg.av_delay_ms > 1000) cfg.av_delay_ms = 1000;
			if (cfg.av_delay_ms < -1000) cfg.av_delay_ms = -1000;
			TOAST("Sound %+d ms", cfg.av_delay_ms);
			break;
		case KEY_N: if (ev.value == 1) { result = PLAY_NEXT; goto leave; } break;
		case KEY_P: if (ev.value == 1) { result = PLAY_PREV; goto leave; } break;
		case KEY_ENTER: if (ev.value == 1) { osd_pinned = !osd_pinned; if (!osd_pinned) osd_until = 0; } break;
		case KEY_O:
			if (ev.value == 1) {
				int was = pl_paused();
				pl_pause(1);
				if (options_screen() < 0) { result = PLAY_QUIT; goto leave; }
				pl_pause(was);
			}
			break;
		case KEY_0: if (ev.value == 1 && (resumed || in.seekable)) { pl_seek_abs(0); resumed = 0; } break;
		default:
			if (ev.value == 1 && ev.key >= KEY_1 && ev.key <= KEY_9 && dur > 0) pl_seek_abs(dur * (ev.key - KEY_1 + 1) / 10.0);
			break;
		}
	}
leave:
	if (local_path && cfg.resume) {
		double pos = pl_position(), dur = pl_duration();
		st = pl_state();
		if (st != PL_OPENING && st != PL_ERROR && dur > 60) resume_set(local_path, st == PL_ENDED || pos > dur - 15 || pos < 5 ? 0 : pos - 2);
	}
	pl_close();
	cfg_save();
	plat_allow_idle(1);
	return result;
#undef TOAST
}

/* ---------------- channel list ---------------- */
static int channels_screen(const char *path)
{
	struct m3u m; struct nzui_event ev; int r, *view, nview = 0, group = -1 /* -1 group list, -2 all, >=0 one group */;
	struct nzk_list gl = {0}, cl = {0}; const int rows = NZK_ROWS;
	const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
	r = m3u_load(path, &m);
	if (r == 1) { r = play(path, base, NULL, NULL, NULL); return r == PLAY_QUIT ? -1 : 0; }   /* one HLS stream */
	if (r < 0 || !m.n) { m3u_free(&m); nzk_message("Channels", base, r < 0 ? "The file cannot be read." : "No channels found in this file."); return 0; }
	if (!(view = malloc((size_t)m.n * sizeof(int)))) { m3u_free(&m); return 0; }
	if (m.ngroups < 2) group = -2;
	for (;;) {
		int in_groups = group == -1; struct nzk_list *l = in_groups ? &gl : &cl; char hdr[300];
		if (in_groups) l->n = m.ngroups + 1;
		else {
			nview = 0;
			for (int i = 0; i < m.n; i++) if (group == -2 || (m.c[i].group && !strcmp(m.c[i].group, m.groups[group]))) view[nview++] = i;
			l->n = nview;
		}
		nzk_list_fit(l, rows);
		nzk_begin(); nzk_title("Channels", NULL);
		if (in_groups) snprintf(hdr, sizeof(hdr), "%s: %d groups, %d channels", base, m.ngroups, m.n);
		else snprintf(hdr, sizeof(hdr), "%s (%d)", group == -2 ? "All channels" : m.groups[group], l->n);
		nzk_subline(hdr, 0);
		for (int i = 0; i < rows && l->top + i < l->n; i++) {
			int k = l->top + i, y = NZK_LIST_Y + i * NZK_ROW_H, s = k == l->sel; char num[16];
			if (in_groups) nzk_row(0, y, nzui_w, s, NZK_LINK, "/", k == 0 ? "All channels" : m.groups[k - 1], NULL);
			else { snprintf(num, sizeof(num), "%d", k + 1); nzk_row(0, y, nzui_w, s, NZK_TEXT, NULL, m.c[view[k]].name, num); }
		}
		nzk_scrollbar(nzui_w - 2, NZK_LIST_Y - 1, rows * NZK_ROW_H, l->top, l->n, rows);
		nzk_footer(in_groups ? "\u21B5:open  \u238B:back  O:options  H:keys" : "\u21B5:play  \u238B:back  O:options  H:keys");
		nzk_end();
		if ((r = nzk_wait(&ev, nzk_timeout())) < 0) { free(view); m3u_free(&m); return -1; }
		if (r != 1 || !ev.value) continue;
		if (nzk_nav(ev.key)) { nzk_list_move(l, nzk_nav(ev.key), rows); continue; }
		if (ev.value != 1) continue;
		if (ev.key == KEY_ENTER && l->n) {
			if (in_groups) { group = gl.sel == 0 ? -2 : gl.sel - 1; cl.sel = cl.top = 0; }
			else for (;;) {                      /* N / P during playback move through the list shown */
				struct chan *c = &m.c[view[cl.sel]];
				r = play(c->url, c->name, c->ua, c->ref, NULL);
				if (r == PLAY_QUIT) { free(view); m3u_free(&m); return -1; }
				if (r == PLAY_NEXT) cl.sel = (cl.sel + 1) % nview;
				else if (r == PLAY_PREV) cl.sel = (cl.sel + nview - 1) % nview;
				else break;
			}
		} else if (ev.key == KEY_ESC || ev.key == KEY_BACKSPACE) {
			if (!in_groups && m.ngroups >= 2) group = -1;
			else break;
		} else if (ev.key == KEY_O) { if (options_screen() < 0) { free(view); m3u_free(&m); return -1; } }
		else if (ev.key == KEY_H) { if (help_screen() < 0) { free(view); m3u_free(&m); return -1; } }
	}
	free(view); m3u_free(&m);
	return 0;
}

/* ---------------- file selector ---------------- */
struct ent { char *name; int dir; long long size; };
static struct browser { char dir[512]; struct ent *e; struct nzk_list l; } br[2];   /* l.n: entries */
static int mode;                             /* 0 movies, 1 IPTV */

static int has_ext(const char *name, const char *list)
{
	const char *dot = strrchr(name, '.'); size_t n;
	if (!dot || !dot[1]) return 0;
	n = strlen(dot + 1);
	for (const char *p = list; *p; ) {
		const char *e = strchr(p, ' '); size_t l = e ? (size_t)(e - p) : strlen(p);
		if (l == n && !strncasecmp(p, dot + 1, n)) return 1;
		p += l; while (*p == ' ') p++;
	}
	return 0;
}
static int wanted(const char *name, int m)
{
	return has_ext(name, m ? "m3u m3u8" :
		"mp4 m4v mkv webm avi mov mpg mpeg m2v ts m2ts mts wmv flv f4v 3gp ogv vob divx asf rm rmvb mxf dv nut "
		"mp3 mp2 m4a m4b aac flac ogg oga opus wav aif aiff wma ac3 mka amr ape wv");
}
static int ent_cmp(const void *a, const void *b)
{
	const struct ent *x = a, *y = b;
	if (x->dir != y->dir) return y->dir - x->dir;
	return strcasecmp(x->name, y->name);
}
static void br_free(struct browser *b) { for (int i = 0; i < b->l.n; i++) free(b->e[i].name); free(b->e); b->e = NULL; b->l.n = 0; }

static void br_scan(struct browser *b, int m, const char *select)
{
	DIR *d; struct dirent *de; int alloc = 0;
	br_free(b);
	if (!(d = opendir(b->dir))) { snprintf(b->dir, sizeof(b->dir), "/"); d = opendir(b->dir); }
	while (d && (de = readdir(d))) {
		char p[1024]; struct stat st; struct ent e;
		if (de->d_name[0] == '.') continue;
		snprintf(p, sizeof(p), "%s/%s", b->dir, de->d_name);
		if (stat(p, &st)) continue;
		e.dir = S_ISDIR(st.st_mode); e.size = st.st_size;
		if (!e.dir && (!S_ISREG(st.st_mode) || !wanted(de->d_name, m))) continue;
		if (b->l.n == alloc) { struct ent *ne = realloc(b->e, (size_t)(alloc = alloc ? alloc * 2 : 64) * sizeof(*ne)); if (!ne) break; b->e = ne; }
		if (!(e.name = strdup(de->d_name))) break;
		b->e[b->l.n++] = e;
	}
	if (d) closedir(d);
	if (b->l.n) qsort(b->e, (size_t)b->l.n, sizeof(b->e[0]), ent_cmp);
	b->l.sel = b->l.top = 0;
	for (int i = 0; select && i < b->l.n; i++) if (!strcmp(b->e[i].name, select)) b->l.sel = i;
}

static void br_up(struct browser *b, int m)
{
	char was[256]; char *s = strrchr(b->dir, '/');
	if (!s || !strcmp(b->dir, "/")) return;
	snprintf(was, sizeof(was), "%s", s + 1);
	if (s == b->dir) s[1] = 0; else *s = 0;
	br_scan(b, m, was);
}

static void fmt_size(char *o, size_t n, long long s)
{
	if (s >= 1LL << 30) snprintf(o, n, "%.1fG", s / (double)(1LL << 30));
	else if (s >= 1 << 20) snprintf(o, n, "%lldM", s >> 20);
	else snprintf(o, n, "%lldK", (s + 1023) >> 10);
}

static const char *const tab_names[] = { "Movies", "IPTV" };
static void draw_browser(void)
{
	struct browser *b = &br[mode]; const int y0 = NZK_LIST_Y + NZK_TABS_H, rows = NZK_ROWS - 1;
	int n = nzui_cells(b->dir), cols = NZK_COLS - 1;
	nzk_list_fit(&b->l, rows);
	nzk_begin();
	nzk_title("Media Player", NULL);
	nzk_tabrow(tab_names, 2, mode);
	/* the folder: the path line under the tab row, its end if it is long */
	nzk_text(4, NZK_SUB_Y + NZK_TABS_H, NZK_MUTED, cols, n > cols ? nzui_skip_cells(b->dir, n - cols) : b->dir);
	for (int i = 0; i < rows && b->l.top + i < b->l.n; i++) {
		struct ent *e = &b->e[b->l.top + i]; int y = y0 + i * NZK_ROW_H, s = b->l.top + i == b->l.sel; char sz[12] = "";
		if (e->dir) nzk_row(0, y, nzui_w, s, NZK_LINK, "/", e->name, NULL);
		else { fmt_size(sz, sizeof(sz), e->size); nzk_row(0, y, nzui_w, s, NZK_TEXT, NULL, e->name, sz); }
	}
	if (!b->l.n) {
		nzk_text(8, y0 + 2 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, mode ? "No .m3u channel lists in this folder." : "No movies in this folder.");
		nzk_text(8, y0 + 4 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "Copy files here, e.g. with scp, or");
		nzk_text(8, y0 + 5 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "press \u232B for the folder above.");
	}
	nzk_scrollbar(nzui_w - 2, y0 - 1, rows * NZK_ROW_H, b->l.top, b->l.n, rows);
	nzk_footer(mode ? "\u21B5:open  \u21E5:next  O:options  H:keys" : "\u21B5:play  \u21E5:next  O:options  H:keys");
	nzk_end();
}

int main(int argc, char **argv)
{
	struct nzui_event ev; int r; const char *home = getenv("HOME");
	if (argc > 1 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-V"))) { printf("nz-player %s\n", NZP_VERSION); return 0; }
	cfg_load();
	{   /* a file named "debug" in the settings folder turns on extra lines in the log */
		char p[700]; const char *d = getenv("NZP_CONFIG_DIR");
		if (d) snprintf(p, sizeof(p), "%s/debug", d); else snprintf(p, sizeof(p), "%s/.config/nz-player/debug", home ? home : "/tmp");
		if (!access(p, F_OK)) setenv("NZP_DEBUG", "1", 0);
	}
	fprintf(stderr, "nz-player %s\n", NZP_VERSION);
	for (int m = 0; m < 2; m++) {
		struct stat st;
		snprintf(br[m].dir, sizeof(br[m].dir), "%s", cfg.dir[m]);
		if (!br[m].dir[0] || stat(br[m].dir, &st) || !S_ISDIR(st.st_mode)) snprintf(br[m].dir, sizeof(br[m].dir), "%s", home && *home ? home : "/");
		if (strlen(br[m].dir) > 1 && br[m].dir[strlen(br[m].dir) - 1] == '/') br[m].dir[strlen(br[m].dir) - 1] = 0;
	}
	if (plat_init()) { fprintf(stderr, "nz-player: no display\n"); return 1; }
	plat_allow_idle(1);
	if (argc > 1) {                          /* nz-player FILE-or-URL: play it, then leave */
		const char *b = strrchr(argv[1], '/');
		if (has_ext(argv[1], "m3u") || (has_ext(argv[1], "m3u8") && !is_url(argv[1]))) channels_screen(argv[1]);
		else play(argv[1], b && b[1] ? b + 1 : argv[1], NULL, NULL, is_url(argv[1]) ? NULL : argv[1]);
		plat_quit();
		return 0;
	}
	br_scan(&br[0], 0, NULL); br_scan(&br[1], 1, NULL);
	for (;;) {
		struct browser *b = &br[mode];
		draw_browser();
		if ((r = nzk_wait(&ev, nzk_timeout())) < 0) break;
		if (r != 1 || !ev.value) continue;
		if (nzk_nav(ev.key)) { nzk_list_move(&b->l, nzk_nav(ev.key), NZK_ROWS - 1); continue; }
		if (ev.value != 1) continue;
		if (nzk_leave(ev.key)) break;            /* Q, or Esc twice */
		if (ev.key == KEY_TAB) mode = !mode;
		else if (ev.key == KEY_BACKSPACE) br_up(b, mode);
		else if (ev.key == KEY_R) { char *keep = b->l.n ? strdup(b->e[b->l.sel].name) : NULL; br_scan(b, mode, keep); free(keep); }
		else if (ev.key == KEY_O) { if (options_screen() < 0) break; }
		else if (ev.key == KEY_H) { if (help_screen() < 0) break; }
		else if (ev.key == KEY_ENTER && b->l.n) {
			struct ent *e = &b->e[b->l.sel]; char p[1024];
			snprintf(p, sizeof(p), "%s%s%s", b->dir, strcmp(b->dir, "/") ? "/" : "", e->name);
			if (e->dir) { snprintf(b->dir, sizeof(b->dir), "%s", p); br_scan(b, mode, NULL); }
			else {
				snprintf(cfg.dir[mode], sizeof(cfg.dir[mode]), "%s", b->dir);
				if (mode) { if (channels_screen(p) < 0) break; }
				else for (;;) {                  /* N / P during playback: the next / previous file of the folder */
					int k = b->l.sel, res;
					e = &b->e[b->l.sel];
					snprintf(p, sizeof(p), "%s%s%s", b->dir, strcmp(b->dir, "/") ? "/" : "", e->name);
					res = play(p, e->name, NULL, NULL, p);
					if (res == PLAY_QUIT) goto out;
					if (res != PLAY_NEXT && res != PLAY_PREV) break;
					do k = (k + (res == PLAY_NEXT ? 1 : b->l.n - 1)) % b->l.n; while (b->e[k].dir && k != b->l.sel);
					if (k == b->l.sel) break;
					b->l.sel = k;
				}
				cfg_save();
			}
		}
	}
out:
	cfg_save();
	plat_quit();
	return 0;
}
