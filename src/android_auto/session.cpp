// session.cpp - see session.h.
#include "session.h"
#include "navstatus.h"
#include "types.h"

#include <cstdio>
#include <cstring>

extern "C" {
#include "log.h"
}

#include "pb.h"

namespace aa {

namespace {

// control channel (ControlMessageType.proto)
enum : u16 {
	kVersionRequest = 1,
	kVersionResponse = 2,
	kEncapsulatedSsl = 3,
	kAuthComplete = 4,
	kServiceDiscoveryRequest = 5,
	kServiceDiscoveryResponse = 6,
	kChannelOpenRequest = 7,
	kChannelOpenResponse = 8,
	kChannelCloseNotification = 9,
	kPingRequest = 11,
	kPingResponse = 12,
	kNavFocusRequest = 13,
	kNavFocusNotification = 14,
	kByeByeRequest = 15,
	kByeByeResponse = 16,
	kVoiceSessionNotification = 17,
	kAudioFocusRequest = 18,
	kAudioFocusNotification = 19,
	kBatteryStatusNotification = 23,
	kCallAvailabilityStatus = 24,
};

// media sink channels (MediaMessageId.proto)
enum : u16 {
	kMediaData = 0x0000,         // u64 BE timestamp + data
	kMediaCodecConfig = 0x0001,  // data
	kMediaSetup = 0x8000,
	kMediaStart = 0x8001,
	kMediaStop = 0x8002,
	kMediaConfig = 0x8003,
	kMediaAck = 0x8004,
	kMicRequest = 0x8005,
	kMicResponse = 0x8006,
	kVideoFocusRequest = 0x8007,
	kVideoFocusNotification = 0x8008,
};

// sensor channel (SensorMessageId.proto)
enum : u16 {
	kSensorRequest = 0x8001,
	kSensorResponse = 0x8002,
	kSensorBatch = 0x8003,
};

// input channel (InputMessageId.proto)
enum : u16 {
	kInputReport = 0x8001,
	kKeyBindingRequest = 0x8002,
	kKeyBindingResponse = 0x8003,
};

// SensorType.proto
constexpr unsigned kSensorLocation = 1;
constexpr unsigned kSensorNightMode = 10;
constexpr unsigned kSensorDrivingStatus = 13;

// MediaCodecType.proto / VideoCodecResolutionType / VideoFrameRateType /
// AudioStreamType
constexpr unsigned kCodecPcm = 1;
constexpr unsigned kCodecH264Bp = 3;
constexpr unsigned kFps30 = 2;
constexpr unsigned kAudioGuidance = 1;
constexpr unsigned kAudioSystem = 2;
constexpr unsigned kAudioMedia = 3;

// KeyCode.proto: what the MMI could send one day (main knob, its push,
// the buttons around it).
const std::vector<i32> kKeycodes = {
	3,       // HOME
	4,       // BACK
	19, 20, 21, 22, 23,  // DPAD up / down / left / right / center
	84,      // SEARCH (voice)
	85, 87, 88,  // MEDIA play-pause / next / previous
	65536,   // ROTARY_CONTROLLER
};

constexpr unsigned kPongWarnMs = 10000;
constexpr unsigned kNavPositionLogMs = 5000;   // turn-by-turn position: at most one line per 5 s

// Encrypted frames before our TLS handshake ended come from the phone's
// previous session on the same accessory link (it kept sending after ours
// failed). They are dropped; the handshake gets this long from the first
// of them before the session fails.
constexpr unsigned kStaleWaitMs = 8000;
// After a record would not authenticate (USB packets lost below us): how
// many records the next good one may be past it, how many frames may
// fail to decrypt before we give up, and for how long.
constexpr unsigned kMaxLostRecords = 16;
constexpr unsigned kRecoverTries = 6;
constexpr unsigned kRecoverMs = 3000;
// A frame begun and not complete after this long has lost its end: the
// phone waits for the ack of a video frame we never got whole, so nothing
// comes to fill it. A frame takes a few ms on the bus.
constexpr unsigned kPartialMs = 500;

u16 be16(const u8 *p)
{
	return (u16)(p[0] << 8 | p[1]);
}

u64 be64(const u8 *p)
{
	u64 v = 0;
	for (int i = 0; i < 8; i++)
		v = v << 8 | p[i];
	return v;
}

const char *channel_name(u8 ch)
{
	switch (ch) {
	case kChControl:       return "control";
	case kChInput:         return "input";
	case kChSensor:        return "sensor";
	case kChVideo:         return "video";
	case kChMediaAudio:    return "media audio";
	case kChGuidanceAudio: return "guidance audio";
	case kChSystemAudio:   return "system audio";
	case kChMic:           return "microphone";
	case kChNavStatus:     return "navigation status";
	}
	return "?";
}

int audio_index(u8 ch)
{
	switch (ch) {
	case kChMediaAudio:    return 0;
	case kChGuidanceAudio: return 1;
	case kChSystemAudio:   return 2;
	}
	return -1;
}

pb::Writer audio_sink(unsigned type, unsigned rate, unsigned channels)
{
	pb::Writer conf, sink;
	conf.u(1, rate).u(2, 16).u(3, channels);           // AudioConfiguration
	sink.u(1, kCodecPcm).u(2, type).msg(3, conf).b(5, true);
	return sink;
}

pb::Writer service(unsigned id, unsigned field, const pb::Writer &body)
{
	pb::Writer s;
	s.u(1, id).msg(field, body);
	return s;
}

} // namespace

const char *phase_name(Phase p)
{
	switch (p) {
	case Phase::Idle:      return "idle";
	case Phase::Version:   return "version";
	case Phase::Handshake: return "TLS handshake";
	case Phase::Discovery: return "service discovery";
	case Phase::Running:   return "running";
	case Phase::Ended:     return "ended";
	case Phase::Failed:    return "failed";
	}
	return "?";
}

Session::Session(const Config &cfg, Host &host) : cfg_(cfg), host_(host)
{
	for (i32 &s : media_session_)
		s = -1;
}

void Session::set_phase(Phase p, const std::string &detail)
{
	phase_ = p;
	log_msg("aa: phase %s%s%s", phase_name(p), detail.empty() ? "" : ": ", detail.c_str());
	host_.phase(p, detail);
}

void Session::fail(const std::string &why)
{
	if (phase_ == Phase::Failed)
		return;
	stats_.error = why;
	set_phase(Phase::Failed, why);
}

bool Session::channel_known(u8 ch) const
{
	switch (ch) {
	case kChInput:
	case kChSensor:
	case kChVideo:
	case kChMic:
		return true;
	case kChMediaAudio:
	case kChGuidanceAudio:
		return cfg_.audio && cfg_.audio_media;
	case kChSystemAudio:
		return cfg_.audio;
	case kChNavStatus:
		return cfg_.nav_status;
	}
	return false;
}

// --- out -----------------------------------------------------------------

void Session::send_msg(u8 ch, u8 flags, u16 id, const u8 *body, usize n)
{
	std::vector<u8> plain;
	plain.reserve(2 + n);
	plain.push_back((u8)(id >> 8));
	plain.push_back((u8)id);
	plain.insert(plain.end(), body, body + n);

	std::vector<u8> out, rec;
	usize total = plain.size();
	for (usize off = 0; off < total || total == 0;) {
		usize len = total - off < aap::kMaxFramePlain ? total - off : aap::kMaxFramePlain;
		u8 type = (off == 0 ? aap::kFirst : 0) | (off + len == total ? aap::kLast : 0);
		const u8 *payload = plain.data() + off;
		usize size = len;
		if (flags & aap::kEncrypted) {
			rec.clear();
			if (!tls_.encrypt(payload, len, rec)) {
				fail(tls_.error());
				return;
			}
			payload = rec.data();
			size = rec.size();
		}
		aap::put_frame(out, ch, (u8)(flags | type), (u32)total, payload, size);
		off += len;
		if (total == 0)
			break;
	}
	stats_.tx_bytes += out.size();
	host_.send(out.data(), out.size());
}

unsigned video_resolution(unsigned w, unsigned h)
{
	static const unsigned sizes[][2] = {{800, 480}, {1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
	for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++)
		if (sizes[i][0] == w && sizes[i][1] == h)
			return i + 1;
	return 0;
}

std::vector<u8> Session::discovery_response() const
{
	pb::Writer r;

	// video: H.264 Baseline at 30 fps (MediaSinkService, VideoConfiguration)
	unsigned res = video_resolution(cfg_.video_w, cfg_.video_h);
	unsigned vw = res ? cfg_.video_w : 800, vh = res ? cfg_.video_h : 480;
	pb::Writer vconf, video;
	vconf.u(1, res ? res : 1).u(2, kFps30).u(3, cfg_.margin_w).u(4, cfg_.margin_h).u(5, cfg_.dpi);
	if (cfg_.pixel_aspect_e4)
		vconf.u(8, cfg_.pixel_aspect_e4);
	if (cfg_.ui_config) {
		// UiConfig { margins = 1: Insets { bottom = 2, right = 4 } }
		pb::Writer insets, ui;
		insets.u(2, cfg_.margin_h).u(4, cfg_.margin_w);
		ui.msg(1, insets);
		vconf.msg(11, ui);
	}
	video.u(1, kCodecH264Bp).msg(4, vconf).b(5, true);
	r.msg(1, service(kChVideo, 3, video));

	if (cfg_.audio && cfg_.audio_media) {
		r.msg(1, service(kChMediaAudio, 3, audio_sink(kAudioMedia, 48000, 2)));
		r.msg(1, service(kChGuidanceAudio, 3, audio_sink(kAudioGuidance, 16000, 1)));
	}
	if (cfg_.audio)
		r.msg(1, service(kChSystemAudio, 3, audio_sink(kAudioSystem, 16000, 1)));

	// microphone (MediaSourceService: PCM 16 kHz mono). Android Auto ends
	// the session with "No audio/mic" without one. We send no mic data.
	pb::Writer mconf, mic;
	mconf.u(1, 16000).u(2, 16).u(3, 1);
	mic.u(1, kCodecPcm).msg(2, mconf).b(3, false);
	r.msg(1, service(kChMic, 5, mic));

	// sensors (SensorSourceService: repeated Sensor{sensor_type})
	pb::Writer sensors, s1, s2, s3;
	s1.u(1, kSensorDrivingStatus);
	s2.u(1, kSensorNightMode);
	sensors.msg(1, s1).msg(1, s2);
	if (cfg_.location) {
		s3.u(1, kSensorLocation);
		sensors.msg(1, s3);
	}
	r.msg(1, service(kChSensor, 2, sensors));

	// turn-by-turn data for a cluster (NavigationStatusService: minimum
	// interval, type ENUM = data, no pictures)
	if (cfg_.nav_status) {
		pb::Writer nav;
		nav.i(1, cfg_.nav_interval_ms).u(2, nav::kTypeEnum);
		r.msg(1, service(kChNavStatus, 8, nav));
	}

	// input (InputSourceService: keycodes, a touch screen the size of the video)
	pb::Writer input, touch;
	touch.u(1, vw).u(2, vh);
	input.packed(1, kKeycodes).msg(2, touch);
	r.msg(1, service(kChInput, 4, input));

	// who we are: the deprecated top-level fields for older phones,
	// HeadUnitInfo (17) for newer ones
	r.s(2, "Audi").s(3, "MMI 3G+").s(4, "2012").s(5, "0001");
	r.u(6, 0);                                      // DRIVER_POSITION_LEFT
	r.s(7, "mmi3g").s(8, "android_auto").s(9, "1").s(10, "0.1");
	r.b(11, false);
	r.s(14, cfg_.display_name);
	pb::Writer ping, conn, info;
	ping.u(1, 3000).u(2, cfg_.ping_ms).u(3, 200).u(4, 5);   // PingConfiguration
	conn.msg(1, ping);
	r.msg(16, conn);
	info.s(1, "Audi").s(2, "MMI 3G+").s(3, "2012").s(4, "0001")
	    .s(5, "mmi3g").s(6, "android_auto").s(7, "1").s(8, "0.1");
	r.msg(17, info);
	return r.buf;
}

// --- in ------------------------------------------------------------------

bool Session::start(const std::string &cert_pem, const std::string &key_pem)
{
	std::string err;
	if (!tls_.init(cert_pem, key_pem, &err, cfg_.tls_chacha_only)) {
		fail("TLS setup: " + err);
		return false;
	}
	u8 v[4] = {(u8)(cfg_.version_major >> 8), (u8)cfg_.version_major,
	                (u8)(cfg_.version_minor >> 8), (u8)cfg_.version_minor};
	char detail[48];
	std::snprintf(detail, sizeof(detail), "asked for protocol %u.%u", cfg_.version_major,
	              cfg_.version_minor);
	set_phase(Phase::Version, detail);
	send_msg(kChControl, 0, kVersionRequest, v, sizeof(v));
	return phase_ != Phase::Failed;
}

void Session::rx(const u8 *p, usize n)
{
	if (phase_ == Phase::Failed || phase_ == Phase::Idle)
		return;
	stats_.rx_bytes += n;
	rx_ring_n_[rx_ring_pos_] = (u32)n;
	rx_ring_ms_[rx_ring_pos_] = host_.now_ms();
	rx_ring_pos_ = (rx_ring_pos_ + 1) % kRxRing;
	feed(p, n);
}

void Session::feed(const u8 *p, usize n)
{
	u64 frames = stats_.rx_frames;
	auto r = decoder_.feed(p, n, [this](const aap::Frame &f) {
		if (phase_ != Phase::Failed)
			on_frame(f);
	});
	if (phase_ == Phase::Failed)
		return;
	if (r == aap::Decoder::Result::Bad) {
		fail("framing: a frame larger than the protocol allows (stream out of step)");
		return;
	}
	if (decoder_.take_slip() && !recovering_) {
		log_msg("aa: a frame header out of step (bytes lost below us), looking for the next frame");
		begin_recovery();
	}
	if (decoder_.pending() == 0) {
		partial_ = false;
	} else if (!partial_ || stats_.rx_frames != frames) {
		partial_ = true;
		partial_since_ = host_.now_ms();
	}
}

void Session::log_decrypt_fail(const aap::Frame &f)
{
	char hx[64], nx[40], ring[160];
	usize hp = 0, np = 0, rp = 0;
	usize show = f.size < 16 ? f.size : 16;
	for (usize i = 0; i < show && hp + 3 < sizeof(hx); i++)
		hp += (usize)std::snprintf(hx + hp, sizeof(hx) - hp, "%s%02x", i ? " " : "",
		                           (unsigned)f.payload[i]);
	hx[hp] = 0;
	usize nshow = f.after_n < 8 ? f.after_n : 8;
	for (usize i = 0; i < nshow && np + 3 < sizeof(nx); i++)
		np += (usize)std::snprintf(nx + np, sizeof(nx) - np, "%s%02x", i ? " " : "",
		                           (unsigned)f.after[i]);
	nx[np] = 0;
	// oldest first: size@ms-before-now
	unsigned now = host_.now_ms();
	for (unsigned k = 0; k < kRxRing && rp + 16 < sizeof(ring); k++) {
		unsigned i = (rx_ring_pos_ + k) % kRxRing;
		if (rx_ring_n_[i] == 0)
			continue;
		rp += (usize)std::snprintf(ring + rp, sizeof(ring) - rp, "%s%u@-%u",
		                           rp ? " " : "", (unsigned)rx_ring_n_[i], now - rx_ring_ms_[i]);
	}
	ring[rp] = 0;
	int next = aap::plausible_header(f.after, f.after_n);
	log_msg("aa: TLS decrypt fail ch=%u flags=0x%02x size=%zu total=%u rx_frames=%llu "
	        "in_pending=%zu head=[%s]: %s",
	        (unsigned)f.channel, (unsigned)f.flags, f.size, (unsigned)f.total,
	        (unsigned long long)stats_.rx_frames, tls_.in_pending(), hx, tls_.error().c_str());
	log_msg("aa:   next %zu byte(s) [%s]: %s; last reads (bytes@ms ago) %s", f.after_n, nx,
	        next < 0 ? "too few to judge" : next ? "a plausible frame header (damaged in place)"
	                                             : "no frame header (bytes lost, stream slipped)",
	        ring);
}

void Session::on_frame(const aap::Frame &f)
{
	stats_.rx_frames++;
	const u8 *plain = f.payload;
	usize n = f.size;
	if (f.flags & aap::kEncrypted) {
		if (!tls_.done()) {
			if (stale_frames_ == 0) {
				stale_since_ = host_.now_ms();
				log_msg("aa: encrypted frame (ch %u, %zu bytes) before our TLS handshake ended: "
				        "left over from the phone's previous session, dropping such frames for "
				        "up to %u ms", (unsigned)f.channel, f.size, kStaleWaitMs);
			}
			stale_frames_++;
			stale_bytes_ += f.size;
			return;
		}
		plain_.clear();
		if (decoder_.take_slip() && !recovering_) {
			log_msg("aa: a frame header out of step (bytes lost below us), looking for the "
			        "next frame");
			begin_recovery();
		}
		if (recovering_) {
			unsigned lost = 0;
			if (!tls_.decrypt_lost(f.payload, f.size, plain_, kMaxLostRecords, &lost)) {
				if (++recover_tries_ >= kRecoverTries) {
					give_up_recovery("no record authenticated after the loss");
					return;
				}
				tls_.undo_alert();
				decoder_.resync();
				return;
			}
			end_recovery(lost);
		} else if (!tls_.decrypt(f.payload, f.size, plain_)) {
			log_decrypt_fail(f);
			// Bytes lost below us (the USB host controller drops whole
			// packets under load): skip the record and get back in step
			// instead of ending the session.
			tls_.undo_alert();
			begin_recovery();
			decoder_.resync();
			return;
		}
		plain = plain_.data();
		n = plain_.size();
	}
	switch (assembler_.add(f.channel, f.flags, plain, n)) {
	case aap::Assembler::Result::Partial:
		return;
	case aap::Assembler::Result::Bad:
		log_msg("aa: channel %u: frame flags 0x%02x out of order or message too big, dropped",
		        f.channel, f.flags);
		return;
	case aap::Assembler::Result::Done:
		on_message(f.channel, f.flags, assembler_.message(f.channel));
		return;
	}
}

void Session::begin_recovery()
{
	recovering_ = true;
	recover_t0_ = host_.now_ms();
	recover_tries_ = 0;
	recover_skipped0_ = decoder_.skipped();
	// The lost record may be any channel's fragment.
	assembler_.reset();
	// Get the phone sending again. It keeps one video frame unacked at most
	// (max_unacked 1): if the lost record was video, its ack never comes and
	// the video stops. With a frame here still to be acked it can't have
	// been. An ack too many only lets the phone send one frame early.
	if (stats_.video_started && media_session_[kChVideo] >= 0 && host_unacked_ == 0 && acks_due_ == 0)
		ack_media(kChVideo);
	// The decoder lacks what was lost until an IDR; and with a still
	// picture this is what makes the phone send a frame at all.
	request_idr();
}

void Session::end_recovery(unsigned lost)
{
	recovering_ = false;
	stats_.recoveries++;
	stats_.records_lost += lost;
	log_msg("aa: back in step after lost USB data in %u ms: %u record(s) skipped (the bad one "
	        "included), %llu byte(s) thrown away, %u frame(s) failed on the way; "
	        "%u recoveries this session", host_.now_ms() - recover_t0_, lost,
	        (unsigned long long)(decoder_.skipped() - recover_skipped0_), recover_tries_,
	        stats_.recoveries);
	// More was lost after begin_recovery()'s IDR request, maybe that IDR.
	if (recover_tries_ > 0)
		request_idr();
}

void Session::give_up_recovery(const char *why)
{
	recovering_ = false;
	// Pass mbedTLS's fatal alert on (one encrypted control frame): it may
	// make the phone drop the link sooner.
	const std::vector<u8> &alert = tls_.alert();
	if (!alert.empty()) {
		std::vector<u8> out;
		aap::put_frame(out, kChControl, aap::kEncrypted | aap::kFirst | aap::kLast, 0,
		               alert.data(), alert.size());
		stats_.tx_bytes += out.size();
		host_.send(out.data(), out.size());
		alert_sent_ = true;
		log_msg("aa: TLS alert (%zu bytes) sent to the phone", alert.size());
	}
	char buf[200];
	std::snprintf(buf, sizeof(buf), "lost USB data: %s (%u frame(s) tried, %llu byte(s) thrown "
	              "away, %u ms); %s", why, recover_tries_,
	              (unsigned long long)(decoder_.skipped() - recover_skipped0_),
	              host_.now_ms() - recover_t0_, tls_.error().c_str());
	fail(buf);
}

void Session::on_message(u8 ch, u8 flags, const std::vector<u8> &m)
{
	u16 id;
	if (!aap::message_id(m, id)) {
		log_msg("aa: channel %u: message of %zu bytes, no id", ch, m.size());
		return;
	}
	const u8 *p = m.data() + 2;
	usize n = m.size() - 2;
	if (ch == kChControl) {
		on_control(id, p, n);
		return;
	}
	if ((flags & aap::kControl) && id == kChannelOpenRequest) {
		on_channel_open(ch, p, n);
		return;
	}
	if (!channel_known(ch)) {
		log_unknown(ch, id, n);
		return;
	}
	if (ch == kChSensor)
		on_sensor(id, p, n);
	else if (ch == kChInput)
		on_input(id, p, n);
	else if (ch == kChNavStatus)
		on_nav(id, p, n);
	else
		on_media(ch, id, p, n);
}

void Session::log_unknown(u8 ch, u16 id, usize n)
{
	stats_.unknown++;
	log_msg("aa: channel %u (%s): message 0x%04x, %zu bytes, not handled", ch, channel_name(ch), id, n);
}

void Session::on_control(u16 id, const u8 *p, usize n)
{
	u64 v = 0;
	pb::Writer w;

	switch (id) {
	case kVersionResponse: {
		if (n < 6) {
			fail("VERSION_RESPONSE too short");
			return;
		}
		unsigned major = be16(p), minor = be16(p + 2);
		i16 status = (i16)be16(p + 4);
		log_msg("aa: VERSION_RESPONSE %u.%u status %d", major, minor, status);
		// Phones answer non-zero statuses on sessions that work; only -1
		// (STATUS_NO_COMPATIBLE_VERSION) refuses (open-headunit's
		// AapVersionNegotiation.kt). Anything else: try TLS.
		if (status == -1) {
			fail("the phone refused protocol version " + std::to_string(cfg_.version_major) + "." +
			     std::to_string(cfg_.version_minor));
			return;
		}
		set_phase(Phase::Handshake, "phone speaks " + std::to_string(major) + "." + std::to_string(minor));
		handshake_t0_ = host_.now_ms();
		on_handshake(nullptr, 0);
		return;
	}
	case kEncapsulatedSsl:
		if (phase_ != Phase::Handshake) {
			log_msg("aa: TLS bytes outside the handshake (%zu), ignored", n);
			return;
		}
		on_handshake(p, n);
		return;
	case kServiceDiscoveryRequest: {
		stats_.phone = std::string(pb::get_str(p, n, 5));
		stats_.label = std::string(pb::get_str(p, n, 4));
		log_msg("aa: SERVICE_DISCOVERY_REQUEST from \"%s\" (label \"%s\"), %zu bytes",
		        stats_.phone.c_str(), stats_.label.c_str(), n);
		send_msg(kChControl, aap::kEncrypted, kServiceDiscoveryResponse, discovery_response());
		set_phase(Phase::Running, stats_.phone.empty() ? "services sent" : stats_.phone);
		last_ping_ = last_pong_ = host_.now_ms();
		return;
	}
	case kPingRequest:
		pb::get_u(p, n, 1, v);
		w.i(1, (i64)v);
		send_msg(kChControl, 0, kPingResponse, w.buf);    // plain, as aasdk
		stats_.pings_answered++;
		return;
	case kPingResponse:
		stats_.pongs++;
		last_pong_ = host_.now_ms();
		pong_warned_ = false;
		if (pb::get_u(p, n, 1, v))
			stats_.last_rtt_ms = (unsigned)(host_.now_ms() - (unsigned)v);
		return;
	case kAudioFocusRequest: {
		pb::get_u(p, n, 1, v);
		// RELEASE (4) -> LOSS (3), anything else -> GAIN (1), as openauto
		unsigned state = v == 4 ? 3 : 1;
		log_msg("aa: AUDIO_FOCUS_REQUEST type %u -> state %u", (unsigned)v, state);
		w.u(1, state).b(2, false);
		send_msg(kChControl, aap::kEncrypted, kAudioFocusNotification, w.buf);
		return;
	}
	case kNavFocusRequest:
		pb::get_u(p, n, 1, v);
		log_msg("aa: NAV_FOCUS_REQUEST type %u -> projected", (unsigned)v);
		w.u(1, 2);                                       // NAV_FOCUS_PROJECTED
		send_msg(kChControl, aap::kEncrypted, kNavFocusNotification, w.buf);
		return;
	case kByeByeRequest:
		pb::get_u(p, n, 1, v);
		log_msg("aa: BYEBYE_REQUEST reason %u", (unsigned)v);
		send_msg(kChControl, aap::kEncrypted, kByeByeResponse, nullptr, 0);
		set_phase(Phase::Ended, "the phone ended the session");
		return;
	case kByeByeResponse:
		set_phase(Phase::Ended, "bye-bye answered");
		return;
	case kChannelCloseNotification:
	case kVoiceSessionNotification:
	case kBatteryStatusNotification:
	case kCallAvailabilityStatus:
		log_msg("aa: control message %u (%zu bytes)", id, n);
		return;
	}
	log_unknown(kChControl, id, n);
}

void Session::on_handshake(const u8 *p, usize n)
{
	std::vector<u8> out;
	Tls::Step step = tls_.handshake(p, n, out);
	if (!out.empty())
		send_msg(kChControl, 0, kEncapsulatedSsl, out);
	if (step == Tls::Step::Failed) {
		fail("TLS " + tls_.error());
		return;
	}
	if (step == Tls::Step::Done) {
		stats_.handshake_ms = host_.now_ms() - handshake_t0_;
		stats_.suite = tls_.suite();
		log_msg("aa: TLS up in %u ms: %s", stats_.handshake_ms, stats_.suite.c_str());
		if (stale_frames_ > 0)
			log_msg("aa:   %u stale frame(s), %zu bytes, from the phone's previous session dropped",
			        stale_frames_, stale_bytes_);
		// From here on every phone frame is encrypted: a frame header
		// that makes no sense means lost bytes, and the decoder resyncs.
		decoder_.set_resync_on_bad(true);
		pb::Writer w;
		w.i(1, 0);                                       // STATUS_SUCCESS
		send_msg(kChControl, 0, kAuthComplete, w.buf);
		set_phase(Phase::Discovery, stats_.suite);
	}
}

void Session::on_channel_open(u8 ch, const u8 *p, usize n)
{
	u64 prio = 0, svc = 0;
	pb::get_u(p, n, 1, prio);
	pb::get_u(p, n, 2, svc);
	bool ok = channel_known(ch);
	log_msg("aa: CHANNEL_OPEN_REQUEST channel %u (%s) service %u priority %d: %s", ch,
	        channel_name(ch), (unsigned)svc, (int)pb::unzigzag(prio), ok ? "ok" : "refused");   // sint32
	pb::Writer w;
	w.i(1, ok ? 0 : -5);                                 // SUCCESS / INVALID_CHANNEL
	send_msg(ch, aap::kEncrypted | aap::kControl, kChannelOpenResponse, w.buf);
	if (ok)
		stats_.open_channels |= 1u << ch;
}

void Session::send_video_focus(u64 mode, bool unsolicited)
{
	pb::Writer w;
	w.u(1, mode).b(2, unsolicited);                      // VideoFocusMode: 1 projected, 2 native
	send_msg(kChVideo, aap::kEncrypted, kVideoFocusNotification, w.buf);
}

void Session::request_idr()
{
	if (phase_ != Phase::Running || !(stats_.open_channels & (1u << kChVideo)))
		return;
	log_msg("aa: asking for an IDR: video focus native, then projected");
	send_video_focus(2, true);
	send_video_focus(1, true);
}

void Session::ack_video()
{
	if (host_unacked_ == 0)
		return;
	host_unacked_--;
	ack_media(kChVideo);
}

void Session::ack_media(u8 ch)
{
	pb::Writer w;
	w.i(1, media_session_[ch]).u(2, 1);
	send_msg(ch, aap::kEncrypted, kMediaAck, w.buf);
}

void Session::on_media(u8 ch, u16 id, const u8 *p, usize n)
{
	u64 v = 0, idx = 0;
	pb::Writer w;
	int ai = audio_index(ch);

	switch (id) {
	case kMediaSetup:
		pb::get_u(p, n, 1, v);
		log_msg("aa: %s SETUP codec %u -> ready, 1 unacked", channel_name(ch), (unsigned)v);
		w.u(1, 2).u(2, 1).u(3, 0);                       // STATUS_READY, max_unacked 1, config 0
		send_msg(ch, aap::kEncrypted, kMediaConfig, w.buf);
		if (ch == kChVideo)
			send_video_focus();
		return;
	case kMediaStart:
		pb::get_u(p, n, 1, v);
		pb::get_u(p, n, 2, idx);
		media_session_[ch] = (i32)v;
		if (ch == kChVideo) {
			stats_.video_session = (i32)v;
			host_unacked_ = 0;   // a new session: the old frames' acks are not wanted
		}
		log_msg("aa: %s START session %d config %u", channel_name(ch), (int)(i32)v, (unsigned)idx);
		return;
	case kMediaStop:
		log_msg("aa: %s STOP", channel_name(ch));
		return;
	case kMediaCodecConfig:
	case kMediaData: {
		u64 ts = 0;
		if (id == kMediaData) {
			if (n < 8) {
				log_msg("aa: %s data message of %zu bytes, too short", channel_name(ch), n);
				return;
			}
			ts = be64(p);
			p += 8;
			n -= 8;
		}
		if (ch == kChVideo) {
			bool config = id == kMediaCodecConfig;
			if (config) {
				stats_.video_configs++;
				log_msg("aa: video codec config, %zu bytes", n);
			} else {
				if (!stats_.video_started)
					log_msg("aa: first video frame, %zu bytes", n);
				stats_.video_started = true;
				stats_.video_frames++;
			}
			stats_.video_bytes += n;
			host_.video(p, n, ts, config);
			if (!config && cfg_.video_ack_by_host) {
				host_unacked_++;
				return;
			}
			if (!config && cfg_.video_fps > 0) {
				video_frame_in(ts);
				return;
			}
		} else if (ai >= 0) {
			stats_.audio_bytes[ai] += n;
			host_.audio(ch, p, n);
		}
		ack_media(ch);
		return;
	}
	case kMicRequest:                                     // MicrophoneRequest
		pb::get_u(p, n, 1, v);
		log_msg("aa: MICROPHONE_REQUEST %s -> ok (no mic data)", v ? "open" : "close");
		w.u(1, 0);                                        // MicrophoneResponse: status OK
		if (media_session_[ch] >= 0)
			w.u(2, (u64)media_session_[ch]);
		send_msg(ch, aap::kEncrypted, kMicResponse, w.buf);
		return;
	case kVideoFocusRequest:
		pb::get_u(p, n, 2, v);
		pb::get_u(p, n, 3, idx);
		log_msg("aa: VIDEO_FOCUS_REQUEST mode %u reason %u -> projected", (unsigned)v, (unsigned)idx);
		send_video_focus();
		return;
	}
	log_unknown(ch, id, n);
}

// A video frame came: its ack is due one frame period after the last one
// (or now, if the phone was slower than that). Acks are never saved up: a
// phone that paused gets no burst of quick acks afterwards.
void Session::video_frame_in(u64 ts_us)
{
	u64 now = (u64)host_.now_ms() * 1000;
	i64 age = (i64)(now / 1000) - (i64)(ts_us / 1000);
	if (ts_us != 0) {
		if (!age_known_ || age < age_min_) {
			age_min_ = age;
			age_known_ = true;
		}
		stats_.age_ms = (unsigned)(age - age_min_);
		if (stats_.age_ms > stats_.age_ms_max)
			stats_.age_ms_max = stats_.age_ms;
	}
	u64 period = 1000000 / cfg_.video_fps;
	if (acks_due_ == 0) {
		u64 due = next_ack_us_ + period;    // after the last ack sent
		next_ack_us_ = due > now ? due : now;
		held_since_us_ = now;
	}
	acks_due_++;
	send_due_acks();
}

void Session::send_due_acks()
{
	if (acks_due_ == 0)
		return;
	u64 now = (u64)host_.now_ms() * 1000;
	if (now < next_ack_us_)
		return;
	unsigned waited = (unsigned)((now - held_since_us_) / 1000);
	if (waited > 0) {
		stats_.acks_held++;
		stats_.ack_wait_ms_sum += waited;
		if (waited > stats_.ack_wait_ms_max)
			stats_.ack_wait_ms_max = waited;
	}
	ack_media(kChVideo);
	acks_due_--;
	// next_ack_us_ stays the nominal time of this ack, so a late tick
	// doesn't lower the rate. More than one frame without its ack (the
	// phone sent past max unacked): the next one a period later.
	if (acks_due_ > 0) {
		held_since_us_ = now;
		next_ack_us_ += 1000000 / cfg_.video_fps;
	}
}

unsigned Session::ms_to_next(unsigned limit) const
{
	if (acks_due_ == 0)
		return limit;
	u64 now = (u64)host_.now_ms() * 1000;
	if (now >= next_ack_us_)
		return 0;
	u64 ms = (next_ack_us_ - now + 999) / 1000;
	return ms < limit ? (unsigned)ms : limit;
}

void Session::on_sensor(u16 id, const u8 *p, usize n)
{
	if (id != kSensorRequest) {
		log_unknown(kChSensor, id, n);
		return;
	}
	u64 type = 0, period = 0;
	pb::get_u(p, n, 1, type);
	pb::get_u(p, n, 2, period);
	bool ok = type == kSensorDrivingStatus || type == kSensorNightMode ||
	          (type == kSensorLocation && cfg_.location);
	log_msg("aa: SENSOR_REQUEST type %u every %u ms: %s", (unsigned)type, (unsigned)period,
	        ok ? "ok" : "not offered");
	pb::Writer w;
	w.i(1, ok ? 0 : -9);                                 // SUCCESS / INVALID_SENSOR
	send_msg(kChSensor, aap::kEncrypted, kSensorResponse, w.buf);
	if (!ok)
		return;
	if (type == kSensorNightMode) {
		night_asked_ = true;
		send_night();
		return;
	}
	if (type == kSensorLocation) {
		location_asked_ = true;          // the next set_location() goes out
		return;
	}
	pb::Writer batch, data;
	data.i(1, 0);                                        // DRIVE_STATUS_UNRESTRICTED
	batch.msg(13, data);
	send_msg(kChSensor, aap::kEncrypted, kSensorBatch, batch.buf);
}

// SensorBatch.night_mode_data (10): NightModeData{is_night_mode (1)}
void Session::send_night()
{
	pb::Writer batch, data;
	data.b(1, night_);
	batch.msg(10, data);
	send_msg(kChSensor, aap::kEncrypted, kSensorBatch, batch.buf);
}

void Session::set_night(bool night)
{
	if (night == night_)
		return;
	night_ = night;
	bool now = night_asked_ && phase_ == Phase::Running;
	log_msg("aa: night mode %s%s", night ? "on" : "off", now ? "" : " (sent when the phone asks)");
	if (now)
		send_night();
}

// SensorBatch.location_data (1): LocationData{latitude_e7 (2), longitude_e7
// (3), accuracy_e3 (4), altitude_e2 (5), speed_e3 (6), bearing_e6 (7)}; the
// deprecated timestamp (1) is left out (the MMI has no wall clock).
void Session::set_location(const Location &l)
{
	if (!cfg_.location || !location_asked_ || phase_ != Phase::Running)
		return;
	pb::Writer batch, data;
	data.i(2, l.lat_e7).i(3, l.lon_e7);
	if (l.accuracy_mm != 0)
		data.u(4, l.accuracy_mm);
	if (l.altitude_cm != Location::kNone)
		data.i(5, l.altitude_cm);
	if (l.speed_mm_s != Location::kNone)
		data.i(6, l.speed_mm_s);
	if (l.bearing_e6 != Location::kNone)
		data.i(7, l.bearing_e6);
	batch.msg(1, data);
	send_msg(kChSensor, aap::kEncrypted, kSensorBatch, batch.buf);
	if (stats_.locations++ == 0)
		log_msg("aa: first location sent (%.5f, %.5f, +-%u m)", (f64)l.lat_e7 / 1e7, (f64)l.lon_e7 / 1e7,
		        (unsigned)(l.accuracy_mm / 1000));
}

// The phone's turn-by-turn data: logged, not answered. Each message type's
// first one with its bytes (to check the decoding), then only changes, the
// position (every distance update) at most every kNavPositionLogMs: SD
// writes are slow.
void Session::on_nav(u16 id, const u8 *p, usize n)
{
	stats_.nav_messages++;
	std::string text = nav::describe(id, p, n);
	stats_.nav_last = text;
	if (id < nav::kStart || id > nav::kPosition) {
		log_unknown(kChNavStatus, id, n);
		return;
	}
	unsigned k = id - nav::kStart;
	unsigned now = host_.now_ms();
	if (!nav_logged_[k]) {
		nav_logged_[k] = true;
		nav_seen_[k] = text;
		if (id == nav::kPosition)
			nav_pos_ms_ = now;
		log_msg("aa: nav %s [%zu bytes: %s]", text.c_str(), n, nav::hex(p, n, 96).c_str());
		return;
	}
	if (text == nav_seen_[k])
		return;
	if (id == nav::kPosition && now - nav_pos_ms_ < kNavPositionLogMs)
		return;
	nav_seen_[k] = text;
	if (id == nav::kPosition)
		nav_pos_ms_ = now;
	log_msg("aa: nav %s", text.c_str());
}

void Session::on_input(u16 id, const u8 *, usize n)
{
	if (id != kKeyBindingRequest) {
		log_unknown(kChInput, id, n);
		return;
	}
	log_msg("aa: KEY_BINDING_REQUEST, %zu bytes -> ok", n);
	pb::Writer w;
	w.i(1, 0);
	send_msg(kChInput, aap::kEncrypted, kKeyBindingResponse, w.buf);
}

void Session::touch(Touch action, unsigned index, const Pointer *p, usize n)
{
	if (phase_ != Phase::Running || !(stats_.open_channels & 1u << kChInput))
		return;
	pb::Writer ev, report;
	for (usize i = 0; i < n; i++) {
		pb::Writer ptr;
		ptr.u(1, p[i].x).u(2, p[i].y).u(3, p[i].id);
		ev.msg(1, ptr);
	}
	ev.u(2, index).u(3, (unsigned)action);
	report.u(1, (u64)host_.now_ms() * 1000).msg(3, ev);   // timestamp in us
	send_msg(kChInput, aap::kEncrypted, kInputReport, report.buf);
	stats_.touches++;
}

void Session::tick()
{
	unsigned t = host_.now_ms();
	if (recovering_ && phase_ != Phase::Failed && t - recover_t0_ >= kRecoverMs) {
		give_up_recovery("no frame authenticated in time");
		return;
	}
	if (stale_frames_ > 0 && !tls_.done() && phase_ != Phase::Failed &&
	    t - stale_since_ >= kStaleWaitMs) {
		char why[120];
		std::snprintf(why, sizeof(why), "the phone kept its previous session (%u stale frames, "
		              "%zu bytes in %u ms)", stale_frames_, stale_bytes_, kStaleWaitMs);
		fail(why);
		return;
	}
	if (phase_ == Phase::Running && partial_ && !recovering_ && t - partial_since_ >= kPartialMs) {
		log_msg("aa: a frame still not whole after %u ms, %zu bytes of it here (its end lost below us)",
		        t - partial_since_, decoder_.pending());
		decoder_.skip_partial();
		begin_recovery();
		feed(nullptr, 0);                                // a whole frame may be in there
	}
	if (phase_ != Phase::Running)
		return;
	send_due_acks();
	unsigned now = host_.now_ms();
	if (now - last_ping_ >= cfg_.ping_ms) {
		last_ping_ = now;
		pb::Writer w;
		w.i(1, now);
		send_msg(kChControl, 0, kPingRequest, w.buf);    // plain, as aasdk
		stats_.pings_sent++;
	}
	if (!pong_warned_ && now - last_pong_ >= kPongWarnMs) {
		pong_warned_ = true;
		log_msg("aa: no ping answer for %u ms (%u sent, %u answered)", now - last_pong_,
		        stats_.pings_sent, stats_.pongs);
	}
}

void Session::bye()
{
	if (phase_ != Phase::Running)
		return;
	pb::Writer w;
	w.u(1, 1);                                           // USER_SELECTION
	send_msg(kChControl, aap::kEncrypted, kByeByeRequest, w.buf);
}

} // namespace aa
