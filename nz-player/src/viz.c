/* SPDX-License-Identifier: GPL-2.0-only
 * nz-player - visualizers of the Now Playing screen: spectrum, oscilloscope, VU meters.
 * They draw into the rectangle x, y, w, h from the sound being heard (pl_viz). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <libavutil/mem.h>
#include <libavutil/tx.h>
#include "nzp.h"

#define FFT_N 2048
#define BARS_MAX 64

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- spectrum: bars on a logarithmic frequency scale, levels in dB ---- */
static void spectrum(const int16_t *s, int rate, int x, int y, int w, int h)
{
	static AVTXContext *tx; static av_tx_fn fn; static float *in, *win; static AVComplexFloat *out;
	static float level[BARS_MAX], peak[BARS_MAX], peak_hold[BARS_MAX];
	const int bw = 6, gap = 2, n = (w + gap) / (bw + gap) > BARS_MAX ? BARS_MAX : (w + gap) / (bw + gap);
	const int x0 = x + (w - (n * (bw + gap) - gap)) / 2;
	if (!tx) {
		float scale = 1.0f;
		if (av_tx_init(&tx, &fn, AV_TX_FLOAT_RDFT, 0, FFT_N, &scale, 0) < 0) return;
		in = av_malloc(FFT_N * sizeof(float)); win = av_malloc(FFT_N * sizeof(float));
		out = av_malloc((FFT_N / 2 + 1) * sizeof(AVComplexFloat));
		if (!in || !win || !out) { av_tx_uninit(&tx); return; }
		for (int i = 0; i < FFT_N; i++) win[i] = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / (FFT_N - 1));
	}
	for (int i = 0; i < FFT_N; i++) in[i] = (s[i * 2] + s[i * 2 + 1]) * (0.5f / 32768.0f) * win[i];
	fn(tx, out, in, sizeof(float));
	{
		const float lo = 40.0f, hi = rate / 2.0f < 16000.0f ? rate / 2.0f : 16000.0f, hz = (float)rate / FFT_N;
		for (int b = 0; b < n; b++) {
			float f0 = lo * powf(hi / lo, (float)b / n), f1 = lo * powf(hi / lo, (float)(b + 1) / n), e = 0, db, v;
			int k0 = (int)(f0 / hz), k1 = (int)(f1 / hz);
			if (k1 <= k0) k1 = k0 + 1;
			for (int k = k0; k < k1 && k <= FFT_N / 2; k++) { float m = out[k].re * out[k].re + out[k].im * out[k].im; if (m > e) e = m; }
			db = 10.0f * log10f(e / ((FFT_N / 4.0f) * (FFT_N / 4.0f)) + 1e-12f);   /* 0 dB: a full-scale sine */
			v = clampf((db + 66.0f) / 66.0f, 0, 1);
			level[b] = v > level[b] - 0.04f ? v : level[b] - 0.04f;  /* rises at once, falls smoothly */
			if (level[b] >= peak[b]) { peak[b] = level[b]; peak_hold[b] = 12; }
			else if (peak_hold[b] > 0) peak_hold[b]--;
			else peak[b] = peak[b] - 0.015f < 0 ? 0 : peak[b] - 0.015f;
		}
	}
	for (int b = 0; b < n; b++) {
		int bx = x0 + b * (bw + gap), bh = (int)(level[b] * h), ph = (int)(peak[b] * h);
		if (bh > 0) nzui_rect(bx, y + h - bh, bw, bh, NZK_LINK);
		if (ph > 1) nzui_rect(bx, y + h - ph, bw, 2, NZK_HI);
	}
}

/* ---- oscilloscope: the wave of the last few milliseconds, held still at a rising zero ---- */
static void scope(const int16_t *s, int nfr, int x, int y, int w, int h)
{
	int start = 0, prev = 0, mid = y + h / 2;
	for (int i = 1; i < nfr - w && i < nfr / 2; i++) {
		int a = s[(i - 1) * 2] + s[(i - 1) * 2 + 1], b = s[i * 2] + s[i * 2 + 1];
		if (a < 0 && b >= 0) { start = i; break; }
	}
	for (int i = x; i < x + w; i += 4) nzui_rect(i, mid, 2, 1, NZK_MUTED);
	for (int i = 0; i < w && start + i < nfr; i++) {
		int v = (s[(start + i) * 2] + s[(start + i) * 2 + 1]) / 2, py = mid - v * (h / 2 - 1) / 32768;
		if (i) {
			int a = prev < py ? prev : py, b = prev < py ? py : prev;
			nzui_rect(x + i, a, 1, b - a + 1, NZK_GREEN);
		}
		prev = py;
	}
}

/* ---- VU meters: level (RMS over 50 ms) and peak of each channel, -48 to 0 dB ---- */
static void vu(const int16_t *s, int rate, int x, int y, int w, int h)
{
	static float lvl[2], pk[2]; static int pk_hold[2];
	static const int marks[] = { -40, -30, -20, -12, -6, -3, 0 };
	int n = rate / 20, lx = x + 2 * nzui_cw, bw = w - 2 * nzui_cw - 2, bh = (h - 3 * nzui_ch) / 2;
	char t[8];
	if (n > 4096) n = 4096;
	if (bh > 16) bh = 16;
	for (int c = 0; c < 2; c++) {
		double sum = 0; float db, v, p = 0; int by = y + c * (bh + nzui_ch + 6);
		for (int i = 4096 - n; i < 4096; i++) { float a = s[i * 2 + c] / 32768.0f; sum += a * a; if (fabsf(a) > p) p = fabsf(a); }
		db = 10.0f * log10f((float)(sum / n) * 2.0f + 1e-12f);   /* a full-scale sine: 0 dB */
		v = clampf((db + 48.0f) / 48.0f, 0, 1);
		lvl[c] = v > lvl[c] ? lvl[c] + (v - lvl[c]) * 0.6f : v > lvl[c] - 0.03f ? v : lvl[c] - 0.03f;
		v = clampf((20.0f * log10f(p + 1e-9f) + 48.0f) / 48.0f, 0, 1);
		if (v >= pk[c]) { pk[c] = v; pk_hold[c] = 25; } else if (pk_hold[c] > 0) pk_hold[c]--; else pk[c] -= 0.01f;
		nzk_text(x, by + (bh - nzui_ch) / 2, NZK_MUTED, 1, c ? "R" : "L");
		nzui_rect(lx, by, bw, bh, NZUI_RGB(30, 30, 30));
		for (int i = 0; i < (int)(lvl[c] * bw); i += 3) {   /* segments: green, yellow from -6 dB, red from -1 dB */
			float d = -48.0f + 48.0f * i / bw;
			nzui_rect(lx + i, by, 2, bh, d >= -1 ? NZK_RED : d >= -6 ? NZK_HI : NZK_GREEN);
		}
		if (pk[c] > 0.01f) nzui_rect(lx + (int)(pk[c] * (bw - 2)), by, 2, bh, NZK_TEXT);
	}
	for (unsigned i = 0; i < sizeof(marks) / sizeof(marks[0]); i++) {   /* the scale under both */
		int mx = lx + (int)((marks[i] + 48.0f) / 48.0f * (bw - 2)), my = y + 2 * (bh + nzui_ch + 6) - 2;
		int l = snprintf(t, sizeof(t), "%d", marks[i]);
		nzui_rect(mx, my - 4, 1, 3, NZK_MUTED);
		if (i % 2 == 0 || marks[i] == 0) nzk_text(mx - (l * nzui_cw) / 2 < lx ? lx : mx - (l * nzui_cw) / 2 > lx + bw - l * nzui_cw ? lx + bw - l * nzui_cw : mx - (l * nzui_cw) / 2, my, NZK_MUTED, l, t);
	}
}

/* ---- voices: a meter for each voice of computed music, from what the chip or tracker
 * says (synth.c); muted voices dimmed.  Rows when they fit, else columns ---- */
int viz_group;                                   /* the digit keys reach voices 9 * viz_group + 0..8 */
static struct synth_voices V;

static float meter(int lv) { return lv <= 0 ? 0 : clampf((20.0f * log10f(lv / 32767.0f) + 40.0f) / 40.0f, 0, 1); }

static void voices(int x, int y, int w, int h)
{
	static float d[SYNTH_VOICES]; static int last_n;
	int n = V.n, g0 = viz_group * VIZ_GROUP;
	if (n != last_n) { memset(d, 0, sizeof(d)); last_n = n; }
	for (int v = 0; v < n; v++) { float m = meter(V.lv[v]); d[v] = m > d[v] - 0.05f ? m : d[v] - 0.05f; }
	if (n * (nzui_ch + 3) <= h) {                /* rows: number, name, meter */
		int rh = h / n > 2 * nzui_ch ? 2 * nzui_ch : h / n, bx = x + 11 * nzui_cw, bw = w - 11 * nzui_cw - 2;
		for (int v = 0; v < n; v++) {
			int ry = y + v * rh + (rh - nzui_ch) / 2, muted = (V.mute >> v) & 1, k = v - g0;
			char num[4]; snprintf(num, sizeof(num), "%d", k + 1);
			if (k >= 0 && k < VIZ_GROUP) nzk_text(x, ry, NZK_MUTED, 1, num);
			nzk_text(x + 2 * nzui_cw, ry, muted ? NZK_MUTED : NZK_TEXT, 8, V.name[v]);
			if (muted) { nzk_text(bx, ry, NZK_MUTED, 5, "muted"); continue; }
			if (!V.levels) continue;
			nzui_rect(bx, ry, bw, nzui_ch, NZUI_RGB(30, 30, 30));
			for (int i = 0; i < (int)(d[v] * bw); i += 3) nzui_rect(bx + i, ry, 2, nzui_ch, i * 40 / bw >= 34 ? NZK_HI : NZK_GREEN);
		}
		return;
	}
	{                                            /* columns, the reachable ones numbered under them */
		int cw = w / n, lab = cw >= nzui_cw, bh = h - (lab ? nzui_ch + 2 : 0), x0;
		if (cw < 2) { n = w / 2; cw = 2; }
		if (cw > 24) cw = 24;
		x0 = x + (w - n * cw) / 2;
		for (int v = 0; v < n; v++) {
			int cx = x0 + v * cw, bwid = cw > 3 ? cw - 2 : cw - 1, muted = (V.mute >> v) & 1, k = v - g0, hh = (int)(d[v] * bh);
			nzui_rect(cx, y, bwid, bh, NZUI_RGB(24, 24, 24));
			if (!muted && V.levels && hh > 0) nzui_rect(cx, y + bh - hh, bwid, hh, NZK_GREEN);
			if (muted) nzui_rect(cx, y + bh - 2, bwid, 2, NZK_MUTED);
			if (lab && k >= 0 && k < VIZ_GROUP) { char num[4]; snprintf(num, sizeof(num), "%d", k + 1); nzk_text(cx + (bwid - nzui_cw) / 2, y + bh + 2, muted ? NZK_MUTED : NZK_TEXT, 1, num); }
		}
	}
}

/* ---- tracker pattern: the rows around the one playing, nine channels at a time (the
 * group the digit keys reach); with five channels or fewer, the instruments too ---- */
static void note_name(int n, char *o)
{
	static const char *const k[12] = { "C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-" };
	if (n >= 1 && n <= 120) snprintf(o, 4, "%s%d", k[(n - 1) % 12], (n - 1) / 12);
	else snprintf(o, 4, "%s", n == 255 ? "===" : n == 254 ? "^^^" : n == 253 ? "~~~" : "...");
}

static void pattern(int x, int y, int w, int h)
{
	static uint8_t cells[64 * VIZ_GROUP * 2];
	int c0 = viz_group * VIZ_GROUP, nc = V.n - c0 > VIZ_GROUP ? VIZ_GROUP : V.n - c0, ins = V.n <= 5;
	int cellw = (ins ? 7 : 4) * nzui_cw, lines = h / nzui_ch - 1, mid, r0, ly;
	if (nc <= 0 || V.pattern < 0) { nzk_text(x, y, NZK_MUTED, 20, "No pattern yet"); return; }
	if (lines > 64) lines = 64;
	if (lines < 3) lines = 3;
	mid = lines / 2; r0 = V.row - mid;
	pl_pattern(V.pattern, r0, lines, c0, nc, cells);
	{                                            /* channel numbers; the digit for each */
		char t[24];
		snprintf(t, sizeof(t), "%02X", V.pattern & 0xFF);
		nzk_text(x, y, NZK_MUTED, 2, t);
		for (int c = 0; c < nc; c++) {
			int muted = (V.mute >> (c0 + c)) & 1, on = !muted && V.levels && meter(V.lv[c0 + c]) > 0.3f;
			snprintf(t, sizeof(t), "%d", c + 1);
			nzk_text(x + 3 * nzui_cw + c * cellw + nzui_cw, y, muted ? NZK_MUTED : on ? NZK_HI : NZK_TEXT, 1, t);
		}
	}
	ly = y + nzui_ch + 1;
	nzui_rect(x, ly + mid * nzui_ch - 1, w, nzui_ch + 1, NZUI_RGB(40, 40, 72));   /* the row playing */
	for (int r = 0; r < lines; r++) {
		int row = r0 + r, yy = ly + r * nzui_ch; char t[8];
		if (row < 0 || row >= V.rows) continue;
		snprintf(t, sizeof(t), "%02X", row & 0xFF);
		nzk_text(x, yy, row % 4 ? NZK_MUTED : NZK_TEXT, 2, t);
		for (int c = 0; c < nc; c++) {
			uint8_t *e = cells + (r * nc + c) * 2; int muted = (V.mute >> (c0 + c)) & 1, cx = x + 3 * nzui_cw + c * cellw;
			note_name(e[0], t);
			nzk_text(cx, yy, muted || !e[0] ? NZK_MUTED : r == mid ? NZK_HI : NZK_TEXT, 3, t);
			if (ins) {
				if (e[1]) snprintf(t, sizeof(t), "%02X", e[1]); else snprintf(t, sizeof(t), "..");
				nzk_text(cx + 4 * nzui_cw, yy, muted || !e[1] ? NZK_MUTED : NZK_LINK, 2, t);
			}
		}
	}
}

int viz_available(int kind)
{
	if (kind != VIZ_VOICES && kind != VIZ_PATTERN) return 1;
	pl_voices(&V);
	return kind == VIZ_VOICES ? V.n > 0 : V.patterns;
}

const char *const viz_names[VIZ_COUNT] = { "Cover", "Spectrum", "Oscilloscope", "VU meters", "Voices", "Pattern" };   /* "Cover" also: the titles alone */

void viz_draw(int kind, int x, int y, int w, int h)
{
	static int16_t s[4096 * 2];
	int rate;
	if (kind == VIZ_VOICES || kind == VIZ_PATTERN) {
		pl_voices(&V);
		if (V.n > 0 && viz_group * VIZ_GROUP >= V.n) viz_group = 0;
		if (kind == VIZ_VOICES && V.n > 0) { voices(x, y, w, h); return; }
		if (kind == VIZ_PATTERN && V.patterns) { pattern(x, y, w, h); return; }
		kind = VIZ_SPECTRUM;                     /* nothing of that kind here */
	}
	rate = pl_viz(s, 4096);
	if (!rate) rate = 44100;
	if (kind == VIZ_SPECTRUM) spectrum(s + (4096 - FFT_N) * 2, rate, x, y, w, h);
	else if (kind == VIZ_SCOPE) scope(s + (4096 - 1024) * 2, 1024, x, y, w, h);
	else if (kind == VIZ_VU) vu(s, rate, x, y, w, h);
}
