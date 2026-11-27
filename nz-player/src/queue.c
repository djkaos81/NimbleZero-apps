/* SPDX-License-Identifier: GPL-2.0-only
 * nz-player - lists of things to play: the queue (tab Playlist), the entries of an .m3u,
 * the playable files of a folder.  The queue is kept in ~/.config/nz-player/queue.m3u. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "nzp.h"

struct ilist queue;
int queue_cur = -1;

static char *dup0(const char *s) { return s && *s ? strdup(s) : NULL; }

int il_add(struct ilist *l, const char *url, const char *title, const char *ua, const char *ref)
{
	struct item *it;
	if (!url || !*url) return -1;
	if (l->n == l->cap) {
		struct item *ni = realloc(l->it, (size_t)(l->cap = l->cap ? l->cap * 2 : 64) * sizeof(*ni));
		if (!ni) return -1;
		l->it = ni;
	}
	it = &l->it[l->n];
	it->url = strdup(url);
	if (!title || !*title) { const char *b = strrchr(url, '/'); title = b && b[1] ? b + 1 : url; }
	it->title = strdup(title); it->ua = dup0(ua); it->ref = dup0(ref);
	if (!it->url || !it->title) { free(it->url); free(it->title); free(it->ua); free(it->ref); return -1; }
	l->n++;
	return 0;
}

static void item_free(struct item *it) { free(it->url); free(it->title); free(it->ua); free(it->ref); }

void il_del(struct ilist *l, int i)
{
	if (i < 0 || i >= l->n) return;
	item_free(&l->it[i]);
	memmove(&l->it[i], &l->it[i + 1], (size_t)(l->n - i - 1) * sizeof(l->it[0]));
	l->n--;
}

void il_clear(struct ilist *l)
{
	for (int i = 0; i < l->n; i++) item_free(&l->it[i]);
	free(l->it); memset(l, 0, sizeof(*l));
}

int il_swap(struct ilist *l, int i, int j)
{
	struct item t;
	if (i < 0 || j < 0 || i >= l->n || j >= l->n) return -1;
	t = l->it[i]; l->it[i] = l->it[j]; l->it[j] = t;
	return 0;
}

/* entries of an .m3u (as m3u_load reads it); returns the number added, -1 unreadable,
 * and for an HLS stream description the file itself as one entry */
int il_add_m3u(struct ilist *l, const char *path, const char *group)
{
	struct m3u m; int r = m3u_load(path, &m), n = 0;
	if (r == 1) { const char *b = strrchr(path, '/'); return il_add(l, path, b ? b + 1 : path, NULL, NULL) ? 0 : 1; }
	if (r < 0) return -1;
	for (int i = 0; i < m.n; i++)
		if (!group || (m.c[i].group && !strcmp(m.c[i].group, group)))
			if (!il_add(l, m.c[i].url, m.c[i].name, m.c[i].ua, m.c[i].ref)) n++;
	m3u_free(&m);
	return n;
}

/* ---- which files the player shows (tab Browse) ---- */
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
int is_list(const char *name) { return has_ext(name, "m3u m3u8"); }
int is_media(const char *name)
{
	return synth_kind(name) || has_ext(name,
		"mp4 m4v mkv webm avi mov mpg mpeg m2v ts m2ts mts wmv flv f4v 3gp ogv vob divx asf rm rmvb mxf dv nut "
		"mp3 mp2 m4a m4b aac flac ogg oga opus wav aif aiff wma ac3 mka amr ape wv");
}

static int name_cmp(const void *a, const void *b) { return strcasecmp(*(char *const *)a, *(char *const *)b); }

/* the playable files of a folder and of the folders in it (lists not included), in name
 * order, a folder's own files before its sub-folders; returns the number added */
int il_add_dir(struct ilist *l, const char *dir, int depth)
{
	DIR *d = opendir(dir); struct dirent *e; char **names = NULL; int nn = 0, cap = 0, added = 0;
	if (!d) return 0;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		if (nn == cap) { char **x = realloc(names, (size_t)(cap = cap ? cap * 2 : 64) * sizeof(*x)); if (!x) break; names = x; }
		if (!(names[nn] = strdup(e->d_name))) break;
		nn++;
	}
	closedir(d);
	if (nn) qsort(names, (size_t)nn, sizeof(*names), name_cmp);
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < nn; i++) {
			char p[1024]; struct stat st;
			snprintf(p, sizeof(p), "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", names[i]);
			if (stat(p, &st)) continue;
			if (!pass && S_ISREG(st.st_mode) && is_media(names[i])) added += !il_add(l, p, names[i], NULL, NULL);
			else if (pass && S_ISDIR(st.st_mode) && depth < 8) added += il_add_dir(l, p, depth + 1);
		}
	for (int i = 0; i < nn; i++) free(names[i]);
	free(names);
	return added;
}

/* ---- saving ---- */
int il_save_m3u(const struct ilist *l, const char *path)
{
	char tmp[1100]; FILE *f;
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "w"))) return -1;
	fputs("#EXTM3U\n", f);
	for (int i = 0; i < l->n; i++) {
		const struct item *it = &l->it[i];
		fprintf(f, "#EXTINF:-1,%s\n", it->title);
		if (it->ua) fprintf(f, "#EXTVLCOPT:http-user-agent=%s\n", it->ua);
		if (it->ref) fprintf(f, "#EXTVLCOPT:http-referrer=%s\n", it->ref);
		fprintf(f, "%s\n", it->url);
	}
	if (fclose(f)) { remove(tmp); return -1; }
	return rename(tmp, path);
}

void queue_load(void)
{
	char p[700];
	cfg_path(p, sizeof(p), "queue.m3u");
	il_clear(&queue);
	if (il_add_m3u(&queue, p, NULL) < 0) il_clear(&queue);
	queue_cur = -1;
}
void queue_save(void)
{
	char p[700];
	cfg_path(p, sizeof(p), "queue.m3u");
	if (queue.n) il_save_m3u(&queue, p);
	else remove(p);
}
