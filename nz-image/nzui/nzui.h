/* SPDX-License-Identifier: MIT
 *
 * nzui.h - tiny single-header UI layer for the Cardputer Zero (320x170 RGB565).
 *
 * One API, two backends:
 *   device (default)  Linux fbdev + evdev: the standard kernel interfaces, nothing
 *                     Cardputer-specific.  Works on any fbdev device.
 *   simulator         -DNZUI_SDL: an SDL2 window on a desktop PC (scaled 3x), or
 *                     headless with SDL_VIDEODRIVER=dummy.
 *
 * Usage: in exactly one .c file  #define NZUI_IMPLEMENTATION  before including.
 * Key codes are Linux input event codes (<linux/input-event-codes.h>) on both backends.
 *
 * Text is UTF-8.  Every character takes one or more cells of a fixed grid; the cell size
 * comes from the system font (nzui_cw x nzui_ch pixels; 8x8 today, so 40 columns), never
 * assume it.  The font file /usr/share/nz/fonts/nz-8.nzf (fonts/make-nz-font.py of the SDK) has
 * Latin, Greek, Cyrillic and symbols (NimbleZero Sans 8, our key symbols) and Chinese,
 * Japanese and Korean (Fusion Pixel 8px).  The form of the CJK characters follows the
 * setting in /data/etc/nz/east-asian-text (ja, zh-hans, zh-hant or ko; default ja); a
 * text that contains kana always uses the Japanese form.  Without the font file only
 * ASCII is drawn (built in), other characters as '?'.
 *
 * Environment:
 *   NZUI_FONT=file.nzf              another font file
 *   NZUI_CJK=ja|zh-hans|zh-hant|ko  overrides the setting
 * Simulator-only environment variables (for automated tests):
 *   NZUI_KEYS="down,down,enter,q"   inject these key presses, one per poll
 *   NZUI_SCREENSHOT=out.ppm         write the last flushed frame on nzui_quit()
 */
#ifndef NZUI_H
#define NZUI_H
#include <stdint.h>

#define NZUI_RGB(r, g, b) ((uint16_t)((((r) & 0xf8) << 8) | (((g) & 0xfc) << 3) | ((b) >> 3)))
#define NZUI_BLACK NZUI_RGB(0, 0, 0)
#define NZUI_WHITE NZUI_RGB(235, 235, 235)
#define NZUI_GREY  NZUI_RGB(120, 120, 120)
#define NZUI_FONT_W nzui_cw                 /* older names of the cell size */
#define NZUI_FONT_H nzui_ch

struct nzui_event { int key; int value; };   /* value: 1 press, 0 release, 2 auto-repeat */

extern int nzui_w, nzui_h;
extern uint16_t *nzui_fb;                    /* back buffer, nzui_w * nzui_h pixels */
extern int nzui_cw, nzui_ch;                 /* text cell, pixels (set by nzui_init) */

int  nzui_init(const char *title);           /* 0 on success */
void nzui_quit(void);
void nzui_flush(void);                       /* present the back buffer */
int  nzui_poll(struct nzui_event *ev, int timeout_ms);   /* 1 event, 0 timeout, -1 quit request */
void nzui_suspend(void);                     /* hand screen + keyboard to a child process */
void nzui_resume(void);
void nzui_clear(uint16_t c);
void nzui_rect(int x, int y, int w, int h, uint16_t c);
/* text with its top left corner at x, y; printf format, at most 1023 bytes */
void nzui_text(int x, int y, uint16_t c, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
/* draws at most maxcells cells of s (a character that does not fit whole is left out);
 * returns the cells drawn */
int  nzui_textn(int x, int y, uint16_t c, int maxcells, const char *s);
int  nzui_cells(const char *s);              /* width of s in cells */
int  nzui_cells_n(const char *s, int nbytes);  /* the same, for the first nbytes bytes */
const char *nzui_skip_cells(const char *s, int cells);   /* s after its first `cells` cells */
unsigned nzui_utf8(const char **s);          /* next code point; advances *s (bad bytes: U+FFFD) */
int  nzui_font_init(void);                   /* nzui_init does this; 0 font file, -1 built-in ASCII */

#ifdef NZUI_IMPLEMENTATION
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "nzui_font_ascii.h"

int nzui_w = 320, nzui_h = 170;
uint16_t *nzui_fb;

void nzui_clear(uint16_t c) { for (int i = 0; i < nzui_w * nzui_h; i++) nzui_fb[i] = c; }
void nzui_rect(int x, int y, int w, int h, uint16_t c)
{
	for (int j = y < 0 ? 0 : y; j < y + h && j < nzui_h; j++)
		for (int i = x < 0 ? 0 : x; i < x + w && i < nzui_w; i++) nzui_fb[j * nzui_w + i] = c;
}
/* ---- text ---- */
int nzui_cw = 8, nzui_ch = 8;
static const unsigned char *nzui__fm;        /* the font file, mapped */
static size_t nzui__fmn;
static int nzui__bpr = 1, nzui__rec = 9, nzui__form, nzui__ntab, nzui__inited;
static struct { const unsigned char *cp; const unsigned char *g; uint32_t n; } nzui__tab[8];   /* 0 base, 1 first CJK form, ... */
static uint32_t nzui__le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
int nzui_font_init(void)
{
	static const char *const forms[] = { "ja", "zh-hans", "zh-hant", "ko" };
	const char *path = getenv("NZUI_FONT"), *form = getenv("NZUI_CJK"); char want[16] = "ja";
	struct stat st; int fd;
	if (nzui__inited) return nzui__fm ? 0 : -1;
	nzui__inited = 1;
	if (form) snprintf(want, sizeof(want), "%s", form);
	else { FILE *f = fopen("/data/etc/nz/east-asian-text", "r"); if (f) { if (fscanf(f, "%15s", want) != 1) strcpy(want, "ja"); fclose(f); } }
	fd = open(path ? path : "/usr/share/nz/fonts/nz-8.nzf", O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	if (!fstat(fd, &st) && st.st_size > 12) {
		nzui__fmn = (size_t)st.st_size;
		nzui__fm = mmap(NULL, nzui__fmn, PROT_READ, MAP_PRIVATE, fd, 0);
		if (nzui__fm == MAP_FAILED) nzui__fm = NULL;
	}
	close(fd);
	if (nzui__fm && !memcmp(nzui__fm, "NZF1", 4) && nzui__fm[4] && nzui__fm[5] && nzui__fm[9] && 12 + 20 * (size_t)nzui__fm[7] <= nzui__fmn) {
		int n = nzui__fm[7] < 8 ? nzui__fm[7] : 8;
		nzui__bpr = nzui__fm[9]; nzui__rec = 1 + nzui__fm[5] * nzui__bpr;
		for (int i = 0; i < n; i++) {
			const unsigned char *d = nzui__fm + 12 + 20 * i; uint32_t cnt = nzui__le32(d + 8), co = nzui__le32(d + 12), go = nzui__le32(d + 16);
			if ((uint64_t)co + 4ull * cnt > nzui__fmn || (uint64_t)go + (uint64_t)nzui__rec * cnt > nzui__fmn) break;
			nzui__tab[i].cp = nzui__fm + co; nzui__tab[i].g = nzui__fm + go; nzui__tab[i].n = cnt;
			if (i > 0) for (int k = 0; k < 4; k++) if (!strncmp((const char *)d, forms[k], 8) && !strcmp(want, forms[k])) nzui__form = i;
			nzui__ntab = i + 1;
		}
	}
	if (nzui__ntab < 1) { if (nzui__fm) munmap((void *)nzui__fm, nzui__fmn); nzui__fm = NULL; nzui__ntab = 0; return -1; }
	nzui_cw = nzui__fm[4]; nzui_ch = nzui__fm[5];
	return 0;
}
unsigned nzui_utf8(const char **s)
{
	const unsigned char *p = (const unsigned char *)*s; unsigned c = *p++; int n;
	if (c < 0x80) n = 0;
	else if ((c & 0xe0) == 0xc0) { c &= 0x1f; n = 1; }
	else if ((c & 0xf0) == 0xe0) { c &= 0x0f; n = 2; }
	else if ((c & 0xf8) == 0xf0) { c &= 0x07; n = 3; }
	else { *s = (const char *)p; return 0xfffd; }
	while (n > 0 && (*p & 0xc0) == 0x80) { c = c << 6 | (*p++ & 0x3f); n--; }
	*s = (const char *)p;
	return n ? 0xfffd : c;
}
static int nzui__is_cjk(unsigned c)
{
	return (c >= 0x1100 && c <= 0x11ff) || (c >= 0x2e80 && c <= 0x9fff) || (c >= 0xa960 && c <= 0xa97f) ||
	       (c >= 0xac00 && c <= 0xd7ff) || (c >= 0xf900 && c <= 0xfaff) || (c >= 0xfe30 && c <= 0xfe4f) ||
	       (c >= 0xff00 && c <= 0xffef) || (c >= 0x20000 && c <= 0x3ffff);
}
static int nzui__is_kana(unsigned c) { return (c >= 0x3040 && c <= 0x30ff) || (c >= 0x31f0 && c <= 0x31ff) || (c >= 0xff66 && c <= 0xff9f); }
static const unsigned char *nzui__find(int t, unsigned cp)
{
	uint32_t lo = 0, hi;
	if (t >= nzui__ntab || !(hi = nzui__tab[t].n)) return NULL;
	while (lo < hi) {
		uint32_t m = (lo + hi) / 2, v = nzui__le32(nzui__tab[t].cp + 4 * (size_t)m);
		if (v == cp) return nzui__tab[t].g + (size_t)m * nzui__rec;
		if (v < cp) lo = m + 1; else hi = m;
	}
	return NULL;
}
/* the glyph of cp: a record (cells, rows) of the font file, or NULL (then *ascii is the
 * built-in glyph to draw) */
static const unsigned char *nzui__glyph(unsigned cp, int form, const unsigned char **ascii)
{
	const unsigned char *g = NULL;
	*ascii = NULL;
	if (!nzui__ntab) { *ascii = nzui_font_ascii[cp >= 0x20 && cp < 0x7f ? cp - 0x20 : '?' - 0x20]; return NULL; }
	if (nzui__is_cjk(cp)) {
		if (form > 1) g = nzui__find(form, cp);
		if (!g) g = nzui__find(1, cp);
		if (!g) g = nzui__find(0, cp);
	} else {
		g = nzui__find(0, cp);
		if (!g && form > 1) g = nzui__find(form, cp);
		if (!g) g = nzui__find(1, cp);
	}
	if (!g) g = nzui__find(0, '?');
	if (!g) *ascii = nzui_font_ascii['?' - 0x20];
	return g;
}
static int nzui__skip(unsigned cp) { return cp < 0x20 ? cp != '\t' : cp == 0x7f || cp == 0x200b || cp == 0xfeff || (cp >= 0x300 && cp <= 0x36f) || (cp >= 0xfe00 && cp <= 0xfe0f); }
static int nzui__cells(unsigned cp, int form)
{
	const unsigned char *a, *g;
	if (nzui__skip(cp)) return 0;
	g = nzui__glyph(cp == '\t' ? ' ' : cp, form, &a);
	return g ? (g[0] ? g[0] : 1) : 1;
}
static int nzui__form_of(const char *s)
{
	if (nzui__form > 1)
		while (*s) if (nzui__is_kana(nzui_utf8(&s))) return 1;
	return nzui__form;
}
int nzui_cells_n(const char *s, int nbytes)
{
	const char *e = s + nbytes; int n = 0, form;
	if (!s) return 0;
	nzui_font_init(); form = nzui__form_of(s);
	while (*s && s < e) n += nzui__cells(nzui_utf8(&s), form);
	return n;
}
int nzui_cells(const char *s) { return nzui_cells_n(s, s ? (int)strlen(s) : 0); }
const char *nzui_skip_cells(const char *s, int cells)
{
	int form;
	nzui_font_init(); form = nzui__form_of(s);
	while (*s && cells > 0) { const char *t = s; int w = nzui__cells(nzui_utf8(&t), form); if (w > cells) break; cells -= w; s = t; }
	while (*s) { const char *t = s; if (nzui__cells(nzui_utf8(&t), form)) break; s = t; }   /* and the marks that belong to the last one */
	return s;
}
int nzui_textn(int x, int y, uint16_t c, int maxcells, const char *s)
{
	int used = 0, form;
	if (!s) return 0;
	nzui_font_init(); form = nzui__form_of(s);
	while (*s) {
		unsigned cp = nzui_utf8(&s); const unsigned char *a, *g; int w;
		if (nzui__skip(cp)) continue;
		if (cp == '\t') cp = ' ';
		g = nzui__glyph(cp, form, &a); w = g ? (g[0] ? g[0] : 1) : 1;
		if (used + w > maxcells) break;
		for (int j = 0; j < nzui_ch; j++) {
			int py = y + j; if (py < 0 || py >= nzui_h) continue;
			for (int i = 0; i < w * nzui_cw; i++) {
				int px = x + i, on = g ? g[1 + j * nzui__bpr + i / 8] >> (7 - i % 8) & 1 : i < 8 && j < 8 && (a[j] >> (7 - i) & 1);
				if (on && px >= 0 && px < nzui_w) nzui_fb[py * nzui_w + px] = c;
			}
		}
		x += w * nzui_cw; used += w;
	}
	return used;
}
void nzui_text(int x, int y, uint16_t c, const char *fmt, ...)
{
	char buf[1024]; va_list ap;
	va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
	nzui_textn(x, y, c, 1 << 20, buf);
}

#ifdef NZUI_SDL  /* ------------------------------------------------ simulator */
#include <SDL.h>
#include <linux/input-event-codes.h>
static SDL_Window *nzui__win; static SDL_Renderer *nzui__ren; static SDL_Texture *nzui__tex;
static char *nzui__keys; static const char *nzui__shot;
static const struct { const char *name; SDL_Scancode sc; int key; } nzui__map[] = {
	{"up", SDL_SCANCODE_UP, KEY_UP}, {"down", SDL_SCANCODE_DOWN, KEY_DOWN}, {"left", SDL_SCANCODE_LEFT, KEY_LEFT},
	{"right", SDL_SCANCODE_RIGHT, KEY_RIGHT}, {"enter", SDL_SCANCODE_RETURN, KEY_ENTER}, {"esc", SDL_SCANCODE_ESCAPE, KEY_ESC},
	{"tab", SDL_SCANCODE_TAB, KEY_TAB}, {"space", SDL_SCANCODE_SPACE, KEY_SPACE}, {"backspace", SDL_SCANCODE_BACKSPACE, KEY_BACKSPACE},
	{"a", SDL_SCANCODE_A, KEY_A}, {"b", SDL_SCANCODE_B, KEY_B}, {"c", SDL_SCANCODE_C, KEY_C}, {"d", SDL_SCANCODE_D, KEY_D},
	{"e", SDL_SCANCODE_E, KEY_E}, {"f", SDL_SCANCODE_F, KEY_F}, {"g", SDL_SCANCODE_G, KEY_G}, {"h", SDL_SCANCODE_H, KEY_H},
	{"i", SDL_SCANCODE_I, KEY_I}, {"j", SDL_SCANCODE_J, KEY_J}, {"k", SDL_SCANCODE_K, KEY_K}, {"l", SDL_SCANCODE_L, KEY_L},
	{"m", SDL_SCANCODE_M, KEY_M}, {"n", SDL_SCANCODE_N, KEY_N}, {"o", SDL_SCANCODE_O, KEY_O}, {"p", SDL_SCANCODE_P, KEY_P},
	{"q", SDL_SCANCODE_Q, KEY_Q}, {"r", SDL_SCANCODE_R, KEY_R}, {"s", SDL_SCANCODE_S, KEY_S}, {"t", SDL_SCANCODE_T, KEY_T},
	{"u", SDL_SCANCODE_U, KEY_U}, {"v", SDL_SCANCODE_V, KEY_V}, {"w", SDL_SCANCODE_W, KEY_W}, {"x", SDL_SCANCODE_X, KEY_X},
	{"y", SDL_SCANCODE_Y, KEY_Y}, {"z", SDL_SCANCODE_Z, KEY_Z},
	{"1", SDL_SCANCODE_1, KEY_1}, {"2", SDL_SCANCODE_2, KEY_2}, {"3", SDL_SCANCODE_3, KEY_3}, {"4", SDL_SCANCODE_4, KEY_4},
	{"5", SDL_SCANCODE_5, KEY_5}, {"6", SDL_SCANCODE_6, KEY_6}, {"7", SDL_SCANCODE_7, KEY_7}, {"8", SDL_SCANCODE_8, KEY_8},
	{"9", SDL_SCANCODE_9, KEY_9}, {"0", SDL_SCANCODE_0, KEY_0},
};
int nzui_init(const char *title)
{
	if (SDL_Init(SDL_INIT_VIDEO)) return -1;
	nzui__win = SDL_CreateWindow(title ? title : "nzui", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, nzui_w * 3, nzui_h * 3, 0);
	nzui__ren = SDL_CreateRenderer(nzui__win, -1, SDL_RENDERER_SOFTWARE);
	nzui__tex = SDL_CreateTexture(nzui__ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, nzui_w, nzui_h);
	nzui_fb = calloc((size_t)nzui_w * nzui_h, 2);
	if (getenv("NZUI_KEYS")) nzui__keys = strdup(getenv("NZUI_KEYS"));
	nzui__shot = getenv("NZUI_SCREENSHOT");
	nzui_font_init();
	return nzui__win && nzui__ren && nzui__tex && nzui_fb ? 0 : -1;
}
void nzui_flush(void)
{
	SDL_UpdateTexture(nzui__tex, NULL, nzui_fb, nzui_w * 2);
	SDL_RenderClear(nzui__ren); SDL_RenderCopy(nzui__ren, nzui__tex, NULL, NULL); SDL_RenderPresent(nzui__ren);
}
int nzui_poll(struct nzui_event *ev, int timeout_ms)
{
	SDL_Event e;
	if (nzui__keys) {                        /* scripted input */
		char *t = nzui__keys, *comma = strchr(t, ',');
		if (!*t) return -1;
		if (comma) *comma = 0;
		nzui__keys = comma ? comma + 1 : t + strlen(t);
		for (unsigned i = 0; i < sizeof(nzui__map) / sizeof(nzui__map[0]); i++)
			if (!strcmp(t, nzui__map[i].name)) { ev->key = nzui__map[i].key; ev->value = 1; return 1; }
		return 0;
	}
	if (!SDL_WaitEventTimeout(&e, timeout_ms)) return 0;
	if (e.type == SDL_QUIT) return -1;
	if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP)
		for (unsigned i = 0; i < sizeof(nzui__map) / sizeof(nzui__map[0]); i++)
			if (e.key.keysym.scancode == nzui__map[i].sc) {
				ev->key = nzui__map[i].key; ev->value = e.type == SDL_KEYUP ? 0 : e.key.repeat ? 2 : 1; return 1;
			}
	return 0;
}
void nzui_suspend(void) {} void nzui_resume(void) {}
void nzui_quit(void)
{
	if (nzui__shot) {
		FILE *f = fopen(nzui__shot, "wb");
		if (f) {
			fprintf(f, "P6\n%d %d\n255\n", nzui_w, nzui_h);
			for (int i = 0; i < nzui_w * nzui_h; i++) {
				uint16_t c = nzui_fb[i]; fputc(c >> 8 & 0xf8, f); fputc(c >> 3 & 0xfc, f); fputc(c << 3 & 0xf8, f);
			}
			fclose(f);
		}
	}
	SDL_Quit();
}
#else            /* ------------------------------------------------ device: fbdev + evdev */
#include <dirent.h>
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
static int nzui__fd = -1, nzui__bpp, nzui__stride, nzui__tty = -1, nzui__nin;
static uint8_t *nzui__mem; static struct pollfd nzui__in[16];
static void nzui__inputs(void)
{
	DIR *d = opendir("/dev/input"); struct dirent *e; char p[280];
	for (int i = 0; i < nzui__nin; i++) close(nzui__in[i].fd);
	nzui__nin = 0;
	while (d && (e = readdir(d)) && nzui__nin < 16) {
		if (strncmp(e->d_name, "event", 5)) continue;
		snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
		int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0) { nzui__in[nzui__nin].fd = fd; nzui__in[nzui__nin].events = POLLIN; nzui__nin++; }
	}
	if (d) closedir(d);
}
int nzui_init(const char *title)
{
	static const char *cand[] = { "/dev/fb_lcd", "/dev/fb0", NULL };
	const char *env = getenv("NZ_FB"); struct fb_var_screeninfo v; struct fb_fix_screeninfo f;
	(void)title;
	for (int i = env ? -1 : 0; i < 0 || cand[i]; i++) {
		int fd = open(i < 0 ? env : cand[i], O_RDWR | O_CLOEXEC);
		if (fd < 0) continue;
		if (ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &f) || (v.bits_per_pixel != 16 && v.bits_per_pixel != 32)) { close(fd); continue; }
		nzui__fd = fd; nzui_w = v.xres; nzui_h = v.yres; nzui__bpp = v.bits_per_pixel; nzui__stride = f.line_length;
		nzui__mem = mmap(NULL, (size_t)nzui__stride * nzui_h, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (nzui__mem == MAP_FAILED) { close(fd); nzui__fd = -1; continue; }
		/* light the panel even if no console ever bound to this framebuffer */
		v.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		if (ioctl(fd, FBIOPUT_VSCREENINFO, &v)) {}
		if (ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK)) {}
		break;
	}
	if (nzui__fd < 0) return -1;
	nzui_fb = calloc((size_t)nzui_w * nzui_h, 2);
	nzui__tty = open("/dev/tty", O_RDWR | O_CLOEXEC);
	nzui_resume();
	nzui_font_init();
	return nzui_fb ? 0 : -1;
}
void nzui_flush(void)
{
	for (int y = 0; y < nzui_h; y++) {
		uint16_t *s = nzui_fb + (size_t)y * nzui_w;
		if (nzui__bpp == 16) memcpy(nzui__mem + (size_t)y * nzui__stride, s, (size_t)nzui_w * 2);
		else {
			uint32_t *d = (uint32_t *)(nzui__mem + (size_t)y * nzui__stride);
			for (int x = 0; x < nzui_w; x++) d[x] = 0xff000000u | ((s[x] >> 8 & 0xf8) << 16) | ((s[x] >> 3 & 0xfc) << 8) | (s[x] << 3 & 0xf8);
		}
	}
}
/* The input devices are reopened only when the set of /dev/input/event* names has changed
 * (a USB keyboard came or went), checked at most every 2 s, or when a device reports an
 * error.  (Until 2026-11-27 they were reopened on every fourth time-out, which held up the
 * picture of apps whose waits end many times a second.) */
static unsigned nzui__dev_signature(void)
{
	DIR *d = opendir("/dev/input"); struct dirent *e; unsigned sig = 1;
	while (d && (e = readdir(d))) {
		unsigned h = 5381;
		if (strncmp(e->d_name, "event", 5)) continue;
		for (const char *c = e->d_name; *c; c++) h = h * 33 + (unsigned char)*c;
		sig += h;
	}
	if (d) closedir(d);
	return sig;
}
int nzui_poll(struct nzui_event *ev, int timeout_ms)
{
	static struct input_event q[32]; static int qn, qi; static unsigned sig; static double next;
	for (;;) {
		struct timespec ts; double now;
		while (qi < qn) { struct input_event *e = &q[qi++]; if (e->type == EV_KEY) { ev->key = e->code; ev->value = e->value; return 1; } }
		clock_gettime(CLOCK_MONOTONIC, &ts); now = ts.tv_sec + ts.tv_nsec / 1e9;
		if (now >= next) {
			unsigned s = nzui__dev_signature();
			if (!sig && nzui__nin) sig = s;             /* nzui_init() has just opened them */
			if (s != sig || !nzui__nin) { nzui__inputs(); sig = s; }
			next = now + 2.0;
		}
		if (poll(nzui__in, nzui__nin, timeout_ms) <= 0) return 0;
		qn = qi = 0;
		for (int i = 0; i < nzui__nin && !qn; i++)
			if (nzui__in[i].revents & POLLIN) { ssize_t n = read(nzui__in[i].fd, q, sizeof(q)); if (n > 0) qn = (int)(n / sizeof(q[0])); }
			else if (nzui__in[i].revents & (POLLERR | POLLHUP | POLLNVAL)) { nzui__inputs(); sig = nzui__dev_signature(); return 0; }
		timeout_ms = 0;
		if (!qn) return 0;
	}
}
void nzui_suspend(void)
{
	/* Keys pressed while this UI was up also reached the tty's line buffer.  Drop them,
	 * or the next console program (a shell script's "read") takes them as its input. */
	if (nzui__tty >= 0) { ioctl(nzui__tty, KDSETMODE, KD_TEXT); tcflush(nzui__tty, TCIFLUSH); }
	for (int i = 0; i < nzui__nin; i++) close(nzui__in[i].fd);
	nzui__nin = 0;
}
void nzui_resume(void)
{
	if (nzui__tty >= 0) ioctl(nzui__tty, KDSETMODE, KD_GRAPHICS);
	nzui__inputs();
}
void nzui_quit(void) { nzui_clear(NZUI_BLACK); nzui_flush(); nzui_suspend(); }
#endif
#endif /* NZUI_IMPLEMENTATION */
#endif /* NZUI_H */
