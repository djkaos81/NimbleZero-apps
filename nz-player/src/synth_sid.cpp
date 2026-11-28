/* SPDX-License-Identifier: GPL-2.0-only
 * nz-player - C64 SID tunes through libsidplayfp (reSID engine), behind a C interface for
 * synth.c.  The lengths of the High Voltage SID Collection are used when its song length
 * file is found: ~/.config/nz-player/Songlengths.md5, or Songlengths.md5 next to the tune
 * or in a folder above it (as in an unpacked HVSC). */
#include <cstdio>
#include <cstring>
#include <string>
#include <sidplayfp/sidplayfp.h>
#include <sidplayfp/SidTune.h>
#include <sidplayfp/SidTuneInfo.h>
#include <sidplayfp/SidInfo.h>
#include <sidplayfp/SidConfig.h>
#include <sidplayfp/SidDatabase.h>
#include <sidplayfp/builders/resid.h>
#include <cstdlib>
#include "synth.h"
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"


struct sid {
	SidTune *tune;
	sidplayfp *eng;
	ReSIDBuilder *rs;
	int song, rate;
	unsigned mute;                           /* voices muted, bit 3 * chip + voice */
	double len;
	char t[3][128];
};

static bool engine_start(struct sid *s)
{
	s->tune->selectSong(s->song + 1);
	return s->eng->load(s->tune);
}

static double hvsc_length(const char *path, SidTune *tune)
{
	std::string dir(path), db; const char *h = getenv("NZP_CONFIG_DIR"), *home = getenv("HOME"); char p[1100];
	if (h && *h) snprintf(p, sizeof(p), "%s/Songlengths.md5", h);
	else snprintf(p, sizeof(p), "%s/.config/nz-player/Songlengths.md5", home ? home : "");
	if (FILE *f = fopen(p, "r")) { fclose(f); db = p; }
	for (int up = 0; db.empty() && up < 6; up++) {   /* the tune's folder and the folders above */
		size_t sl = dir.rfind('/');
		if (sl == std::string::npos) break;
		dir.resize(sl);
		std::string c = dir + "/Songlengths.md5", c2 = dir + "/DOCUMENTS/Songlengths.md5";
		if (FILE *f = fopen(c.c_str(), "r")) { fclose(f); db = c; }
		else if (FILE *f2 = fopen(c2.c_str(), "r")) { fclose(f2); db = c2; }
	}
	if (db.empty()) return 0;
	SidDatabase d;
	if (!d.open(db.c_str())) return 0;
	int_least32_t ms = d.lengthMs(*tune);
	d.close();
	return ms > 0 ? ms / 1000.0 : 0;
}

extern "C" struct sid *sid_open(const char *path, int song, int rate, char *err, size_t errn)
{
	struct sid *s = new sid();
	s->tune = new SidTune(path);
	if (!s->tune->getStatus()) { snprintf(err, errn, "%s", s->tune->statusString()); delete s->tune; delete s; return NULL; }
	const SidTuneInfo *in = s->tune->getInfo();
	int n = (int)in->songs();
	s->song = song >= 0 && song < n ? song : (song == 0 && in->startSong() > 0 ? (int)in->startSong() - 1 : 0);
	s->rate = rate;
	s->eng = new sidplayfp();
	s->rs = new ReSIDBuilder("nz-player");
	s->rs->create(s->eng->info().maxsids());
	if (!s->rs->getStatus()) { snprintf(err, errn, "%s", s->rs->error()); sid_close(s); return NULL; }
	s->rs->filter(true);
	SidConfig cfg;
	cfg.frequency = (uint_least32_t)rate;
	cfg.samplingMethod = SidConfig::INTERPOLATE;
	cfg.fastSampling = false;
	cfg.playback = SidConfig::STEREO;
	cfg.sidEmulation = s->rs;
	if (!s->eng->config(cfg)) { snprintf(err, errn, "%s", s->eng->error()); sid_close(s); return NULL; }
	if (!engine_start(s)) { snprintf(err, errn, "%s", s->eng->error()); sid_close(s); return NULL; }
	for (int i = 0; i < 3; i++) snprintf(s->t[i], sizeof(s->t[i]), "%s", in->numberOfInfoStrings() > (unsigned)i && in->infoString(i) ? in->infoString(i) : "");
	s->len = hvsc_length(path, s->tune);
	return s;
}

extern "C" void sid_close(struct sid *s)
{
	if (!s) return;
	delete s->eng; delete s->rs; delete s->tune; delete s;
}
extern "C" int sid_songs(struct sid *s) { return (int)s->tune->getInfo()->songs(); }
extern "C" int sid_song(struct sid *s) { return s->song; }
extern "C" void sid_info(struct sid *s, const char **title, const char **author, const char **released, double *len)
{
	*title = s->t[0]; *author = s->t[1]; *released = s->t[2]; *len = s->len;
}
static void apply_mute(struct sid *s)
{
	for (int v = 0; v < 3 * sid_chips(s); v++) s->eng->mute((unsigned)v / 3, (unsigned)v % 3, (s->mute >> v) & 1);
}
extern "C" int sid_restart(struct sid *s) { s->eng->stop(); if (!engine_start(s)) return -1; apply_mute(s); return 0; }
extern "C" int sid_chips(struct sid *s) { int n = (int)s->tune->getInfo()->sidChips(); return n < 1 ? 1 : n > 3 ? 3 : n; }
/* the registers of SID chip c as last written (0 ok) */
extern "C" int sid_regs(struct sid *s, int c, uint8_t regs[32]) { return s->eng->getSidStatus((unsigned)c, regs) ? 0 : -1; }
extern "C" void sid_mute(struct sid *s, unsigned mask) { s->mute = mask; apply_mute(s); }
/* stereo frames; the C64 has one voice channel, so both sides get it (two- and three-SID tunes: their stereo) */
extern "C" int sid_render(struct sid *s, int16_t *buf, int frames)
{
	uint_least32_t n = s->eng->play(buf, (uint_least32_t)frames * 2);
	return (int)(n / 2);
}
