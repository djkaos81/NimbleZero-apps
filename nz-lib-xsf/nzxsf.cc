/* SPDX-License-Identifier: GPL-2.0-or-later
 * nz-lib-xsf - one C interface over the PSF, PSF2, 2SF, GSF and USF engines (nzxsf.h). */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "nzxsf.h"
#include "psflib/psflib.h"

/* PlayStation (Audacious psf) */
#include "psf/ao.h"
#include "psf/corlett.h"
#include "psf/psx.h"
#include "psf/peops/spu.h"
int32_t psf_step(void (*update)(const void *, int));
int32_t psf2_step(void (*update)(const void *, int));
void setendless2(int e);
extern int psx_irq_failed;                   /* psx_hw.cc: the emulated program stopped answering */

/* Nintendo DS (Audacious xsf: DeSmuME) */
#include "2sf/desmume/NDSSystem.h"
#include "2sf/desmume/MMU.h"
#include "2sf/desmume/SPU.h"
#include "2sf/sndif2sf.h"
#include "2sf/XSFFile.h"

/* Game Boy Advance (viogsf) */
#include "gsf/vbam/gba/GBA.h"
#include "gsf/vbam/gba/Sound.h"

/* Nintendo 64 (lazyusf2) */
#include "usf/usf/usf.h"

enum { K_PSF = 1, K_PSF2 = 2, K_USF = 0x21, K_GSF = 0x22, K_2SF = 0x24 };

struct nzxsf {
	int kind, rate;
	std::string path, dir;
	std::map<std::string, std::string> tags;
	int length_ms = -1, fade_ms = -1;
	long long pos = 0, end = 0, fade_from = 0;      /* frames; end 0: endless */
	std::vector<int16_t> pending;                    /* rendered, not yet handed out */
	size_t pending_at = 0;
	bool ended = false, failed = false;
	/* PlayStation */
	std::vector<char> file;
	/* DS */
	int frame_skip = -1;
	/* GBA */
	GBASystem *gba = nullptr;
	struct Out : GBASoundOut {
		nzxsf *x;
		void write(const void *s, unsigned long bytes) override {
			const int16_t *p = (const int16_t *)s;
			x->pending.insert(x->pending.end(), p, p + bytes / 2);
		}
	} out;
	std::vector<uint8_t> rom; uint32_t entry = 0; bool entry_set = false;
	/* N64 */
	void *usf = nullptr;
	std::vector<std::vector<uint8_t>> usf_sections;
	std::string status;                              /* psflib's last message */
};

static bool busy_psx, busy_nds;                      /* engines with their state in globals */
static nzxsf *psx_owner;                             /* where the PlayStation engine's sound goes */

/* ---- files, for psflib ---- */
static void *f_open(void *, const char *path) { return fopen(path, "rb"); }
static size_t f_read(void *b, size_t s, size_t n, void *h) { return fread(b, s, n, (FILE *)h); }
static int f_seek(void *h, int64_t o, int w) { return fseek((FILE *)h, (long)o, w); }
static int f_close(void *h) { return fclose((FILE *)h); }
static long f_tell(void *h) { return ftell((FILE *)h); }
static const psf_file_callbacks fcb = { "/", nullptr, f_open, f_read, f_seek, f_close, f_tell };

static void status_cb(void *ctx, const char *msg) { std::string &s = ((nzxsf *)ctx)->status; if (strcmp(msg, "Done.")) s += msg; if (s.size() > 400) s.erase(0, s.size() - 400); }

static int info_cb(void *ctx, const char *name, const char *value)
{
	nzxsf *x = (nzxsf *)ctx; std::string n(name);
	for (auto &c : n) c = (char)tolower((unsigned char)c);
	if (!x->tags.count(n)) x->tags[n] = value;
	return 0;
}

/* "m:ss.sss", "h:mm:ss", "ss" -> ms, -1 if not given */
static int parse_time(const std::string &s)
{
	double t = 0, cur = 0, frac = 0, fdiv = 1; bool infrac = false, any = false;
	for (char c : s) {
		if (c >= '0' && c <= '9') { if (infrac) { frac = frac * 10 + (c - '0'); fdiv *= 10; } else cur = cur * 10 + (c - '0'); any = true; }
		else if (c == ':') { t = (t + cur) * 60; cur = 0; infrac = false; }
		else if (c == '.' || c == ',') infrac = true;
	}
	return any ? (int)((t + cur + frac / fdiv) * 1000) : -1;
}

static std::vector<char> read_file(const std::string &p)
{
	std::ifstream f(p, std::ios::binary);
	return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/* ---- PlayStation: the engine pushes sound through ao's update callback ---- */
bool stop_flag;                                      /* read by the engines */
static std::string psx_dir;
Index<char> ao_get_lib(char *filename) { return Index<char>(read_file(psx_dir + filename)); }
static void psx_update(const void *d, int bytes)
{
	if (!psx_owner) return;
	if (!d) { psx_owner->ended = true; return; }
	const int16_t *p = (const int16_t *)d;
	psx_owner->pending.insert(psx_owner->pending.end(), p, p + bytes / 2);
}

static bool psx_start(nzxsf *x)
{
	psx_dir = x->dir; psx_owner = x; stop_flag = false; x->ended = false; psx_irq_failed = 0;
	if (x->kind == K_PSF) { setendless(0); return psf_start((uint8_t *)x->file.data(), (uint32_t)x->file.size()) == AO_SUCCESS; }
	setendless2(0);
	return psf2_start((uint8_t *)x->file.data(), (uint32_t)x->file.size()) == AO_SUCCESS;
}
static void psx_stop(nzxsf *x) { if (x->kind == K_PSF) psf_stop(); else psf2_stop(); psx_owner = nullptr; }

/* ---- DS ---- */
static bool nds_map(std::vector<uint8_t> &rom, XSFFile *xsf)
{
	if (!xsf->IsValidType(0x24)) return false;
	const auto &ps = xsf->GetProgramSection();
	if (ps.size() >= 8) {
		uint32_t off = ps[0] | ps[1] << 8 | ps[2] << 16 | (uint32_t)ps[3] << 24, size = ps[4] | ps[5] << 8 | ps[6] << 16 | (uint32_t)ps[7] << 24;
		if (size > ps.size() - 8) size = (uint32_t)(ps.size() - 8);
		if (rom.size() < (size_t)off + size) rom.resize((size_t)off + size + 10);
		memcpy(&rom[off], &ps[8], size);
	}
	return true;
}
static bool nds_load(const std::string &dir, std::vector<uint8_t> &rom, XSFFile *xsf, int level)
{
	if (level <= 10 && xsf->GetTagExists("_lib")) {
		std::ifstream vs(dir + xsf->GetTagValue("_lib"), std::ios::binary);
		if (!vs) return false;
		XSFFile lib(vs, 4, 8);
		if (!nds_load(dir, rom, &lib, level + 1)) return false;
	}
	if (!nds_map(rom, xsf)) return false;
	for (int n = 2; level <= 10; n++) {
		std::ostringstream ss; ss << "_lib" << n;
		if (!xsf->GetTagExists(ss.str())) break;
		std::ifstream vs(dir + xsf->GetTagValue(ss.str()), std::ios::binary);
		if (!vs) return false;
		XSFFile lib(vs, 4, 8);
		if (!nds_load(dir, rom, &lib, level + 1)) return false;
	}
	return true;
}
static void nds_reset(nzxsf *x)
{
	execute = false;
	NDS_Reset();
	spuSampleCache.clear();
	execute = true;
	for (int i = 0; i < x->frame_skip; ++i) NDS_exec<false>();
	buffer_rope.clear();
}

/* ---- GBA ---- */
static int gsf_loader(void *ctx, const uint8_t *exe, size_t exe_size, const uint8_t *, size_t)
{
	nzxsf *x = (nzxsf *)ctx;
	if (exe_size < 12) return -1;
	uint32_t entry = exe[0] | exe[1] << 8 | exe[2] << 16 | (uint32_t)exe[3] << 24;
	uint32_t ofs = (exe[4] | exe[5] << 8 | exe[6] << 16 | (uint32_t)exe[7] << 24) & 0x1ffffff;
	uint32_t size = exe[8] | exe[9] << 8 | exe[10] << 16 | (uint32_t)exe[11] << 24;
	if (size > exe_size - 12) return -1;
	if (!x->entry_set) { x->entry = entry; x->entry_set = true; }
	if (x->rom.size() < (size_t)ofs + size) x->rom.resize((size_t)ofs + size);
	memcpy(&x->rom[ofs], exe + 12, size);
	return 0;
}
static bool gba_start(nzxsf *x)
{
	if (x->gba) { CPUCleanUp(x->gba); soundShutdown(x->gba); delete x->gba; }
	x->gba = new GBASystem();
	x->out.x = x;
	x->gba->cpuIsMultiBoot = (x->entry >> 24) == 2;
	if (!CPULoadRom(x->gba, x->rom.data(), (u32)x->rom.size())) return false;
	soundInit(x->gba, &x->out);
	soundSetSampleRate(x->gba, x->rate);
	soundReset(x->gba);
	CPUInit(x->gba);
	CPUReset(x->gba);
	return true;
}

/* ---- N64 ---- */
static int usf_loader(void *ctx, const uint8_t *, size_t, const uint8_t *res, size_t res_size)
{
	nzxsf *x = (nzxsf *)ctx;
	if (res && res_size) x->usf_sections.emplace_back(res, res + res_size);
	return 0;
}
static bool usf_start(nzxsf *x)
{
	if (x->usf) { usf_shutdown(x->usf); free(x->usf); }
	x->usf = calloc(1, usf_get_state_size());
	if (!x->usf) return false;
	usf_clear(x->usf);
	usf_set_hle_audio(x->usf, 1);
	usf_set_compare(x->usf, x->tags.count("_enablecompare") > 0);
	usf_set_fifo_full(x->usf, x->tags.count("_enablefifofull") > 0);
	for (auto &s : x->usf_sections) if (usf_upload_section(x->usf, s.data(), s.size()) < 0) return false;
	return true;
}

/* ---- the interface ---- */
extern "C" int nzxsf_probe(const char *path)
{
	unsigned char h[4] = { 0 }; FILE *f = fopen(path, "rb");
	if (!f) return 0;
	size_t n = fread(h, 1, 4, f); fclose(f);
	if (n < 4 || memcmp(h, "PSF", 3)) return 0;
	return h[3] == K_PSF || h[3] == K_PSF2 || h[3] == K_USF || h[3] == K_GSF || h[3] == K_2SF ? h[3] : 0;
}

static bool emulate(nzxsf *x);
static bool start(nzxsf *x)
{
	x->pending.clear(); x->pending_at = 0; x->pos = 0; x->ended = false;
	switch (x->kind) {
	case K_PSF: case K_PSF2: return psx_start(x);
	case K_2SF: nds_reset(x); return true;
	case K_GSF: return gba_start(x);
	case K_USF: return usf_start(x);
	}
	return false;
}

extern "C" nzxsf *nzxsf_open(const char *path, int *code, char *err, size_t errn)
{
	int kind = nzxsf_probe(path), dummy; nzxsf *x;
	if (!code) code = &dummy;
	*code = -1;
	if (!kind) { snprintf(err, errn, "Not a PSF file"); return nullptr; }
	if (((kind == K_PSF || kind == K_PSF2) && busy_psx) || (kind == K_2SF && busy_nds)) {
		*code = NZXSF_BUSY; snprintf(err, errn, "Another file of this kind is open"); return nullptr;
	}
	x = new nzxsf();
	x->kind = kind; x->path = path;
	{ const char *sl = strrchr(path, '/'); x->dir = sl ? std::string(path, sl + 1 - path) : std::string("./"); }
	x->rate = kind == K_PSF || kind == K_PSF2 ? 44100 : 48000;
	/* tags (and for GBA and N64 the program) through psflib; the PlayStation and DS engines read the files themselves */
	int r = psf_load(path, &fcb, (uint8_t)kind, kind == K_GSF ? gsf_loader : kind == K_USF ? usf_loader : nullptr, x,
	                 info_cb, x, 1, status_cb, x);
	if (r <= 0) {
		std::string m = x->status; while (!m.empty() && (m.back() == '\n' || m.back() == ' ')) m.pop_back();
		snprintf(err, errn, "Cannot read the file or its library%s%s", m.empty() ? "" : ": ", m.c_str()); delete x; return nullptr;
	}
	x->length_ms = x->tags.count("length") ? parse_time(x->tags["length"]) : -1;
	x->fade_ms = x->tags.count("fade") ? parse_time(x->tags["fade"]) : -1;
	if (kind == K_PSF || kind == K_PSF2) {
		x->file = read_file(path);
		busy_psx = true;
	} else if (kind == K_2SF) {
		std::ifstream vs(path, std::ios::binary); XSFFile xsf(vs, 4, 8);
		std::vector<uint8_t> rom;
		if (!nds_load(x->dir, rom, &xsf, 0) || rom.empty() || NDS_Init()) { snprintf(err, errn, "Cannot load the DS program"); delete x; return nullptr; }
		busy_nds = true;
		SetDesmumeSampleRate(x->rate);
		SPU_ChangeSoundCore(SNDIFID_2SF, (int)(DESMUME_SAMPLE_RATE / 59.837));
		execute = false;
		MMU_unsetRom();
		NDS_SetROM(rom.data(), (uint32_t)rom.size());
		gameInfo.loadData((char *)rom.data(), rom.size());
		x->frame_skip = xsf.GetTagValue<int>("_frames", -1);
		CommonSettings.rigorous_timing = true;
		CommonSettings.spu_advanced = true;
		CommonSettings.advanced_timing = true;
	}
	if (x->length_ms > 0) {                  /* the engines of GBA, DS and N64 do not end or fade by themselves */
		int fade = x->fade_ms >= 0 ? x->fade_ms : 0;
		x->fade_from = (long long)x->length_ms * x->rate / 1000;
		x->end = (long long)(x->length_ms + fade) * x->rate / 1000;
	}
	if (!start(x)) { snprintf(err, errn, "The emulation did not start"); nzxsf_close(x); return nullptr; }
	if (kind == K_PSF2) {                    /* up to the first sound (5 s at most): does the emulated program run? */
		for (int i = 0; i < 300 && !x->ended; i++) {
			bool heard = false;
			emulate(x);
			for (int16_t v : x->pending) if (v > 64 || v < -64) { heard = true; break; }
			if (heard) break;
		}
		if (x->failed) { snprintf(err, errn, "The emulated sound program stopped (this PlayStation engine cannot play it)"); nzxsf_close(x); return nullptr; }
	}
	*code = 0;
	return x;
}

extern "C" void nzxsf_close(nzxsf *x)
{
	if (!x) return;
	if (x->kind == K_PSF || x->kind == K_PSF2) { if (psx_owner == x) psx_stop(x); busy_psx = false; }
	if (x->kind == K_2SF) { MMU_unsetRom(); NDS_DeInit(); execute = false; busy_nds = false; }
	if (x->gba) { CPUCleanUp(x->gba); soundShutdown(x->gba); delete x->gba; }
	if (x->usf) { usf_shutdown(x->usf); free(x->usf); }
	delete x;
}

extern "C" int nzxsf_rate(const nzxsf *x) { return x->rate; }

/* more sound into x->pending; false at the end */
static bool emulate(nzxsf *x)
{
	switch (x->kind) {
	case K_PSF: case K_PSF2:
		if (x->ended) return false;
		psx_owner = x;
		if (x->kind == K_PSF) psf_step(psx_update); else psf2_step(psx_update);
		if (psx_irq_failed) { x->ended = true; x->failed = true; }
		if (getenv("NZXSF_DEBUG")) fprintf(stderr, "nzxsf: step: %zu samples waiting, ended %d, failed %d\n", x->pending.size(), x->ended, psx_irq_failed);
		return !x->ended || !x->pending.empty();
	case K_2SF:
		while (buffer_rope.empty()) { NDS_exec<false>(); SPU_Emulate_user(); if (!execute) return false; }
		while (!buffer_rope.empty()) {
			auto &b = buffer_rope.front();
			const int16_t *p = (const int16_t *)b.data();
			x->pending.insert(x->pending.end(), p, p + b.size() / 2);
			buffer_rope.pop_front();
		}
		return true;
	case K_GSF:
		CPULoop(x->gba, 250000);
		return true;
	case K_USF: {
		int16_t tmp[2048 * 2];
		if (usf_render_resampled(x->usf, tmp, 2048, x->rate)) return false;
		x->pending.insert(x->pending.end(), tmp, tmp + 2048 * 2);
		return true;
	}
	}
	return false;
}

extern "C" int nzxsf_render(nzxsf *x, int16_t *buf, int frames)
{
	int n = 0;
	if (x->end > 0 && x->pos >= x->end) return 0;
	if (x->end > 0 && x->pos + frames > x->end) frames = (int)(x->end - x->pos);
	while (n < frames) {
		size_t avail = (x->pending.size() - x->pending_at) / 2;
		if (!avail) {
			x->pending.clear(); x->pending_at = 0;
			if (!emulate(x)) break;
			continue;
		}
		size_t take = avail < (size_t)(frames - n) ? avail : (size_t)(frames - n);
		memcpy(buf + n * 2, x->pending.data() + x->pending_at, take * 4);
		x->pending_at += take * 2; n += (int)take;
	}
	if (x->kind != K_PSF && x->kind != K_PSF2 && x->end > x->fade_from && x->pos + n > x->fade_from) {
		double len = (double)(x->end - x->fade_from);   /* the fade-out the file asks for */
		for (int i = 0; i < n; i++) {
			long long p = x->pos + i;
			if (p < x->fade_from) continue;
			double g = 1.0 - (double)(p - x->fade_from) / len; if (g < 0) g = 0;
			buf[i * 2] = (int16_t)(buf[i * 2] * g); buf[i * 2 + 1] = (int16_t)(buf[i * 2 + 1] * g);
		}
	}
	x->pos += n;
	return n;
}

extern "C" int nzxsf_restart(nzxsf *x)
{
	if (x->kind == K_PSF || x->kind == K_PSF2) psx_stop(x);
	return start(x) ? 0 : -1;
}

extern "C" const char *nzxsf_tag(const nzxsf *x, const char *name)
{
	auto it = x->tags.find(name);
	return it == x->tags.end() || it->second.empty() ? nullptr : it->second.c_str();
}
extern "C" int nzxsf_length_ms(const nzxsf *x) { return x->length_ms; }
extern "C" int nzxsf_fade_ms(const nzxsf *x) { return x->fade_ms; }
extern "C" const char *nzxsf_system(const nzxsf *x)
{
	switch (x->kind) {
	case K_PSF: return "PlayStation";
	case K_PSF2: return "PlayStation 2";
	case K_2SF: return "Nintendo DS";
	case K_GSF: return "Game Boy Advance";
	case K_USF: return "Nintendo 64";
	}
	return "";
}
