/* SPDX-License-Identifier: GPL-2.0-only
 * NimbleCommander - file viewer: text with long lines folded, or bytes in hexadecimal when
 * the file is not text.  Shows the first megabyte of a larger file.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include "nzc.h"

#define VIEW_MAX (1 << 20)
#define VROWS    ((nzui_h - NZK_SUB_Y - NZK_FOOT_H - 1) / NZK_ROW_H)    /* 14 */
#define VCOLS    (NZK_COLS - 1)                                         /* 39 */
#define HEXW     8

int view_file(const char *path, const char *name)
{
	unsigned char *buf; long len = 0, *line = NULL, nline = 0, alloc = 0; int fd, hex = 0, cut = 0, r;
	struct nzk_list l = { 0, 0, 0 }; struct nzui_event ev;
	if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) return nzk_message("View", name, "The file cannot be read");
	if (!(buf = malloc(VIEW_MAX + 1))) { close(fd); return 0; }
	for (;;) {
		ssize_t n = read(fd, buf + len, (size_t)(VIEW_MAX + 1 - len));
		if (n <= 0) break;
		len += n;
		if (len > VIEW_MAX) { len = VIEW_MAX; cut = 1; break; }
	}
	close(fd);
	for (long i = 0; i < len && i < 4096; i++) if (!buf[i]) hex = 1;
	if (hex) nline = (len + HEXW - 1) / HEXW;
	else if (len) {
		/* start of every screen line: after a line feed, or where the next character no longer
		 * fits (a character takes one or two cells of the system font; a tab up to 4) */
		long col = 0;
		for (long i = 0; i <= len; ) {
			if (nline == alloc) { long *nl = realloc(line, (size_t)(alloc = alloc ? alloc * 2 : 256) * sizeof(*nl)); if (!nl) break; line = nl; }
			if (!nline) line[nline++] = 0;
			if (i == len) break;
			if (buf[i] == '\n') { i++; col = 0; if (i < len) line[nline++] = i; continue; }
			{
				int k = 1, w; char one[8];
				while (i + k < len && k < 4 && (buf[i + k] & 0xC0) == 0x80) k++;
				memcpy(one, buf + i, (size_t)k); one[k] = 0;
				w = buf[i] == '\t' ? 4 - (int)(col % 4) : nzui_cells(one);
				if (col > 0 && col + w > VCOLS) { line[nline++] = i; col = 0; if (buf[i] == '\t') w = 4; }
				col += w; i += k;
			}
		}
	}
	l.n = (int)nline;
	if (cut && nzk_message("View", name, "Large file: the first 1M is shown") < 0) { free(buf); free(line); return -1; }
	for (;;) {
		char right[16];
		if (l.top > l.n - VROWS) l.top = l.n - VROWS;
		if (l.top < 0) l.top = 0;
		snprintf(right, sizeof(right), "%d%%", l.n > VROWS ? (int)((long long)l.top * 100 / (l.n - VROWS)) : 100);
		nzk_begin(); nzk_title(name, right);
		for (int i = 0; i < VROWS && l.top + i < l.n; i++) {
			long k = l.top + i; int y = NZK_SUB_Y + i * NZK_ROW_H; char t[512]; int o = 0;
			if (hex) {
				long a = k * HEXW; char asc[HEXW + 1];
				o = snprintf(t, sizeof(t), "%06lx ", a);
				for (int j = 0; j < HEXW; j++) {
					if (a + j < len) { o += snprintf(t + o, sizeof(t) - (size_t)o, "%02x ", buf[a + j]); asc[j] = buf[a + j] >= 32 && buf[a + j] < 127 ? (char)buf[a + j] : '.'; }
					else { o += snprintf(t + o, sizeof(t) - (size_t)o, "   "); asc[j] = ' '; }
				}
				asc[HEXW] = 0;
				nzui_text(4, y, NZK_MUTED, "%.6s", t); nzui_text(4 + 7 * nzui_cw, y, NZK_TEXT, "%s", t + 7); nzui_text(4 + 31 * nzui_cw, y, NZK_LINK, "%s", asc);
			} else {
				long end = k + 1 < nline ? line[k + 1] : len; int col = 0;
				for (long p = line[k]; p < end && o < (int)sizeof(t) - 8; p++) {
					if (buf[p] == '\t') { do { t[o++] = ' '; col++; } while (col % 4 && o < (int)sizeof(t) - 8); continue; }
					if (buf[p] < 0x20 || buf[p] == 0x7f) continue;           /* line ends and other control bytes */
					if ((buf[p] & 0xC0) != 0x80) {                         /* the start of a character: its cells */
						char one[8]; int n = 1;
						while (p + n < end && n < 4 && (buf[p + n] & 0xC0) == 0x80) n++;
						memcpy(one, buf + p, (size_t)n); one[n] = 0; col += nzui_cells(one);
					}
					t[o++] = (char)buf[p];
				}
				t[o] = 0;
				nzk_text(4, y, NZK_TEXT2, VCOLS, t);
			}
		}
		if (!l.n) nzk_text(8, NZK_SUB_Y + 3 * NZK_ROW_H, NZK_MUTED, NZK_COLS - 2, "The file is empty.");
		nzk_scrollbar(nzui_w - 2, NZK_SUB_Y, VROWS * NZK_ROW_H, l.top, l.n, VROWS);
		nzk_footer("F/X:line  Z/C:page  \u238B:back");
		nzk_end();
		if ((r = nzk_wait(&ev, nzk_timeout())) < 0) { free(buf); free(line); return -1; }
		if (r != 1 || !ev.value) continue;
		switch (nzk_nav(ev.key)) {
		case NZK_NAV_UP: l.top--; continue;
		case NZK_NAV_DOWN: l.top++; continue;
		case NZK_NAV_PGUP: l.top -= VROWS - 1; continue;
		case NZK_NAV_PGDN: l.top += VROWS - 1; continue;
		}
		if (ev.value == 1 && (ev.key == KEY_ESC || ev.key == KEY_BACKSPACE || ev.key == KEY_Q || ev.key == KEY_ENTER || ev.key == KEY_3)) break;
	}
	free(buf); free(line);
	return 0;
}
