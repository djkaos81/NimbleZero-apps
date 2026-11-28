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

const char *const viz_names[VIZ_COUNT] = { "Cover", "Spectrum", "Oscilloscope", "VU meters" };   /* "Cover" also: the titles alone */

void viz_draw(int kind, int x, int y, int w, int h)
{
	static int16_t s[4096 * 2];
	int rate = pl_viz(s, 4096);
	if (!rate) rate = 44100;
	if (kind == VIZ_SPECTRUM) spectrum(s + (4096 - FFT_N) * 2, rate, x, y, w, h);
	else if (kind == VIZ_SCOPE) scope(s + (4096 - 1024) * 2, 1024, x, y, w, h);
	else if (kind == VIZ_VU) vu(s, rate, x, y, w, h);
}
