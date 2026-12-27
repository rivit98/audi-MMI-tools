// native800.cpp - see native800.h. The steps are hello13's (port800, zoom).
#include "native800.h"
#include "types.h"

#include "player.h"

extern "C" {
#include "iom.h"
#include "log.h"
}

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>

#include <unistd.h>

namespace v800 {
namespace {

// The NTSC port table's cinit data in the DSP image (docs/phone-mirroring.md 7.14)
constexpr u32 kCinitNtsc = 0x8096f908;
constexpr u32 kPmePitch = 0x200448;      // the media port's capture pitch
// io-media's 720x480 grid (docs/hw-vid-research.md §3.6)
constexpr i32 kSrcWhole[4] = {0, 0, 720, 480};
constexpr i32 kDstInset[4] = {12, 0, 889, 480};  // 889 = 800 * 800 / 720, 12 = past the panel's hidden ~10 columns

std::string hex32(u32 v)
{
	char b[16];
	std::snprintf(b, sizeof(b), "0x%08x", (unsigned)v);
	return b;
}

} // namespace

std::string Native::load_image()
{
	const char *paths[] = {"/etc/NvDspCodecs.elf", "/mnt/efs-system/etc/NvDspCodecs.elf"};
	for (const char *p : paths) {
		FILE *f = std::fopen(p, "rb");
		if (f == nullptr)
			continue;
		elf_.clear();
		u8 buf[65536];
		usize n;
		while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
			elf_.insert(elf_.end(), buf, buf + n);
		std::fclose(f);
		std::string err = pure::parse_dsp_image(elf_, recs_);
		log_msg("v800: dsp image %s: %u bytes, %u records%s%s", p, (unsigned)elf_.size(),
		        (unsigned)recs_.size(), err.empty() ? "" : ": ", err.c_str());
		return err;
	}
	return "no NvDspCodecs.elf";
}

// The decoder + frame pool words from the image, the NTSC table from the
// DSP's live copy (hello13 dsp_plan).
std::string Native::plan_dsp()
{
	plan_.clear();
	std::string err = pure::dsp800_code(elf_, recs_, plan_);
	pure::Cinit ntsc;
	if (err.empty() && !pure::dsp_cinit(elf_, recs_, kCinitNtsc, ntsc))
		err = "no NTSC table in the image";
	std::vector<hw::DspReq> reqs;
	if (err.empty()) {
		reqs.push_back({ntsc.dest, (ntsc.size + 3) & ~3u, {}});
		unsigned held = 0;
		err = dsp_.paged_read(nvts_pid_, reqs, &held);
	}
	if (err.empty()) {
		std::vector<u32> live(reqs[0].n / 4);
		std::memcpy(live.data(), reqs[0].got.data(), reqs[0].n);
		err = pure::ntsc800(live, ntsc.dest, plan_);
	}
	if (!err.empty())
		plan_.clear();
	return err;
}

std::string Native::prepare()
{
	if (prepared_)
		return "";
	std::string err = load_image();
	if (err.empty())
		err = dsp_.open();
	if (err.empty()) {
		nvts_pid_ = hw::find_pid("devg-NVTS", "/tmp/v800_pidin.txt");
		if (nvts_pid_ <= 0)
			err = "no devg-NVTS";
	}
	if (err.empty())
		err = plan_dsp();
	if (err.empty()) {
		iom_pid_ = hw::find_pid("io-media-nvidia", "/tmp/v800_pidin.txt");
		if (iom_pid_ <= 0)
			err = "no io-media-nvidia";
	}
	if (err.empty())
		err = size_page_.find(iom_pid_);
	if (err.empty())
		err = gpu_.open();
	log_msg("v800: prepare: %s (%u DSP words planned)", err.empty() ? "ready" : err.c_str(),
	        (unsigned)plan_.size());
	prepared_ = err.empty();
	return err;
}

std::string Native::iom_on()
{
	std::string err = prepared_ ? size_page_.set(800) : "not prepared";
	log_msg("v800: io-media size check 800: %s", err.empty() ? "set" : err.c_str());
	return err;
}

std::string Native::dsp_on()
{
	if (!prepared_)
		return "not prepared";
	unsigned held = 0;
	dsp_on_ = true;
	std::string err = dsp_.paged_write(nvts_pid_, plan_, false, &held);
	if (!err.empty() && err.find(" holds ") != std::string::npos)
		dsp_on_ = false;   // the check failed: nothing was written
	log_msg("v800: dsp 800: %s (%u words, devg-NVTS stopped %u us)", err.empty() ? "written" : err.c_str(),
	        (unsigned)plan_.size(), held);
	return err;
}

// devg-NVMiniRM's private writable RAM scanned for the capture records with
// this pitch (hello13 rm_find).
std::string Native::rm_find(u32 pitch)
{
	if (rm_pid_ <= 0)
		rm_pid_ = hw::find_pid("devg-NVMiniRM", "/tmp/v800_pidin.txt");
	if (rm_pid_ <= 0)
		return "no devg-NVMiniRM";
	std::vector<hw::Seg> segs;
	std::string err = hw::as_maps(rm_pid_, segs);
	if (!err.empty())
		return err;
	recs_at_.clear();
	std::vector<u8> buf;
	for (const hw::Seg &g : segs) {
		if (!pure::rm_seg_ok(g.flags, g.size))
			continue;
		buf.assign((usize)g.size, 0);
		for (u64 off = 0; off < g.size; off += 65536) {   // a piece that can't be read stays 0
			usize n = (usize)std::min<u64>(65536, g.size - off);
			hw::as_read(rm_pid_, (u32)(g.vaddr + off), buf.data() + off, n);
		}
		for (u32 a : pure::rm_find_recs(buf.data(), buf.size(), (u32)g.vaddr, pitch))
			recs_at_.push_back(a);
	}
	if (recs_at_.size() > pure::kRecMax) {
		recs_at_.clear();
		return "more records than capture buffers: too unsure to write";
	}
	return recs_at_.empty() ? "no capture record found" : "";
}

std::string Native::rm_set(u32 from, u32 to, unsigned *n)
{
	*n = 0;
	std::string err;
	for (u32 a : recs_at_) {
		u32 w = 0;
		std::string e = hw::as_read32(rm_pid_, a + pure::kRecInW, &w);
		if (e.empty() && w == from) {
			e = hw::as_write32(rm_pid_, a + pure::kRecInW, to);
			if (e.empty())
				(*n)++;
		}
		if (!e.empty() && err.empty())
			err = hex32(a) + ": " + e;
	}
	return err;
}

std::string Native::size_in_on()
{
	if (!prepared_)
		return "not prepared";
	u32 w[hw::kPmeWords];
	gpu_.dump(w);
	unsigned t0 = log_ms();
	std::string err = rm_find(w[(kPmePitch - hw::kPmeFirst) / 4]);
	unsigned n = 0;
	if (err.empty()) {
		rm_on_ = true;
		rewrites_ = 0;
		err = rm_set(720, 800, &n);
		if (err.empty() && n == 0)
			err = "no record held 720";
	}
	log_msg("v800: SIZE_IN 800: %u of %u record(s) set in %u ms%s%s", n, (unsigned)recs_at_.size(),
	        log_ms() - t0, err.empty() ? "" : ": ", err.c_str());
	return err;
}

void Native::hold()
{
	if (!rm_on_ || paused_)
		return;
	unsigned n = 0;
	rm_set(720, 800, &n);
	if (n > 0 && rewrites_++ < 5)
		log_msg("v800: %u capture record(s) were back at 720 (io-media sent SIZE_IN again?): 800 again", n);
}

// The HMI's rear camera captures the ADV7180 input through the same records:
// at 800 its 720-sample line is squeezed and the right part is garbage.
void Native::pause_size_in()
{
	if (!rm_on_ || paused_.exchange(true))
		return;
	unsigned n = 0;
	std::string err = rm_set(800, 720, &n);
	log_msg("v800: rear camera: SIZE_IN 720 for it (%u record(s)), held off%s%s", n, err.empty() ? "" : "; ",
	        err.c_str());
}

void Native::resume_size_in()
{
	if (!paused_.exchange(false) || !rm_on_)
		return;
	unsigned n = 0;
	std::string err = rm_set(720, 800, &n);
	log_msg("v800: after the rear camera: SIZE_IN 800 again (%u record(s))%s%s", n, err.empty() ? "" : "; ",
	        err.c_str());
}

int Native::set_rect(Player *p, Rect r)
{
	iom_video_props props = {};
	props.flags = r == Rect::Auto ? 1 : 0;
	if (r != Rect::Auto) {
		std::memcpy(props.src, kSrcWhole, sizeof(props.src));
		std::memcpy(props.dst, kDstInset, sizeof(props.dst));
		rect_custom_ = true;
	}
	int rc;
	if (p != nullptr) {
		rc = p->set_video_props(props);
	} else {
		struct iom g;
		char name[48];
		std::snprintf(name, sizeof(name), "v800_rect_%d", (int)getpid());
		rc = iom_create(&g, name);
		if (rc == EOK) {
			rc = iom_set_video_props(&g, &props);
			iom_close(&g);
		}
	}
	if (r == Rect::Auto && rc == EOK)
		rect_custom_ = false;
	log_msg("v800: picture rectangle %s (src %d,%d-%d,%d -> dst %d,%d-%d,%d)%s: %s", r == Rect::Auto ? "auto" : "inset",
	        (int)props.src[0], (int)props.src[1], (int)props.src[2], (int)props.src[3], (int)props.dst[0],
	        (int)props.dst[1], (int)props.dst[2], (int)props.dst[3], p != nullptr ? "" : " through own graph",
	        rc == EOK ? "set" : std::strerror(rc));
	return rc;
}

// io-media's renderer is one for every graph: our rectangle would stay for
// the HMI's own video.
void Native::rect_restore()
{
	if (rect_custom_)
		set_rect(nullptr, Rect::Auto);
}

bool Native::any_on() const
{
	return dsp_on_ || rm_on_ || rect_custom_ || size_page_.active();
}

void Native::revert()
{
	hw::resume_nvts();
	if (!any_on())
		return;
	rect_restore();
	paused_ = false;
	if (rm_on_.exchange(false)) {
		unsigned n = 0;
		std::string err = rm_set(800, 720, &n);
		log_msg("v800: SIZE_IN back: %u record(s) at 720%s%s", n, err.empty() ? "" : "; ", err.c_str());
		if (!err.empty())
			rm_on_ = true;
	}
	if (dsp_on_.exchange(false)) {
		unsigned held = 0;
		std::string err = dsp_.paged_write(nvts_pid_, plan_, true, &held);
		log_msg("v800: dsp back: %s (%u words, devg-NVTS stopped %u us)", err.empty() ? "720" : err.c_str(),
		        (unsigned)plan_.size(), held);
		if (!err.empty())
			dsp_on_ = true;
	}
	std::string err = size_page_.revert();
	if (!err.empty())
		log_msg("v800: io-media size check back: %s", err.c_str());
	if (any_on())
		log_msg("v800: NOT everything is back (see above): restart the MMI");
}

} // namespace v800
