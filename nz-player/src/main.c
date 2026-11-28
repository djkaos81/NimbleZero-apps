/* SPDX-License-Identifier: GPL-2.0-only
 * nz-player - media player for NimbleZero (M5Stack Cardputer Zero, 320x170).
 *
 * Screens: three tabs (Browse: folders, files and lists; Stream: the lists in ~/streams;
 * Playlist: the queue) -> a list's entries -> playback; Options (three tabs) and the key
 * overview from everywhere, Options also during playback.
 *
 * Keys follow the NimbleZero style guide: F/X/Z/C are up/down/page without Fn; real arrow
 * keys work as well.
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

static const int moveon_steps[] = { 0, 15, 30, 60, 120 };

enum { O_BUFFER, O_RECONNECT, O_HWDEC, O_SCALER, O_ASPECT, O_SPEED, O_SEEK, O_RESUME, O_AVDELAY, O_VOLUME, O_INFO, O_SUBS, O_SUBSIZE,
	O_MOVEON, O_SCREENOFF, O_GAPLESS, O_RESUMEM, O_NPVIEW, O_MINIVIZ, O_COUNT };
static const char *opt_names[O_COUNT] = { "Stream buffer", "Reconnect live streams", "GPU decoding", "Scaling filter", "Picture shape", "Decoding",
	"Seek step", "Resume videos", "Sound timing", "Volume", "Technical overlay", "Subtitles at start", "Subtitle size",
	"Queued streams move on", "Screen off while playing", "Gapless playback", "Resume music", "Now Playing view",
	"Cover view visualizer" };
/* the three tabs of Options and their settings, in order */
static const char *const opt_tab_names[] = { "General", "Audio", "Video" };
static const int opt_tab[3][O_COUNT + 1] = {
	{ O_SEEK, O_BUFFER, O_RECONNECT, O_MOVEON, O_SCREENOFF, O_GAPLESS, O_INFO, -1 },
	{ O_VOLUME, O_AVDELAY, O_RESUMEM, O_NPVIEW, O_MINIVIZ, -1 },
	{ O_RESUME, O_HWDEC, O_SPEED, O_SCALER, O_ASPECT, O_SUBS, O_SUBSIZE, -1 },
};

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
	case O_MOVEON: if (cfg.move_on_min) snprintf(b, n, "%d min", cfg.move_on_min); else snprintf(b, n, "Off"); break;
	case O_SCREENOFF: snprintf(b, n, "%s", cfg.screen_off_play ? "Sound only" : "Never"); break;
	case O_GAPLESS: snprintf(b, n, "%s", cfg.gapless ? "On" : "Off"); break;
	case O_RESUMEM: snprintf(b, n, "%s", cfg.resume_music ? "On" : "Off"); break;
	case O_NPVIEW: snprintf(b, n, "%s", viz_names[cfg.viz]); break;
	case O_MINIVIZ: snprintf(b, n, "%s", cfg.mini_viz ? viz_names[cfg.mini_viz] : "Off"); break;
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
	case O_RESUME: return "Continue a video where it was stopped";
	case O_AVDELAY: return "Sound against picture; keys J and K";
	case O_VOLUME: return "This player only; system: Options menu";
	case O_INFO: return "Codec, frames, buffer; key I";
	case O_SUBS: return "Show the first subtitle track; key S";
	case O_SUBSIZE: return "Size of text subtitles";
	case O_MOVEON: return "A live stream in the queue gives way to the next entry after this time";
	case O_SCREENOFF: return "Sound without a picture: the screen switches off as in the launcher's Options";
	case O_GAPLESS: return "Sound files in the queue follow each other without a pause";
	case O_RESUMEM: return "Continue a sound file where it was stopped";
	case O_NPVIEW: return "What Now Playing shows when a song starts; key V changes it";
	case O_MINIVIZ: return "Under the titles in the cover view; Voices: music of game consoles, trackers, SID";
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
	case O_MOVEON: { int k = 0; while (k < 4 && moveon_steps[k] < cfg.move_on_min) k++; k = (k + 5 + d) % 5; cfg.move_on_min = moveon_steps[k]; break; }
	case O_SCREENOFF: cfg.screen_off_play = !cfg.screen_off_play; break;
	case O_GAPLESS: cfg.gapless = !cfg.gapless; break;
	case O_RESUMEM: cfg.resume_music = !cfg.resume_music; break;
	case O_NPVIEW: cfg.viz = (cfg.viz + VIZ_COUNT + d) % VIZ_COUNT; break;
	case O_MINIVIZ: cfg.mini_viz = (cfg.mini_viz + VIZ_COUNT + d) % VIZ_COUNT; break;
	}
}

/* Options in three tabs.  The kit's nzk_options() has no tab row (SDK 4e1ee98), so this is
 * its screen and keys with one: drawn with the kit's pieces, laid out as nzk_options lays
 * out its list, under a tab row.  Returns -1 if the program should leave. */
static int options_screen(void)
{
	static int tab, sel[3]; struct nzui_event ev; int r;
	const int y0 = NZK_TAB_SUB_Y, rows = (NZK_HELP_Y - 3 - y0) / NZK_ROW_H;
	for (;;) {
		const int *o = opt_tab[tab]; int n = 0; struct nzk_list l;
		while (o[n] >= 0) n++;
		l.n = n; l.sel = sel[tab]; l.top = 0;
		if (l.sel >= rows) l.top = l.sel - rows + 1;
		nzk_list_fit(&l, rows);
		nzk_begin(); nzk_title("Options", NULL);
		nzk_tabrow(opt_tab_names, 3, tab);
		for (int i = 0; i < rows && l.top + i < n; i++) {
			int k = l.top + i, y = y0 + i * NZK_ROW_H, s = k == l.sel, vl; char v[80] = "";
			opt_value(o[k], v, sizeof(v));
			vl = nzui_cells(v);
			if (s) nzui_rect(0, y - 1, nzui_w - 3, NZK_ROW_H, NZK_SEL);
			nzk_text(4, y, s ? NZK_HI : NZK_TEXT, NZK_COLS - 3 - vl, opt_names[o[k]]);
			nzk_text(nzui_w - 6 - nzui_cw * vl, y, s ? NZK_HI : NZK_LINK, NZK_COLS - 3, v);
		}
		nzk_scrollbar(nzui_w - 2, y0 - 1, rows * NZK_ROW_H, l.top, n, rows);
		nzk_helpline(opt_help(o[l.sel]), tab * 100 + l.sel);
		nzk_footer("Z/C/↵:change  ⇥:next  ⎋:back");
		nzk_end();
		if ((r = nzk_wait(&ev, nzk_timeout())) < 0) { cfg_save(); return -1; }
		if (r != 1 || !ev.value) continue;
		switch (nzk_nav(ev.key)) {
		case NZK_NAV_UP: case NZK_NAV_DOWN: nzk_list_move(&l, nzk_nav(ev.key), rows); sel[tab] = l.sel; continue;
		case NZK_NAV_PGUP: opt_change(o[l.sel], -1); continue;
		case NZK_NAV_PGDN: opt_change(o[l.sel], 1); continue;
		}
		if (ev.value != 1) continue;
		if (ev.key == KEY_ENTER || ev.key == KEY_SPACE) opt_change(o[l.sel], 1);
		else if (ev.key == KEY_TAB) tab = (tab + (nzk_shift ? 2 : 1)) % 3;
		else if (ev.key == KEY_ESC || ev.key == KEY_BACKSPACE || ev.key == KEY_O || ev.key == KEY_Q) { cfg_save(); return 0; }
	}
}

static int help_screen(void)
{
	static const char *const l[] = {
		"Lists    ↵ open/play  ␣ add to queue",
		"         ⌫ folder above  ⇥ next tab",
		"         N back to what plays",
		"Playlist D remove  ⇧D all  ⇧F/X move",
		"         S save as .m3u  O options",
		"Playing  Z/C seek; live: channel",
		"         F/X volume  ␣ pause  ⌫ stop",
		"         N/P next/previous  A shape",
		"         T sound  S subtitles  M mute",
		"         J/K sound earlier/later",
		"         1-9 jump  I info  ↵ bar",
		"Music    ⎋ lists  ⇥ playlist  V view",
		"Arrow keys (Fn) work like F/X/Z/C.",
	};
	return nzk_help("Keys", "v" NZP_VERSION, l, (int)(sizeof(l) / sizeof(l[0])));
}

/* ---------------- playback ---------------- */
enum { PLAY_NEXT, PLAY_PREV, PLAY_ENDED, PLAY_FAILED,
       PLAY_GAPLESS };       /* ended, and the player already plays the next entry (pl_set_next) */
enum { PF_LIST = 1,          /* played from a list: on a live stream Z/C go to the previous / next entry */
       PF_QUEUE = 2,         /* played from the queue: errors are not shown (the queue moves on), "move on" applies */
       PF_SINGLE = 4 };      /* one file from the command line: leaving Now Playing stops it */
/* the main screen's tabs (here because Tab in Now Playing goes to the Playlist) */
enum { T_BROWSE, T_STREAM, T_PLAYLIST };
static int tab;
static struct nzk_list ql;                   /* the list of tab Playlist */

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
	if (in->has_audio) nzui_text(4, y, NZK_TEXT, "%s %d Hz %d ch  out:%s", in->format[0] ? in->format : in->acodec, in->rate, in->channels, in->sink), y += INFO_LH;
	if (in->has_video) {
		nzui_text(4, y, NZK_TEXT, "shown %.0f/s decoded %.0f/s", fps_out, fps_dec), y += INFO_LH;
		nzui_text(4, y, in->dropped ? NZK_HI : NZK_TEXT, "skipped: late %lu, screen %lu", in->dropped_late, in->dropped_disp), y += INFO_LH;
		nzui_text(4, y, NZK_TEXT, "decoding: %s", in->hw ? "GPU (and scaling)" : lv[in->level > 4 ? 4 : in->level]), y += INFO_LH;
		nzui_text(4, y, NZK_TEXT, "draw %.1f/%.1f ms  loop %.0f ms", pres_avg, pres_max, gap_show), y += INFO_LH;
	}
	nzui_text(4, y, NZK_TEXT, "buffer %.1f s  screen:%s", in->buffered, plat_output());
}

/* ---------------- Now Playing: sound without a picture ---------------- */
#define COVER 112                            /* cover art, square */
static char np_pos[16];                      /* position in the queue, for the title bar ("3/12") */

/* The cover art of a file on the Cardputer, in this order: an image with the file's own name
 * ("Song.mp3" -> "Song.jpg", "Song.png"), the picture inside the file, an image of the
 * folder ("cover", "folder", "front", "album" .jpg/.jpeg/.png, any case).  1 if found. */
static int find_cover(const char *url, uint16_t *out)
{
	static const char *const ext[] = { "jpg", "jpeg", "png" };
	static const char *const names[] = { "cover", "folder", "front", "album" };
	char path[1024], dir[1024], base[512], *h, *sl, *dot; DIR *d; struct dirent *e; int ok = 0;
	if (is_url(url)) return pl_cover(out, COVER);
	snprintf(path, sizeof(path), "%s", url);
	if ((h = strstr(path, "#nzsong="))) *h = 0;    /* a song of a file with several */
	sl = strrchr(path, '/');
	snprintf(dir, sizeof(dir), "%.*s", sl ? (int)(sl - path) : 1, sl ? path : ".");
	if (sl == path) snprintf(dir, sizeof(dir), "/");
	snprintf(base, sizeof(base), "%s", sl ? sl + 1 : path);
	if ((dot = strrchr(base, '.'))) *dot = 0;
	/* the folder's names, compared without regard to case */
	char same[1024] = "", folder[1024] = ""; int folder_rank = 99;
	if ((d = opendir(dir))) {
		while ((e = readdir(d))) {
			char nm[512], *x; int ei = -1;
			snprintf(nm, sizeof(nm), "%s", e->d_name);
			if (!(x = strrchr(nm, '.'))) continue;
			for (int k = 0; k < 3; k++) if (!strcasecmp(x + 1, ext[k])) ei = k;
			if (ei < 0) continue;
			*x = 0;
			if (!strcasecmp(nm, base) && !same[0]) snprintf(same, sizeof(same), "%s/%s", dir, e->d_name);
			for (int k = 0; k < 4; k++) if (!strcasecmp(nm, names[k]) && k < folder_rank) { folder_rank = k; snprintf(folder, sizeof(folder), "%s/%s", dir, e->d_name); }
		}
		closedir(d);
	}
	if (same[0] && (ok = pl_image_file(same, out, COVER))) return ok;
	if ((ok = pl_cover(out, COVER))) return ok;
	if (folder[0]) ok = pl_image_file(folder, out, COVER);
	return ok;
}

static void np_format(char *b, size_t n, const struct pl_info *in)
{
	char codec[24]; int i;
	for (i = 0; in->acodec[i] && i < 23; i++) codec[i] = (char)(in->acodec[i] >= 'a' && in->acodec[i] <= 'z' ? in->acodec[i] - 32 : in->acodec[i]);
	codec[i] = 0;
	if (in->format[0]) snprintf(b, n, "%s", in->format);   /* computed music */
	else if (in->rate > 0) snprintf(b, n, "%s  %.1f kHz  %s", codec, in->rate / 1000.0, in->channels == 1 ? "mono" : in->channels == 2 ? "stereo" : "surround");
	else snprintf(b, n, "%s", codec);
}

static void np_titles(int x, int y, int cols, const char *title, const struct pl_meta *m, const char *tr, const char *fmt, int *y_out)
{
	const int lh = nzui_ch + 4;
	nzk_text_scroll(x, y, NZK_HI, cols, title, 1); y += lh + 2;
	if (m->artist[0]) { nzk_text_scroll(x, y, NZK_TEXT, cols, m->artist, 0); y += lh; }
	if (m->album[0]) { nzk_text_scroll(x, y, NZK_TEXT2, cols, m->album, 0); y += lh; }
	if (m->date[0]) { nzk_text(x, y, NZK_MUTED, cols, m->date); y += lh; }
	y += 4;
	if (tr[0]) { nzk_text(x, y, NZK_MUTED, cols, tr); y += lh; }
	nzk_text(x, y, NZK_MUTED, cols, fmt); y += lh;
	*y_out = y;
}

/* view: VIZ_COVER (the cover art and the titles beside it, or the titles alone if there is no
 * art; the small visualizer of Options under them), or a visualizer under two lines of titles */
/* what the screen shows for view: the voice and pattern views only for music that has them
 * (else the cover); for VIZ_COVER, the small visualizer of Options in it */
static int np_view(int view) { return (view == VIZ_VOICES || view == VIZ_PATTERN) && !viz_available(view) ? VIZ_COVER : view; }
static int np_mini(void)
{
	int k = cfg.mini_viz;
	return (k == VIZ_VOICES || k == VIZ_PATTERN) && !viz_available(k) ? VIZ_SPECTRUM : k;
}
/* the voices the digit keys reach are on the screen: the voice or pattern view, or the small
 * voice meters of the cover view */
static int np_voice_keys(int view)
{
	int v = np_view(view);
	if (v == VIZ_COVER) v = cfg.mini_viz ? np_mini() : VIZ_COVER;
	return v == VIZ_VOICES || v == VIZ_PATTERN;
}

static void draw_now_playing(const char *name, const struct pl_meta *m, const struct pl_info *in, const uint16_t *cover, int have_cover, int view)
{
	const char *title = m->title[0] ? m->title : name; char fmt[64], tr[64] = "", aa[520];
	const int lh = nzui_ch + 4, y_end = nzui_h - OSD_H;        /* the bar at the bottom starts there */
	nzui_clear(NZK_BG);
	nzk_title("Now Playing", np_pos[0] ? np_pos : NULL);
	np_format(fmt, sizeof(fmt), in);
	if (m->track[0]) {
		int a = atoi(m->track); const char *sl = strchr(m->track, '/');
		if (a > 0 && sl && atoi(sl + 1) > 0) snprintf(tr, sizeof(tr), "Track %d of %d", a, atoi(sl + 1));
		else if (a > 0) snprintf(tr, sizeof(tr), "Track %d", a);
	}
	view = np_view(view);
	if (view == VIZ_COVER && have_cover) {   /* the cover at the left, the titles beside it */
		int x = 6 + COVER + 8, y, top = NZK_TITLE_H + 4, bottom = top + COVER;
		for (int j = 0; j < COVER; j++) memcpy(&nzui_fb[(top + j) * SCR_W + 6], cover + j * COVER, COVER * 2);
		np_titles(x, NZK_TITLE_H + 6, (nzui_w - x - 4) / nzui_cw, title, m, tr, fmt, &y);
		if (cfg.mini_viz && bottom - y >= 16) viz_draw(np_mini(), x, y, nzui_w - x - 4, bottom - y);
	} else if (view == VIZ_COVER) {          /* no art: the titles across the screen */
		int y;
		np_titles(8, NZK_TITLE_H + 8, NZK_COLS - 2, title, m, tr, fmt, &y);
		if (cfg.mini_viz && y_end - 4 - y >= 16) viz_draw(np_mini(), 8, y + 2, nzui_w - 16, y_end - 6 - y);
	} else {                                 /* the titles above, the visualizer below */
		int y = NZK_TITLE_H + 4, vy;
		nzk_text_scroll(4, y, NZK_HI, NZK_COLS - 1, title, 1); y += lh;
		if (m->artist[0] && m->album[0]) snprintf(aa, sizeof(aa), "%s · %s", m->artist, m->album);
		else snprintf(aa, sizeof(aa), "%s", m->artist[0] ? m->artist : m->album[0] ? m->album : fmt);
		nzk_text_scroll(4, y, NZK_TEXT2, NZK_COLS - 1, aa, 0); y += lh + 2;
		vy = y;
		viz_draw(view, 4, vy, nzui_w - 8, y_end - 4 - vy);
	}
}

/* ---------------- the playing session ----------------
 * What plays belongs to the session, not to a screen: the Now Playing screen shows it and
 * takes keys (np_loop), but sound goes on when the user goes back to the lists, and the
 * session moves on through its list from the lists' screens too (bg_poll, the kit's key
 * waiting).  Videos stop when their screen is left. */
static struct sess {
	int on, flags, pos, qfails;              /* pos: for the queue, queue_cur is used */
	struct ilist own;                        /* the list played, when it is not the queue */
	char url[1100], title[512], ua[256], ref[600], song_url[1100];
	int synth, song, track, next_set, resumed, reconnects, played, fails;
	double start, live_since, opened_at, retry_at;
	int have_cover, view; double meta_at; struct pl_meta meta; uint16_t cover[COVER * COVER];
	char msg[200];                           /* why the list stopped, for whoever shows it */
} S;
static int np_active;                        /* the Now Playing screen runs the session itself */

static struct ilist *sess_list(void) { return (S.flags & PF_QUEUE) ? &queue : &S.own; }
static int *sess_pos(void) { return (S.flags & PF_QUEUE) ? &queue_cur : &S.pos; }
static const char *sess_local(void) { return is_url(S.url) || S.synth ? NULL : S.url; }

static int is_sound_name(const char *n)       /* resume: sound files have their own setting */
{
	static const char *const e[] = { "mp3", "mp2", "m4a", "m4b", "aac", "flac", "ogg", "oga", "opus", "wav", "aif", "aiff", "wma", "ac3", "mka", "amr", "ape", "wv" };
	const char *d = strrchr(n, '.');
	for (unsigned i = 0; d && i < sizeof(e) / sizeof(e[0]); i++) if (!strcasecmp(d + 1, e[i])) return 1;
	return 0;
}
static int resume_wanted(const char *path) { return is_sound_name(path) ? cfg.resume_music : cfg.resume; }

static const char *sess_gl_next(void)
{
	struct ilist *l = sess_list(); int p = *sess_pos();
	return cfg.gapless && (S.flags & PF_QUEUE) && p + 1 < l->n && is_media(l->it[p + 1].url) ? l->it[p + 1].url : NULL;
}
static void sess_save_resume(void)
{
	const char *lp = sess_local(); double pos, dur; enum pl_state st;
	if (!lp || !resume_wanted(lp)) return;
	pos = pl_position(); dur = pl_duration(); st = pl_state();
	if (st != PL_OPENING && st != PL_ERROR && dur > 60) resume_set(lp, st == PL_ENDED || pos > dur - 15 || pos < 5 ? 0 : pos - 2);
}
static void sess_stop(void)
{
	if (!S.on) return;
	sess_save_resume();
	pl_close();
	S.on = 0; np_pos[0] = 0;
	plat_allow_idle(1);
	cfg_save();
}

/* the entry at the session's position; cont: the player plays it already (gapless) */
static int sess_open_item(int cont)
{
	struct ilist *l = sess_list(); int p = *sess_pos(); struct item *it; const char *lp;
	if (p < 0 || p >= l->n) { sess_stop(); return -1; }
	it = &l->it[p];
	snprintf(S.url, sizeof(S.url), "%s", it->url); snprintf(S.title, sizeof(S.title), "%s", it->title);
	snprintf(S.ua, sizeof(S.ua), "%s", it->ua ? it->ua : ""); snprintf(S.ref, sizeof(S.ref), "%s", it->ref ? it->ref : "");
	S.synth = synth_kind(S.url) != 0; S.song_url[0] = 0; S.song = 0;
	S.live_since = now_s(); S.opened_at = S.retry_at = 0; S.reconnects = S.played = S.fails = S.resumed = 0;
	S.have_cover = -1; S.meta_at = 0; S.view = cfg.viz; S.next_set = 0; S.start = 0; viz_group = 0;
	if (l->n > 1) snprintf(np_pos, sizeof(np_pos), "%d/%d", p + 1, l->n); else np_pos[0] = 0;
	lp = sess_local();
	if (!cont && lp && resume_wanted(lp)) S.start = resume_get(lp);
	if (!cont) { pl_open(S.url, S.ua[0] ? S.ua : NULL, S.ref[0] ? S.ref : NULL, S.start); S.track = 0; }
	else S.track = pl_track();
	S.resumed = S.start > 1;
	if (!S.synth) { pl_set_next(sess_gl_next()); S.next_set = 1; }
	S.on = 1;
	return 0;
}
static void sess_open_song(int k)                /* another song of a file with several */
{
	const char *h = strstr(S.url, "#nzsong=");
	snprintf(S.song_url, sizeof(S.song_url), "%.*s#nzsong=%d", h ? (int)(h - S.url) : (int)strlen(S.url), S.url, k);
	S.song = k; pl_close(); pl_open(S.song_url, NULL, NULL, 0);
	S.opened_at = 0; S.next_set = 0; S.have_cover = -1; S.view = cfg.viz; viz_group = 0;
}

/* starts playing l from pos (the queue is played in place, other lists are copied) */
static void sess_start(struct ilist *l, int pos, int flags)
{
	sess_stop();
	S.flags = flags | (l->n > 1 ? PF_LIST : 0); S.qfails = 0; S.msg[0] = 0;
	il_clear(&S.own);
	if (!(flags & PF_QUEUE)) for (int i = 0; i < l->n; i++) il_add(&S.own, l->it[i].url, l->it[i].title, l->it[i].ua, l->it[i].ref);
	*sess_pos() = pos;
	sess_open_item(0);
}

/* the session moves on: 1 another entry plays, 0 the list is over (session stopped) */
static int sess_advance(int why)
{
	struct ilist *l = sess_list(); int *p = sess_pos();
	if (why == PLAY_GAPLESS) { const char *lp = sess_local(); if (lp) resume_set(lp, 0); (*p)++; return sess_open_item(1) == 0; }
	if (why == PLAY_FAILED && (!(S.flags & PF_QUEUE) || ++S.qfails >= l->n)) { sess_stop(); return 0; }
	if (why == PLAY_ENDED) S.qfails = 0;
	sess_save_resume();
	pl_close();
	if (why == PLAY_ENDED || why == PLAY_FAILED) {
		if (!(S.flags & PF_QUEUE) || *p + 1 >= l->n) { sess_stop(); return 0; }
		(*p)++;
	} else if (l->n > 0) *p = why == PLAY_NEXT ? (*p + 1) % l->n : (*p + l->n - 1) % l->n;
	return sess_open_item(0) == 0;
}

/* One look at the player: gapless change-overs, the next song of a file, reconnecting live
 * streams, the end of an entry.  1 another entry or song began, 0 nothing, -1 the session
 * stopped (S.msg says why, if an error). */
static int sess_step(enum pl_state st, const struct pl_info *in, double t)
{
	const char *lp = sess_local();
	if (!S.on) return -1;
	if (!S.next_set && st != PL_OPENING && st != PL_ERROR) { pl_set_next(in->songs <= 1 || in->song >= in->songs ? sess_gl_next() : NULL); S.next_set = 1; }
	if (pl_track() != S.track) return sess_advance(PLAY_GAPLESS) ? 1 : -1;
	if (st == PL_PLAYING) { if (!S.opened_at) S.opened_at = t; if (t - S.opened_at > 20) { S.played = 1; S.fails = 0; } }
	if ((st == PL_ERROR || st == PL_ENDED) && !S.retry_at) {
		int live = st == PL_ERROR ? is_url(S.url) : in->live && in->net;
		if (live && cfg.reconnect && S.fails < (S.played ? 5 : 1)) { S.fails++; S.retry_at = t + 1.5; return 0; }
		if (st == PL_ERROR) {
			snprintf(S.msg, sizeof(S.msg), "%s", pl_error());
			fprintf(stderr, "nz-player: %s: %s%s\n", S.title, S.msg, (S.flags & PF_QUEUE) ? "; the queue moves on" : "");
			if (S.flags & PF_QUEUE) { int r = sess_advance(PLAY_FAILED); if (r) S.msg[0] = 0; return r ? 1 : -1; }
			sess_stop(); return -1;
		}
		if (in->songs > 1 && in->song < in->songs) { sess_open_song(in->song + 1); return 1; }   /* the next song of the file */
		if (lp) resume_set(lp, 0);
		return sess_advance(PLAY_ENDED) ? 1 : -1;
	}
	if (S.retry_at && t >= S.retry_at) {
		S.retry_at = 0; S.opened_at = 0; S.reconnects++;
		pl_close(); pl_open(S.url, S.ua[0] ? S.ua : NULL, S.ref[0] ? S.ref : NULL, 0);
		return 0;
	}
	/* a live stream played from the queue gives way after the time set in Options */
	if ((S.flags & PF_QUEUE) && cfg.move_on_min && st == PL_PLAYING && pl_duration() <= 0 && t - S.live_since >= cfg.move_on_min * 60.0)
		return sess_advance(PLAY_ENDED) ? 1 : -1;
	return 0;
}

/* in the lists: the session goes on (the kit's key waiting comes here) */
static char note[120]; static double note_until;
#define NOTE(...) do { snprintf(note, sizeof(note), __VA_ARGS__); note_until = now_s() + 2.5; } while (0)
static int bg_poll(struct nzui_event *ev, int timeout_ms)
{
	if (S.on && !np_active) {
		struct pl_info in; enum pl_state st = pl_state();
		pl_info(&in);
		if (sess_step(st, &in, now_s()) < 0 && S.msg[0]) { NOTE("Cannot play: %s", S.msg); S.msg[0] = 0; }
		else if (S.on && in.has_video && st == PL_PLAYING) { pl_pause(1); NOTE("A video is next: N shows it"); }   /* not without its screen */
		if (timeout_ms < 0 || timeout_ms > 250) timeout_ms = 250;
	}
	return plat_poll(ev, timeout_ms);
}

/* ---------------- the Now Playing screen (and the screen of a video) ---------------- */
enum { NP_BACK, NP_STOP, NP_QUIT, NP_PLAYLIST };
static int np_loop(void)
{
	static uint16_t vframe[SCR_W * SCR_H];
	struct nzui_event ev; struct pl_info in; enum pl_state st;
	double osd_until = now_s() + 4, toast_until = 0, last_draw = 0;
	char toast[80] = ""; int result = NP_BACK, shift = 0, muted_vol = -1, osd_pinned = 0, wait = 20, hw_fails_seen = 0; static int lowmem_told;
#define TOAST(...) do { snprintf(toast, sizeof(toast), __VA_ARGS__); toast_until = now_s() + 1.8; } while (0)
	memset(vframe, 0, sizeof(vframe));
	plat_allow_idle(0);
	np_active = 1;
	if (S.on && S.resumed && pl_state() == PL_OPENING) {
		char t[16]; fmt_time(t, sizeof(t), S.start, S.start >= 3600);
		snprintf(toast, sizeof(toast), "Resumed at %s  0:restart", t); toast_until = now_s() + 4;
	}
	for (;;) {
		int changed, r, ev_step; double t, pos, dur;
		if (!S.on) { result = NP_STOP; break; }
		st = pl_state();
		changed = pl_refresh(vframe, &wait);
		t = now_s();
		pl_info(&in);
		if (in.hw_fails > hw_fails_seen) { TOAST("GPU decoder failed: software"); toast_until = now_s() + 5.0; }
		if (in.hw_lowmem && !lowmem_told) { TOAST("Need %dMB VRAM for HW decode: Using SW", HW_MIN_GPU_MB);   /* 38 characters: the most one line holds */ toast_until = now_s() + 6.0; lowmem_told = 1; }   /* once per start of the player */
		hw_fails_seen = in.hw_fails;
		ev_step = sess_step(st, &in, t);
		if (ev_step < 0) {                   /* the list is over, or an entry could not be played */
			if (S.msg[0]) { char m[200]; snprintf(m, sizeof(m), "%s", S.msg); S.msg[0] = 0; if (nzk_message("Cannot play", S.title, m) < 0) { result = NP_QUIT; break; } }
			result = NP_STOP; break;
		}
		if (ev_step > 0) { osd_until = t + 4; memset(vframe, 0, sizeof(vframe)); last_draw = 0; continue; }

		pos = pl_position(); dur = pl_duration();
		int np = !in.has_video && in.has_audio && st != PL_OPENING && st != PL_ERROR;   /* Now Playing */
		if (np && (S.have_cover < 0 || (in.live && t - S.meta_at > 5))) {
			if (S.have_cover < 0) S.have_cover = find_cover(S.song_url[0] ? S.song_url : S.url, S.cover);
			pl_meta(&S.meta); S.meta_at = t;
		}
		int moving = np && st == PL_PLAYING && (S.view != VIZ_COVER || cfg.mini_viz);
		if (plat_screen_off()) last_draw = t;    /* nothing to draw */
		else if (changed || t - last_draw > 0.2 || pl_sub_due() || (moving && t - last_draw > 0.033)) {
			int bar = osd_pinned || t < osd_until || st != PL_PLAYING || !in.has_video;
			memcpy(nzui_fb, vframe, sizeof(vframe));
			pl_sub_draw(nzui_fb, bar && in.has_video ? OSD_H : 0);   /* above the bar while it is shown */
			if (np) draw_now_playing(S.title, &S.meta, &in, S.cover, S.have_cover > 0, S.view);
			if (S.retry_at) draw_box(S.played ? "Stream stopped" : "No answer yet", S.played ? "Reconnecting..." : "Trying once more...");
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
			if (bar) draw_osd(S.title, S.retry_at ? PL_BUFFERING : st, &in, pos, dur, S.live_since, S.reconnects);
			plat_present();
			last_draw = t;
		}

		plat_allow_idle(st == PL_PAUSED || (cfg.screen_off_play && st == PL_PLAYING && in.has_audio && !in.has_video));
		r = plat_poll(&ev, wait < 1 ? 1 : wait > 100 ? 100 : wait);
		if (r < 0) { result = NP_QUIT; break; }
		if (r == 1 && (ev.key == KEY_LEFTSHIFT || ev.key == KEY_RIGHTSHIFT)) { shift = ev.value != 0; continue; }
		if (r != 1 || !ev.value) continue;
		osd_until = now_s() + 3; last_draw = 0;
		int sound_only = !in.has_video && st != PL_OPENING && st != PL_ERROR && !(S.flags & PF_SINGLE);
		switch (ev.key) {
		case KEY_ESC: case KEY_Q:            /* back to the lists; music goes on, a video stops */
			if (ev.value == 1) { result = sound_only ? NP_BACK : NP_STOP; goto leave; }
			break;
		case KEY_BACKSPACE: if (ev.value == 1) { result = NP_STOP; goto leave; } break;   /* stop */
		case KEY_TAB: if (ev.value == 1 && sound_only) { result = NP_PLAYLIST; goto leave; } break;
		case KEY_SPACE: if (ev.value == 1 && st != PL_OPENING) pl_pause(!pl_paused()); break;
		case KEY_LEFT: case KEY_Z: case KEY_RIGHT: case KEY_C:
			if ((S.flags & PF_LIST) && is_url(S.url) && (dur <= 0 || st == PL_OPENING || st == PL_ERROR)) {   /* live (or not open yet): change channel */
				if (ev.value == 1) sess_advance(ev.key == KEY_LEFT || ev.key == KEY_Z ? PLAY_PREV : PLAY_NEXT);
				break;
			}
			if (pl_seek_rel((ev.key == KEY_LEFT || ev.key == KEY_Z) ? -cfg.seek_s : cfg.seek_s) < 0 && st != PL_OPENING) TOAST("Live: cannot seek");
			break;
		case KEY_UP: case KEY_F: case KEY_DOWN: case KEY_X:
			cfg.volume += (ev.key == KEY_UP || ev.key == KEY_F) ? 5 : -5;
			if (cfg.volume > 100) cfg.volume = 100;
			if (cfg.volume < 0) cfg.volume = 0;
			muted_vol = -1; TOAST("Volume %d%%", cfg.volume);
			break;
		case KEY_V:                          /* Now Playing: cover (or titles), spectrum, oscilloscope, VU meters */
			if (ev.value == 1 && !in.has_video && in.has_audio) {   /* the voice and pattern views where the music has them */
				int v = np_view(S.view);
				do v = (v + 1) % VIZ_COUNT; while (np_view(v) != v);
				S.view = v;
				TOAST("%s", S.view == VIZ_COVER && S.have_cover <= 0 ? "Titles" : viz_names[S.view]);
			}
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
		case KEY_N:                          /* a file with several songs: its next song first */
			if (ev.value != 1) break;
			if (in.songs > 1 && in.song < in.songs) { sess_open_song(in.song + 1); TOAST("Song %d of %d", S.song, in.songs); }
			else if (sess_list()->n > 1) sess_advance(PLAY_NEXT);
			else pl_seek_abs(0);
			break;
		case KEY_P:
			if (ev.value != 1) break;
			if (in.songs > 1 && in.song > 1) { sess_open_song(in.song - 1); TOAST("Song %d of %d", S.song, in.songs); }
			else if (sess_list()->n > 1) sess_advance(PLAY_PREV);
			else pl_seek_abs(0);
			break;
		case KEY_ENTER: if (ev.value == 1) { osd_pinned = !osd_pinned; if (!osd_pinned) osd_until = 0; } break;
		case KEY_O:
			if (ev.value == 1) {             /* a video waits; music goes on (and on to the next entry) */
				int was = pl_paused(), video = in.has_video;
				if (video) pl_pause(1);
				np_active = 0;
				r = options_screen();
				np_active = 1;
				if (r < 0) { result = NP_QUIT; goto leave; }
				if (video) pl_pause(was);
			}
			break;
		case KEY_0: if (ev.value == 1 && (S.resumed || in.seekable)) { pl_seek_abs(0); S.resumed = 0; } break;
		case KEY_G:                          /* more than nine voices: the next nine for the digit keys */
			if (ev.value == 1 && np_voice_keys(S.view)) {
				struct synth_voices vv; int groups;
				pl_voices(&vv); groups = (vv.n + VIZ_GROUP - 1) / VIZ_GROUP;
				if (groups > 1) {
					viz_group = (viz_group + 1) % groups;
					TOAST("Keys 1-9: voices %d-%d", viz_group * VIZ_GROUP + 1, vv.n < (viz_group + 1) * VIZ_GROUP ? vv.n : (viz_group + 1) * VIZ_GROUP);
				}
			}
			break;
		default:
			if (ev.value != 1 || ev.key < KEY_1 || ev.key > KEY_9) break;
			if (np_voice_keys(S.view)) {     /* voices on the screen: a digit mutes one, Shift+digit plays it alone */
				struct synth_voices vv; int k = viz_group * VIZ_GROUP + ev.key - KEY_1;
				pl_voices(&vv);
				if (k < vv.n) {
					uint64_t all = vv.n >= 64 ? ~0ULL : (1ULL << vv.n) - 1, b = 1ULL << k, mm;
					if (shift) {
						mm = vv.mute == (all & ~b) ? 0 : all & ~b;
						if (mm) TOAST("Solo: %s", vv.name[k]); else TOAST("All voices on");
					} else {
						mm = vv.mute ^ b;
						TOAST("%s: %s", vv.name[k], mm & b ? "muted" : "on");
					}
					pl_voice_mute(mm);
				}
			} else if (dur > 0) pl_seek_abs(dur * (ev.key - KEY_1 + 1) / 10.0);
			break;
		}
	}
leave:
	np_active = 0;
	if (result != NP_BACK && result != NP_PLAYLIST) sess_stop();
	cfg_save();
	plat_allow_idle(1);
	return result;
#undef TOAST
}

/* ---------------- playing a list ---------------- */
/* Plays l from *pos on the Now Playing screen.  N / P (and Z / C on a live stream) move
 * through the list.  From the queue (PF_QUEUE) the next entry follows when one ends or cannot
 * be played; otherwise the end of an entry ends the list.  Music goes on when the screen is
 * left with Esc (or Tab, to the Playlist).  Returns -1 if the program should leave. */
static int play_list(struct ilist *l, int *pos, int flags)
{
	int r;
	sess_start(l, *pos, flags);
	r = np_loop();
	if (S.on) *pos = *sess_pos();
	if (r == NP_PLAYLIST) { tab = T_PLAYLIST; if (queue_cur >= 0 && queue_cur < queue.n) ql.sel = queue_cur; }
	return r == NP_QUIT ? -1 : 0;
}
static int play_one(const char *url, const char *title, int flags)
{
	struct ilist il = {0}; int pos = 0, r = 0;
	if (!il_add(&il, url, title, NULL, NULL)) r = play_list(&il, &pos, flags);
	il_clear(&il);
	return r;
}
/* back to the Now Playing screen of what plays */
static int np_enter(void)
{
	int r;
	if (!S.on) return 0;
	r = np_loop();
	if (r == NP_PLAYLIST) { tab = T_PLAYLIST; if (queue_cur >= 0 && queue_cur < queue.n) ql.sel = queue_cur; }
	return r == NP_QUIT ? -1 : 0;
}

/* a short note in place of the path line ("3 added to the queue") */
static void sub_or_note(int y, const char *s, int keep_end)
{
	if (now_s() < note_until) nzk_text(4, y, NZK_HI, NZK_COLS - 1, note);
	else nzk_subline_at(y, s, keep_end);
}
static int wait_ms(void)
{
	int t = nzk_timeout(); double left = note_until - now_s();
	if (left > 0 && left * 1000 + 30 < t) t = (int)(left * 1000) + 30;
	return t;
}
static void note_added(int n)
{
	if (n > 0) NOTE("%d added to the queue (%d in all)", n, queue.n);
	else NOTE("Nothing to add");
	queue_save();
}

/* ---------------- the entries of an .m3u ---------------- */
static int list_view(const char *path)
{
	struct m3u m; struct nzui_event ev; int r, *view, nview = 0, group = -1 /* -1 group list, -2 all, >=0 one group */;
	struct nzk_list gl = {0}, cl = {0}; const int rows = NZK_ROWS;
	const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
	r = m3u_load(path, &m);
	if (r == 1) return play_one(path, base, 0);   /* one HLS stream */
	if (r < 0 || !m.n) { m3u_free(&m); return nzk_message("List", base, r < 0 ? "The file cannot be read." : "Nothing to play in this file.") < 0 ? -1 : 0; }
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
		nzk_begin(); nzk_title("List", NULL);
		if (in_groups) snprintf(hdr, sizeof(hdr), "%s: %d groups, %d entries", base, m.ngroups, m.n);
		else if (m.ngroups < 2) snprintf(hdr, sizeof(hdr), "%s: %d entries", base, l->n);
		else snprintf(hdr, sizeof(hdr), "%s (%d)", group == -2 ? "All entries" : m.groups[group], l->n);
		sub_or_note(NZK_SUB_Y, hdr, 0);
		for (int i = 0; i < rows && l->top + i < l->n; i++) {
			int k = l->top + i, y = NZK_LIST_Y + i * NZK_ROW_H, s = k == l->sel; char num[16];
			if (in_groups) nzk_row(0, y, nzui_w, s, NZK_LINK, "/", k == 0 ? "All entries" : m.groups[k - 1], NULL);
			else { snprintf(num, sizeof(num), "%d", k + 1); nzk_row(0, y, nzui_w, s, NZK_TEXT, NULL, m.c[view[k]].name, num); }
		}
		nzk_scrollbar(nzui_w - 2, NZK_LIST_Y - 1, rows * NZK_ROW_H, l->top, l->n, rows);
		nzk_footer(in_groups ? "↵:open  ␣:add to queue  ⎋:back" : "↵:play  ␣:add to queue  ⎋:back");
		nzk_end();
		if ((r = nzk_wait(&ev, wait_ms())) < 0) goto quit;
		if (r != 1 || !ev.value) continue;
		if (nzk_nav(ev.key)) { nzk_list_move(l, nzk_nav(ev.key), rows); continue; }
		if (ev.value != 1) continue;
		if (ev.key == KEY_ENTER && l->n) {
			if (in_groups) { group = gl.sel == 0 ? -2 : gl.sel - 1; cl.sel = cl.top = 0; }
			else {                               /* N / P (Z / C on live streams) move through the entries shown */
				struct ilist il = {0}; int pos = cl.sel;
				for (int i = 0; i < nview; i++) { struct chan *c = &m.c[view[i]]; if (il_add(&il, c->url, c->name, c->ua, c->ref)) break; }
				r = il.n == nview ? play_list(&il, &pos, 0) : 0;
				il_clear(&il);
				if (r < 0) goto quit;
				cl.sel = pos;
			}
		} else if (ev.key == KEY_SPACE && l->n) {
			int n = 0;
			if (in_groups) n = il_add_m3u(&queue, path, gl.sel ? m.groups[gl.sel - 1] : NULL);
			else { struct chan *c = &m.c[view[cl.sel]]; n = !il_add(&queue, c->url, c->name, c->ua, c->ref); }
			note_added(n);
		} else if (ev.key == KEY_ESC || ev.key == KEY_BACKSPACE) {
			if (!in_groups && m.ngroups >= 2) group = -1;
			else break;
		} else if (ev.key == KEY_O) { if (options_screen() < 0) goto quit; }
		else if (ev.key == KEY_H) { if (help_screen() < 0) goto quit; }
	}
	free(view); m3u_free(&m);
	return 0;
quit:
	free(view); m3u_free(&m);
	return -1;
}

/* ---------------- the tabs Browse and Stream ---------------- */
struct ent { char *name; int dir; long long size; };
static struct browser { char dir[512]; struct ent *e; struct nzk_list l; } br[2];   /* l.n: entries */
static int ent_cmp(const void *a, const void *b)
{
	const struct ent *x = a, *y = b;
	if (x->dir != y->dir) return y->dir - x->dir;
	return strcasecmp(x->name, y->name);
}
static void br_free(struct browser *b) { for (int i = 0; i < b->l.n; i++) free(b->e[i].name); free(b->e); b->e = NULL; b->l.n = 0; }

/* Browse: folders, playable files and lists.  Stream: the lists in its folder, nothing else. */
static void br_scan(struct browser *b, int t, const char *select)
{
	DIR *d; struct dirent *de; int alloc = 0;
	br_free(b);
	if (!(d = opendir(b->dir)) && t == T_BROWSE) { snprintf(b->dir, sizeof(b->dir), "/"); d = opendir(b->dir); }
	while (d && (de = readdir(d))) {
		char p[1024]; struct stat st; struct ent e;
		if (de->d_name[0] == '.') continue;
		snprintf(p, sizeof(p), "%s/%s", b->dir, de->d_name);
		if (stat(p, &st)) continue;
		e.dir = S_ISDIR(st.st_mode); e.size = st.st_size;
		if (e.dir ? t != T_BROWSE : !S_ISREG(st.st_mode) || !(is_list(de->d_name) || (t == T_BROWSE && is_media(de->d_name)))) continue;
		if (b->l.n == alloc) { struct ent *ne = realloc(b->e, (size_t)(alloc = alloc ? alloc * 2 : 64) * sizeof(*ne)); if (!ne) break; b->e = ne; }
		if (!(e.name = strdup(de->d_name))) break;
		b->e[b->l.n++] = e;
	}
	if (d) closedir(d);
	if (b->l.n) qsort(b->e, (size_t)b->l.n, sizeof(b->e[0]), ent_cmp);
	b->l.sel = b->l.top = 0;
	for (int i = 0; select && i < b->l.n; i++) if (!strcmp(b->e[i].name, select)) b->l.sel = i;
}

static void br_up(struct browser *b)
{
	char was[256]; char *s = strrchr(b->dir, '/');
	if (!s || !strcmp(b->dir, "/")) return;
	snprintf(was, sizeof(was), "%s", s + 1);
	if (s == b->dir) s[1] = 0; else *s = 0;
	br_scan(b, T_BROWSE, was);
}
static void br_path(const struct browser *b, int i, char *p, size_t n) { snprintf(p, n, "%s%s%s", b->dir, strcmp(b->dir, "/") ? "/" : "", b->e[i].name); }

static void fmt_size(char *o, size_t n, long long s)
{
	if (s >= 1LL << 30) snprintf(o, n, "%.1fG", s / (double)(1LL << 30));
	else if (s >= 1 << 20) snprintf(o, n, "%lldM", s >> 20);
	else snprintf(o, n, "%lldK", (s + 1023) >> 10);
}

/* Enter on a list in Browse: view it, play it (it becomes the queue), or add it to the queue */
static int open_list(const char *path)
{
	static const int keys[] = { KEY_ENTER, KEY_P, KEY_A };
	struct ilist il = {0}; char l2[64]; int n, k, pos = 0;
	const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
	{ struct m3u m; int hls = m3u_load(path, &m) == 1; m3u_free(&m); if (hls) return list_view(path); }   /* one HLS stream: it plays */
	n = il_add_m3u(&il, path, NULL);
	if (n < 0 || !il.n) { il_clear(&il); return nzk_message("List", base, n < 0 ? "The file cannot be read." : "Nothing to play in this file.") < 0 ? -1 : 0; }
	snprintf(l2, sizeof(l2), il.n == 1 ? "%d entry" : "%d entries", il.n);
	k = nzk_ask("List", base, l2, "↵:view  P:play  A:queue  ⎋:cancel", keys, 3);
	if (k < 0) { il_clear(&il); return -1; }
	if (k == KEY_ENTER) { il_clear(&il); return list_view(path); }
	if (k == KEY_A) { for (int i = 0; i < il.n; i++) il_add(&queue, il.it[i].url, il.it[i].title, il.it[i].ua, il.it[i].ref); note_added(il.n); }
	if (k == KEY_P) {                        /* the list replaces the queue and plays from its start */
		il_clear(&queue); queue = il; il = (struct ilist){0};
		queue_save(); ql.sel = ql.top = 0;
		if (play_list(&queue, &pos, PF_QUEUE) < 0) return -1;
		ql.sel = queue_cur; tab = T_PLAYLIST;
	}
	il_clear(&il);
	return 0;
}

/* Enter on a file in Browse: it plays; N / P go to the next / previous playable file of the folder */
static int play_in_folder(struct browser *b)
{
	struct ilist il = {0}; int pos = 0, r;
	for (int i = 0; i < b->l.n; i++) {
		char p[1024];
		if (b->e[i].dir || !is_media(b->e[i].name)) continue;
		if (i == b->l.sel) pos = il.n;
		br_path(b, i, p, sizeof(p));
		if (il_add(&il, p, b->e[i].name, NULL, NULL)) break;
	}
	r = play_list(&il, &pos, 0);
	if (pos >= 0 && pos < il.n) for (int i = 0; i < b->l.n; i++) if (!strcmp(b->e[i].name, il.it[pos].title)) b->l.sel = i;
	il_clear(&il);
	return r;
}

static void streams_dir(char *out, size_t n)
{
	const char *e = getenv("NZP_STREAMS_DIR"), *h = getenv("HOME");
	if (e && *e) snprintf(out, n, "%s", e); else snprintf(out, n, "%s/streams", h && *h ? h : "");
}

/* ---------------- drawing the main screen ---------------- */
static void draw_main(void)
{
	char t2[32]; const char *tabs[3] = { "Browse", "Stream", t2 };
	const int y0 = NZK_TAB_LIST_Y, rows = NZK_TAB_ROWS;
	if (queue.n) snprintf(t2, sizeof(t2), "Playlist (%d)", queue.n); else snprintf(t2, sizeof(t2), "Playlist");
	nzk_begin();
	{   /* what plays in the background: N goes back to it */
		char st[24] = "";
		if (S.on) { char tm[16]; fmt_time(tm, sizeof(tm), pl_position(), 0); snprintf(st, sizeof(st), "%s %s", pl_paused() ? "Paused" : "Playing", tm); }
		nzk_title("Media Player", st[0] ? st : NULL);
	}
	nzk_tabrow(tabs, 3, tab);
	if (tab == T_PLAYLIST) {
		char hdr[64]; int any = queue_cur >= 0 && queue_cur < queue.n;
		nzk_list_fit(&ql, rows);
		snprintf(hdr, sizeof(hdr), queue.n == 1 ? "Queue: %d entry" : "Queue: %d entries", queue.n);
		sub_or_note(NZK_TAB_SUB_Y, hdr, 0);
		for (int i = 0; i < rows && ql.top + i < ql.n; i++) {
			int k = ql.top + i; char num[16];
			snprintf(num, sizeof(num), "%d", k + 1);
			nzk_row(0, y0 + i * NZK_ROW_H, nzui_w, k == ql.sel, k == queue_cur ? NZK_LINK : NZK_TEXT, any ? (k == queue_cur ? ">" : " ") : NULL, queue.it[k].title, num);
		}
		if (!queue.n) {
			nzk_text(8, y0 + 2 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "The queue is empty.");
			nzk_text(8, y0 + 4 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "␣ in Browse or Stream adds a file,");
			nzk_text(8, y0 + 5 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "a folder, a list or a stream to it.");
		}
		nzk_scrollbar(nzui_w - 2, y0 - 1, rows * NZK_ROW_H, ql.top, ql.n, rows);
		nzk_footer(queue.n ? "↵:play  D:remove  ⇧F/X:move  S:save" : "⇥:next  O:options  H:keys");
	} else {
		struct browser *b = &br[tab]; const char *foot;
		nzk_list_fit(&b->l, rows);
		sub_or_note(NZK_TAB_SUB_Y, b->dir, 1);   /* the folder; the end of a long path */
		for (int i = 0; i < rows && b->l.top + i < b->l.n; i++) {
			struct ent *e = &b->e[b->l.top + i]; int y = y0 + i * NZK_ROW_H, s = b->l.top + i == b->l.sel; char sz[12] = "";
			if (e->dir) nzk_row(0, y, nzui_w, s, NZK_LINK, "/", e->name, NULL);
			else { fmt_size(sz, sizeof(sz), e->size); nzk_row(0, y, nzui_w, s, NZK_TEXT, NULL, e->name, sz); }
		}
		if (!b->l.n && tab == T_BROWSE) {
			nzk_text(8, y0 + 2 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "Nothing to play in this folder.");
			nzk_text(8, y0 + 4 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "Copy files here, e.g. with scp, or");
			nzk_text(8, y0 + 5 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "press ⌫ for the folder above.");
		} else if (!b->l.n) {
			nzk_text(8, y0 + 2 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "No stream lists (.m3u) here yet.");
			nzk_text(8, y0 + 4 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "Copy lists into this folder, e.g.");
			nzk_text(8, y0 + 5 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "with scp; R reads it again.");
		}
		nzk_scrollbar(nzui_w - 2, y0 - 1, rows * NZK_ROW_H, b->l.top, b->l.n, rows);
		foot = !b->l.n ? "⇥:next  O:options  H:keys" : b->e[b->l.sel].dir || is_list(b->e[b->l.sel].name) ?
			"↵:open  ␣:queue  ⇥:next  O:options" : "↵:play  ␣:queue  ⇥:next  O:options";
		nzk_footer(foot);
	}
	nzk_end();
}

/* ---------------- keys of the tab Playlist ---------------- */
static int playlist_key(int key)
{
	ql.n = queue.n;
	if (!queue.n) return 0;
	if (nzk_shift && (key == KEY_F || key == KEY_UP || key == KEY_X || key == KEY_DOWN)) {   /* move the entry */
		int to = ql.sel + (key == KEY_F || key == KEY_UP ? -1 : 1);
		if (!il_swap(&queue, ql.sel, to)) {
			if (queue_cur == ql.sel) queue_cur = to; else if (queue_cur == to) queue_cur = ql.sel;
			ql.sel = to; queue_save();
		}
		return 0;
	}
	if (nzk_nav(key)) { nzk_list_move(&ql, nzk_nav(key), NZK_TAB_ROWS); return 0; }
	if (key == KEY_ENTER) {
		int pos = ql.sel;
		if (S.on && (S.flags & PF_QUEUE) && ql.sel == queue_cur) { if (np_enter() < 0) return -1; }   /* the entry playing: its screen */
		else if (play_list(&queue, &pos, PF_QUEUE) < 0) return -1;
		if (queue_cur >= 0 && queue_cur < queue.n) ql.sel = queue_cur;
	} else if (key == KEY_D && nzk_shift) {
		int r = nzk_confirm("Playlist", "Remove every entry from the queue?", NULL, "remove all");
		if (r < 0) return -1;
		if (r) { if (S.on && (S.flags & PF_QUEUE)) sess_stop(); il_clear(&queue); queue_cur = -1; ql.sel = ql.top = 0; queue_save(); }
	} else if (key == KEY_D) {
		il_del(&queue, ql.sel);
		/* the entry playing goes on playing; the one after it (now in its place) follows */
		if (queue_cur == ql.sel) queue_cur = S.on && (S.flags & PF_QUEUE) ? ql.sel - 1 : -1;
		else if (queue_cur > ql.sel) queue_cur--;
		queue_save();
	} else if (key == KEY_S) {
		char name[96] = "", dir[600], p[800]; struct stat st; int r; const char *h = getenv("HOME");
		snprintf(dir, sizeof(dir), "%s/playlists", h && *h ? h : "");
		if ((r = nzk_input("Save playlist", "Name (saved in ~/playlists):", name, sizeof(name))) < 0) return -1;
		if (!r || !name[0]) return 0;
		for (char *c = name; *c; c++) if (*c == '/') *c = '-';
		mkdir(dir, 0755);
		snprintf(p, sizeof(p), "%s/%s%s", dir, name, is_list(name) ? "" : ".m3u");
		if (!stat(p, &st) && (r = nzk_confirm("Save playlist", strrchr(p, '/') + 1, "A list of this name exists.", "replace")) <= 0) return r;
		if (il_save_m3u(&queue, p)) NOTE("Cannot save %s", p);
		else NOTE("Saved as ~/playlists/%s", strrchr(p, '/') + 1);
	}
	ql.n = queue.n;
	return 0;
}

int main(int argc, char **argv)
{
	struct nzui_event ev; int r; const char *home = getenv("HOME");
	if (argc > 1 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-V"))) { printf("nz-player %s\n", NZP_VERSION); return 0; }
	cfg_load();
	{   /* a file named "debug" in the settings folder turns on extra lines in the log */
		char p[700];
		cfg_path(p, sizeof(p), "debug");
		if (!access(p, F_OK)) setenv("NZP_DEBUG", "1", 0);
	}
	fprintf(stderr, "nz-player %s\n", NZP_VERSION);
	{
		struct stat st;
		snprintf(br[0].dir, sizeof(br[0].dir), "%s", cfg.dir[0]);
		if (!br[0].dir[0] || stat(br[0].dir, &st) || !S_ISDIR(st.st_mode)) snprintf(br[0].dir, sizeof(br[0].dir), "%s", home && *home ? home : "/");
		if (strlen(br[0].dir) > 1 && br[0].dir[strlen(br[0].dir) - 1] == '/') br[0].dir[strlen(br[0].dir) - 1] = 0;
		streams_dir(br[1].dir, sizeof(br[1].dir));
	}
	if (plat_init()) { fprintf(stderr, "nz-player: no display\n"); return 1; }
	nzk_poll_fn = bg_poll;                   /* music goes on while the lists are shown */
	plat_allow_idle(1);
	if (argc > 1) {                          /* nz-player FILE-or-URL: play it, then leave */
		const char *b = strrchr(argv[1], '/');
		if (is_list(argv[1]) && !is_url(argv[1])) list_view(argv[1]);
		else play_one(argv[1], b && b[1] ? b + 1 : argv[1], PF_SINGLE);
		sess_stop();
		plat_quit();
		return 0;
	}
	queue_load();
	br_scan(&br[0], T_BROWSE, NULL); br_scan(&br[1], T_STREAM, NULL);
	ql.n = queue.n;
	for (;;) {
		struct browser *b = tab == T_PLAYLIST ? NULL : &br[tab];
		ql.n = queue.n;
		draw_main();
		if ((r = nzk_wait(&ev, wait_ms())) < 0) break;
		if (r != 1 || !ev.value) continue;
		if (ev.value == 1 && nzk_leave(ev.key)) break;   /* Q, or Esc twice */
		if (ev.key == KEY_TAB) { if (ev.value == 1) tab = (tab + (nzk_shift ? 2 : 1)) % 3; continue; }
		if (ev.key == KEY_O && ev.value == 1) { if (options_screen() < 0) break; continue; }
		if (ev.key == KEY_N && ev.value == 1 && S.on) { if (np_enter() < 0) break; continue; }   /* back to what plays */
		if (ev.key == KEY_H && ev.value == 1) { if (help_screen() < 0) break; continue; }
		if (!b) {
			if ((nzk_nav(ev.key) || ev.value == 1) && playlist_key(ev.key) < 0) break;
			continue;
		}
		if (nzk_nav(ev.key)) { nzk_list_move(&b->l, nzk_nav(ev.key), NZK_TAB_ROWS); continue; }
		if (ev.value != 1) continue;
		if (ev.key == KEY_BACKSPACE && tab == T_BROWSE) br_up(b);
		else if (ev.key == KEY_R) { char *keep = b->l.n ? strdup(b->e[b->l.sel].name) : NULL; br_scan(b, tab, keep); free(keep); }
		else if ((ev.key == KEY_ENTER || ev.key == KEY_SPACE) && b->l.n) {
			struct ent *e = &b->e[b->l.sel]; char p[1024];
			br_path(b, b->l.sel, p, sizeof(p));
			if (ev.key == KEY_SPACE) note_added(e->dir ? il_add_dir(&queue, p, 0) : is_list(e->name) ? il_add_m3u(&queue, p, NULL) : !il_add(&queue, p, e->name, NULL, NULL));
			else if (e->dir) { snprintf(b->dir, sizeof(b->dir), "%s", p); br_scan(b, tab, NULL); }
			else {
				if (tab == T_BROWSE) snprintf(cfg.dir[0], sizeof(cfg.dir[0]), "%s", b->dir);
				if (is_list(e->name)) r = tab == T_STREAM ? list_view(p) : open_list(p);
				else r = play_in_folder(b);
				if (r < 0) break;
				cfg_save();
			}
		}
	}
	sess_stop();
	cfg_save();
	queue_save();
	plat_quit();
	return 0;
}
