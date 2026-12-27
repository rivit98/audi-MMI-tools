// test_android_auto.cpp - android_auto's protocol core on the build host:
// protobuf (pb.h), frames (frame.h), and a whole session (session.cpp,
// tls.cpp) against a fake phone that plays the phone's side: version
// response, TLS server (mbedTLS, built with the server side on the host),
// service discovery, channel open, video setup / start / data in fragments,
// ping, bye-bye.
//
// usage: test_android_auto [--pb DIR] [<headunit.crt> <headunit.key>]
// (default: third_party/aasdk-cert/, fetched by make)
//   --pb DIR  cross-check with Google's protobuf (tests/check_aa_proto.py,
//             make test): the fake phone sends the messages in DIR/phone/,
//             encoded by protobuf from aasdk's .proto files, and every
//             message the head unit sends goes to DIR/hu/ (index.txt:
//             "seq channel flags id") for check_aa_proto.py to decode.
//             Without it, the phone's messages come from pb.h's Writer.
// The fake phone reuses the head unit's certificate as its own.
#include "types.h"
#include "check.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "mbedtls/hmac_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#include "frame.h"
#include "pb.h"
#include "navstatus.h"
#include "session.h"

namespace {

std::string slurp(const char *path)
{
	std::ifstream f(path, std::ios::binary);
	std::stringstream s;
	s << f.rdbuf();
	return s.str();
}

void test_pb()
{
	pb::Writer w, sub;
	sub.u(1, 800).u(2, 480);
	w.u(1, 3).i(2, -5).b(3, true).s(4, "hi").msg(5, sub).packed(6, {3, 65536});
	CHECK_EQ(w.buf[0], 0x08);
	u64 v = 0;
	CHECK(pb::get_u(w.buf.data(), w.buf.size(), 1, v));
	CHECK_EQ(v, 3);
	CHECK(pb::get_u(w.buf.data(), w.buf.size(), 2, v));
	CHECK_EQ((i32)v, -5);
	CHECK(pb::get_u(w.buf.data(), w.buf.size(), 3, v));
	CHECK_EQ(v, 1);
	CHECK(pb::get_str(w.buf.data(), w.buf.size(), 4) == "hi");
	// zigzag: -1 -> 1, 1 -> 2, -64 -> 127
	pb::Writer z;
	z.si(1, -1).si(2, 1).si(3, -64);
	CHECK(z.buf == std::vector<u8>({0x08, 1, 0x10, 2, 0x18, 127}));
	CHECK_EQ(pb::unzigzag(1), -1);
	CHECK_EQ(pb::unzigzag(127), -64);
	CHECK_EQ(pb::unzigzag(4294967294u), 2147483647);
	const u8 *p;
	usize n;
	CHECK(pb::get_bytes(w.buf.data(), w.buf.size(), 5, p, n));
	CHECK(pb::get_u(p, n, 2, v));
	CHECK_EQ(v, 480);
	// -5 as int32 is a 10-byte varint
	pb::Writer neg;
	neg.i(1, -5);
	CHECK_EQ(neg.buf.size(), 11);
	// malformed: length past the end
	const u8 bad[] = {0x22, 0x05, 'a'};
	pb::Reader r(bad, sizeof(bad));
	pb::Field f;
	CHECK(!r.next(f));
	CHECK(!r.ok());
}

void test_frames()
{
	// encode: bulk has a short header, FIRST an extended one
	std::vector<u8> out;
	const u8 pay[] = {1, 2, 3};
	aap::put_frame(out, 3, aap::kBulk | aap::kEncrypted, 3, pay, 3);
	CHECK_EQ(out.size(), 7);
	CHECK_EQ(out[1], 0x0b);
	aap::put_frame(out, 3, aap::kFirst, 9, pay, 3);
	CHECK_EQ(out.size(), 7 + 11);
	aap::put_frame(out, 3, aap::kLast, 0, pay, 3);

	// decode byte by byte
	aap::Decoder d;
	std::vector<aap::Frame> got;
	std::vector<u32> totals;
	for (u8 b : out)
		d.feed(&b, 1, [&](const aap::Frame &f) {
			got.push_back(f);
			totals.push_back(f.total);
		});
	CHECK_EQ(got.size(), 3);
	CHECK_EQ(totals[1], 9);
	CHECK_EQ(d.pending(), 0);

	// reassembly: interleaved channels
	aap::Assembler a;
	CHECK(a.add(3, aap::kFirst, pay, 3) == aap::Assembler::Result::Partial);
	CHECK(a.add(4, aap::kBulk, pay, 2) == aap::Assembler::Result::Done);
	CHECK_EQ(a.message(4).size(), 2);
	CHECK(a.add(3, 0, pay, 3) == aap::Assembler::Result::Partial);
	CHECK(a.add(3, aap::kLast, pay, 1) == aap::Assembler::Result::Done);
	CHECK_EQ(a.message(3).size(), 7);
	CHECK(a.add(5, aap::kLast, pay, 1) == aap::Assembler::Result::Bad);

	// too big a frame
	const u8 huge[] = {0, 3, 0xff, 0xff};
	CHECK(d.feed(huge, 4, [](const aap::Frame &) {}) == aap::Decoder::Result::Bad);

	// USB chunks never a multiple of the packet size
	CHECK_EQ(usb_chunk(512, 16384, 512), 511);
	CHECK_EQ(usb_chunk(1, 16384, 512), 1);
	CHECK_EQ(usb_chunk(100, 16384, 512), 100);
	CHECK_EQ(usb_chunk(40000, 16384, 512), 16383);
	CHECK_EQ(usb_chunk(1024, 16384, 0), 1024);
}

// --- the fake phone ------------------------------------------------------

struct TlsServer {
	mbedtls_ssl_context      ssl;
	mbedtls_ssl_config       conf;
	mbedtls_entropy_context  entropy;
	mbedtls_hmac_drbg_context drbg;
	mbedtls_x509_crt         cert;
	mbedtls_pk_context       key;
	std::vector<u8>     in, *out = nullptr;
	bool                     done = false;

	static int send_cb(void *ctx, const u8 *b, usize n)
	{
		auto *s = static_cast<TlsServer *>(ctx);
		s->out->insert(s->out->end(), b, b + n);
		return (int)n;
	}
	static int recv_cb(void *ctx, u8 *b, usize n)
	{
		auto *s = static_cast<TlsServer *>(ctx);
		if (s->in.empty())
			return MBEDTLS_ERR_SSL_WANT_READ;
		n = n < s->in.size() ? n : s->in.size();
		std::memcpy(b, s->in.data(), n);
		s->in.erase(s->in.begin(), s->in.begin() + (isize)n);
		return (int)n;
	}

	bool init(const std::string &crt, const std::string &k)
	{
		mbedtls_ssl_init(&ssl);
		mbedtls_ssl_config_init(&conf);
		mbedtls_entropy_init(&entropy);
		mbedtls_hmac_drbg_init(&drbg);
		mbedtls_x509_crt_init(&cert);
		mbedtls_pk_init(&key);
		mbedtls_entropy_add_source(&entropy, aa::entropy_source, nullptr, 32,
		                           MBEDTLS_ENTROPY_SOURCE_STRONG);
		return mbedtls_hmac_drbg_seed(&drbg, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
		                              mbedtls_entropy_func, &entropy, nullptr, 0) == 0 &&
		       mbedtls_x509_crt_parse(&cert, (const u8 *)crt.c_str(), crt.size() + 1) == 0 &&
		       mbedtls_pk_parse_key(&key, (const u8 *)k.c_str(), k.size() + 1, nullptr, 0,
		                            mbedtls_hmac_drbg_random, &drbg) == 0 &&
		       mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
		                                   MBEDTLS_SSL_PRESET_DEFAULT) == 0 &&
		       (mbedtls_ssl_conf_rng(&conf, mbedtls_hmac_drbg_random, &drbg),
		        // asks for the client certificate; its chain (Google's CA) isn't here
		        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_OPTIONAL),
		        mbedtls_ssl_conf_own_cert(&conf, &cert, &key) == 0) &&
		       mbedtls_ssl_setup(&ssl, &conf) == 0 &&
		       (mbedtls_ssl_set_bio(&ssl, this, send_cb, recv_cb, nullptr), true);
	}
	~TlsServer()
	{
		mbedtls_ssl_free(&ssl);
		mbedtls_ssl_config_free(&conf);
		mbedtls_hmac_drbg_free(&drbg);
		mbedtls_entropy_free(&entropy);
		mbedtls_x509_crt_free(&cert);
		mbedtls_pk_free(&key);
	}
};

class Phone : public aa::Host {
public:
	aa::Session *hu = nullptr;
	TlsServer    tls;
	aap::Decoder dec;
	aap::Assembler as;
	std::vector<u8> to_hu;          // queued for the head unit
	std::vector<u8> junk;           // where the TLS server writes outside a call
	unsigned clock = 1000;

	// what the phone saw
	bool version_req = false, auth_ok = false, focus = false, bye_answered = false;
	bool fatal_alert = false;       // the HU's TLS alert came
	u16 version_major = 0;
	std::vector<u8> discovery;
	std::map<u8, int> open_status;
	int config_status = -1, config_unacked = -1;
	std::vector<int> focus_modes;               // each VIDEO_FOCUS_NOTIFICATION: mode * 10 + unsolicited
	int acks = 0, ack_session = -1;
	int pings_from_hu = 0, pong = 0;
	std::vector<u8> video_got;      // what the HU handed over
	int video_calls = 0, video_configs = 0;
	std::string phase_seen;
	bool client_cert_seen = false;
	std::map<u32, int> got;         // (channel << 16 | id) -> count, HU -> phone
	std::vector<int> sensor_statuses;
	int night = -1;                        // the last SENSOR_BATCH night_mode_data
	i64 loc_lat = 0, loc_lon = 0, loc_speed = -1, loc_bearing = -1;  // the last location_data
	int locations = 0;
	int sensor_batches = 0, key_binding_status = -1, audio_focus_state = -1, nav_focus = -1;
	u64 touch_ts = 0;
	int touch_action = -1, touch_index = -1, touch_pointers = 0, touch_x = -1, touch_y = -1;
	int mic_status = -1;

	// --pb: protobuf-encoded phone messages in, the HU's messages out
	std::string pbdir;
	FILE       *index = nullptr;
	int         seq = 0;
	int         hu_msgs = 0;   // messages from the head unit, all channels

	// The phone's message `name`: from --pb DIR, else `own` (pb::Writer).
	std::vector<u8> body(const char *name, const std::vector<u8> &own)
	{
		if (pbdir.empty())
			return own;
		std::string b = slurp((pbdir + "/phone/" + name + ".bin").c_str());
		CHECK(!b.empty());
		return std::vector<u8>(b.begin(), b.end());
	}
	void dump(u8 ch, u8 flags, u16 id, const u8 *p, usize n)
	{
		if (index == nullptr)
			return;
		char name[32];
		std::snprintf(name, sizeof(name), "/hu/%04d.bin", seq);
		FILE *f = std::fopen((pbdir + name).c_str(), "wb");
		CHECK(f != nullptr);
		if (f) {
			std::fwrite(p, 1, n, f);
			std::fclose(f);
		}
		std::fprintf(index, "%d %u 0x%02x 0x%04x\n", seq++, ch, flags, id);
	}

	// Host
	void send(const u8 *p, usize n) override
	{
		dec.feed(p, n, [this](const aap::Frame &f) { on_frame(f); });
	}
	void phase(aa::Phase p, const std::string &) override { phase_seen += std::string(aa::phase_name(p)) + ","; }
	void video_frame(const u8 *p, usize n, bool config)
	{
		video_got.insert(video_got.end(), p, p + n);
		video_calls++;
		video_configs += config;
	}
	void video(const u8 *p, usize n, u64, bool config) override { video_frame(p, n, config); }
	unsigned now_ms() override { return clock; }

	void flush()
	{
		while (!to_hu.empty()) {
			std::vector<u8> b;
			b.swap(to_hu);
			// in odd-sized pieces, as USB reads would
			for (usize off = 0; off < b.size(); off += 1000)
				hu->rx(b.data() + off, std::min<usize>(1000, b.size() - off));
		}
	}

	// phone -> HU message, split into frames of at most `frag` plaintext bytes
	void msg(u8 ch, u8 flags, u16 id, const std::vector<u8> &body, usize frag = 0x4000)
	{
		std::vector<u8> plain = {(u8)(id >> 8), (u8)id};
		plain.insert(plain.end(), body.begin(), body.end());
		for (usize off = 0; off < plain.size();) {
			usize len = std::min(frag, plain.size() - off);
			u8 type = (off == 0 ? aap::kFirst : 0) | (off + len == plain.size() ? aap::kLast : 0);
			std::vector<u8> payload(plain.begin() + (isize)off, plain.begin() + (isize)(off + len));
			if (flags & aap::kEncrypted) {
				std::vector<u8> rec;
				tls.out = &rec;
				CHECK(mbedtls_ssl_write(&tls.ssl, payload.data(), payload.size()) == (int)payload.size());
				tls.out = &junk;
				payload = rec;
			}
			aap::put_frame(to_hu, ch, flags | type, (u32)plain.size(), payload.data(), payload.size());
			off += len;
		}
	}

	void on_frame(const aap::Frame &f)
	{
		std::vector<u8> plain(f.payload, f.payload + f.size);
		if (f.flags & aap::kEncrypted) {
			tls.in.insert(tls.in.end(), f.payload, f.payload + f.size);
			plain.clear();
			u8 buf[20000];
			int r;
			while ((r = mbedtls_ssl_read(&tls.ssl, buf, sizeof(buf))) > 0)
				plain.insert(plain.end(), buf, buf + r);
			if (r == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE) {
				fatal_alert = true;
				return;
			}
			CHECK(r == MBEDTLS_ERR_SSL_WANT_READ);
		}
		if (as.add(f.channel, f.flags, plain.data(), plain.size()) != aap::Assembler::Result::Done)
			return;
		const std::vector<u8> &m = as.message(f.channel);
		u16 id = (u16)(m[0] << 8 | m[1]);
		on_message(f.channel, f.flags, id, m.data() + 2, m.size() - 2);
	}

	void on_message(u8 ch, u8 flags, u16 id, const u8 *p, usize n)
	{
		u64 v = 0;
		got[(u32)ch << 16 | id]++;
		hu_msgs++;
		dump(ch, flags, id, p, n);
		if (ch == 0 && id == 1) {                        // VERSION_REQUEST
			version_req = true;
			version_major = (u16)(p[0] << 8 | p[1]);
			msg(0, 0, 2, {0, 1, 0, 7, 0, 0});            // 1.7, status 0
		} else if (ch == 0 && id == 3) {                 // TLS
			tls.in.insert(tls.in.end(), p, p + n);
			std::vector<u8> out;
			tls.out = &out;
			int r = mbedtls_ssl_handshake(&tls.ssl);
			tls.out = &junk;
			CHECK(r == 0 || r == MBEDTLS_ERR_SSL_WANT_READ);
			if (r == 0) {
				tls.done = true;
				client_cert_seen = mbedtls_ssl_get_peer_cert(&tls.ssl) != nullptr;
			}
			if (!out.empty())
				msg(0, 0, 3, out);
		} else if (ch == 0 && id == 4) {                 // AUTH_COMPLETE
			CHECK(tls.done);
			auth_ok = pb::get_u(p, n, 1, v) && v == 0;
			pb::Writer w;
			w.s(4, "Android Auto").s(5, "Test Phone");
			msg(0, aap::kEncrypted, 5, body("sd_request", w.buf));
		} else if (ch == 0 && id == 6) {                 // SERVICE_DISCOVERY_RESPONSE
			CHECK(flags & aap::kEncrypted);
			discovery.assign(p, p + n);
		} else if (ch == 0 && id == 11) {                // PING_REQUEST
			pings_from_hu++;
		} else if (ch == 0 && id == 12) {
			pong++;
		} else if (ch == 0 && id == 16) {
			bye_answered = true;
		} else if (id == 8 && (flags & aap::kControl)) { // CHANNEL_OPEN_RESPONSE
			CHECK(pb::get_u(p, n, 1, v));
			open_status[ch] = (int)(i32)v;
		} else if (ch == 3 && id == 0x8003) {            // CONFIG
			pb::get_u(p, n, 1, v);
			config_status = (int)v;
			pb::get_u(p, n, 2, v);
			config_unacked = (int)v;
		} else if (ch == 3 && id == 0x8008) {            // VIDEO_FOCUS_NOTIFICATION
			focus = pb::get_u(p, n, 1, v) && v == 1;
			u64 unsol = 0;
			pb::get_u(p, n, 2, unsol);
			focus_modes.push_back((int)(v * 10 + unsol));   // mode, unsolicited
		} else if (ch == 3 && id == 0x8004) {            // ACK
			acks++;
			pb::get_u(p, n, 1, v);
			ack_session = (int)v;
		} else if (ch == 0 && id == 19) {                // AUDIO_FOCUS_NOTIFICATION
			pb::get_u(p, n, 1, v);
			audio_focus_state = (int)v;
		} else if (ch == 7 && id == 0x8006) {            // MICROPHONE_RESPONSE
			CHECK(pb::get_u(p, n, 1, v));
			mic_status = (int)(i32)v;
		} else if (ch == 0 && id == 14) {                // NAV_FOCUS_NOTIFICATION
			pb::get_u(p, n, 1, v);
			nav_focus = (int)v;
		} else if (ch == 2 && id == 0x8002) {            // SENSOR_RESPONSE, in request order
			pb::get_u(p, n, 1, v);
			sensor_statuses.push_back((int)(i32)v);
		} else if (ch == 2 && id == 0x8003) {            // SENSOR_BATCH
			sensor_batches++;
			const u8 *nd;
			usize ndn;
			if (pb::get_bytes(p, n, 10, nd, ndn) && pb::get_u(nd, ndn, 1, v))
				night = (int)v;
			if (pb::get_bytes(p, n, 1, nd, ndn)) {
				locations++;
				loc_speed = loc_bearing = -1;
				if (pb::get_u(nd, ndn, 2, v))
					loc_lat = (i32)v;
				if (pb::get_u(nd, ndn, 3, v))
					loc_lon = (i32)v;
				if (pb::get_u(nd, ndn, 6, v))
					loc_speed = (i32)v;
				if (pb::get_u(nd, ndn, 7, v))
					loc_bearing = (i32)v;
			}
		} else if (ch == 1 && id == 0x8003) {            // KEY_BINDING_RESPONSE
			pb::get_u(p, n, 1, v);
			key_binding_status = (int)(i32)v;
		} else if (ch == 1 && id == 0x8001) {            // INPUT_REPORT
			const u8 *te, *ptr;
			usize ten, ptrn;
			pb::get_u(p, n, 1, v);
			touch_ts = v;
			if (pb::get_bytes(p, n, 3, te, ten)) {
				pb::get_u(te, ten, 3, v);
				touch_action = (int)v;
				pb::get_u(te, ten, 2, v);
				touch_index = (int)v;
				pb::Reader r(te, ten);
				pb::Field f;
				touch_pointers = 0;
				while (r.next(f))
					if (f.num == 1)
						touch_pointers++;
				if (pb::get_bytes(te, ten, 1, ptr, ptrn)) {
					pb::get_u(ptr, ptrn, 1, v);
					touch_x = (int)v;
					pb::get_u(ptr, ptrn, 2, v);
					touch_y = (int)v;
				}
			}
		}
	}
};

// The video service in the discovery response: H.264 BP 800x480.
void check_discovery(const std::vector<u8> &d)
{
	pb::Reader r(d.data(), d.size());
	pb::Field f;
	int services = 0;
	bool video = false, nav = false;
	while (r.next(f)) {
		if (f.num != 1)
			continue;
		services++;
		u64 id = 0, codec = 0, res = 0;
		const u8 *sink, *conf;
		usize sn, cn;
		pb::get_u(f.p, f.n, 1, id);
		if (id == aa::kChVideo && pb::get_bytes(f.p, f.n, 3, sink, sn) &&
		    pb::get_u(sink, sn, 1, codec) && pb::get_bytes(sink, sn, 4, conf, cn) &&
		    pb::get_u(conf, cn, 1, res))
			video = codec == 3 && res == 1;
		u64 interval = 0, type = 0;
		const u8 *ns;
		usize nn;
		if (id == aa::kChNavStatus && pb::get_bytes(f.p, f.n, 8, ns, nn) &&
		    pb::get_u(ns, nn, 1, interval) && pb::get_u(ns, nn, 2, type))
			nav = interval == 1000 && type == 2;   // ENUM: data, no pictures
	}
	CHECK(r.ok());
	CHECK_EQ(services, 8);                 // video, 3 audio, mic, sensors, nav status, input
	CHECK(video);
	CHECK(nav);
	CHECK(pb::get_str(d.data(), d.size(), 14) == "MMI 3G+");
}

// The video configuration's margins (width_margin 3, height_margin 4).
void video_margins(const std::vector<u8> &d, u64 &mw, u64 &mh)
{
	pb::Reader r(d.data(), d.size());
	pb::Field f;
	mw = mh = 99;
	while (r.next(f)) {
		u64 id = 0;
		const u8 *sink, *conf;
		usize sn, cn;
		if (f.num == 1 && pb::get_u(f.p, f.n, 1, id) && id == aa::kChVideo &&
		    pb::get_bytes(f.p, f.n, 3, sink, sn) && pb::get_bytes(sink, sn, 4, conf, cn)) {
			pb::get_u(conf, cn, 3, mw);
			pb::get_u(conf, cn, 4, mh);
		}
	}
}

void test_session(const std::string &crt, const std::string &key, const std::string &pbdir)
{
	Phone phone;
	phone.pbdir = pbdir;
	if (!pbdir.empty()) {
		phone.index = std::fopen((pbdir + "/hu/index.txt").c_str(), "w");
		CHECK(phone.index != nullptr);
	}
	CHECK(phone.tls.init(crt, key));
	phone.tls.out = &phone.junk;
	aa::Config cfg;
	cfg.margin_w = 80;
	cfg.margin_h = 48;
	cfg.ui_config = true;            // checked against aasdk's protos with --pb
	cfg.pixel_aspect_e4 = 11111;
	cfg.location = true;
	aa::Session hu(cfg, phone);
	phone.hu = &hu;

	// touch before the session runs: nothing sent
	aa::Pointer early = {1, 2, 0};
	hu.touch(aa::Touch::Down, 0, &early, 1);
	CHECK_EQ(hu.stats().touches, 0u);

	CHECK(hu.start(crt, key));
	CHECK(phone.version_req);
	CHECK_EQ(phone.version_major, 1);
	// version, TLS, auth, discovery: a few rounds
	for (int i = 0; i < 10 && hu.phase() != aa::Phase::Running; i++)
		phone.flush();
	CHECK(hu.phase() == aa::Phase::Running);
	CHECK(phone.tls.done);
	CHECK(phone.client_cert_seen);
	CHECK(phone.auth_ok);
	CHECK(hu.stats().phone == "Test Phone");
	check_discovery(phone.discovery);
	CHECK(phone.discovery == hu.discovery_response());
	u64 mw, mh;
	video_margins(phone.discovery, mw, mh);
	CHECK_EQ(mw, 80u);
	CHECK_EQ(mh, 48u);

	// channels: video ok, an unknown one refused
	pb::Writer open;
	open.si(1, -1).i(2, 3);                          // priority is sint32
	std::vector<u8> open_req = phone.body("channel_open", open.buf);
	phone.msg(3, aap::kEncrypted | aap::kControl, 7, open_req);
	phone.msg(9, aap::kEncrypted | aap::kControl, 7, open_req);
	for (u8 ch : {aa::kChInput, aa::kChSensor, aa::kChMediaAudio})
		phone.msg(ch, aap::kEncrypted | aap::kControl, 7, open_req);
	phone.flush();
	CHECK_EQ(phone.open_status[3], 0);
	CHECK_EQ(phone.open_status[9], -5);
	CHECK_EQ(phone.open_status[aa::kChInput], 0);
	CHECK_EQ(phone.open_status[aa::kChSensor], 0);
	CHECK_EQ(phone.open_status[aa::kChMediaAudio], 0);
	CHECK_EQ(hu.stats().open_channels, 1u << 1 | 1u << 2 | 1u << 3 | 1u << 4);

	// setup -> config ready + focus; start; codec config; a 40 KB frame in
	// 16 KB fragments; a small one
	pb::Writer setup, start;
	setup.u(1, 3);
	phone.msg(3, aap::kEncrypted, 0x8000, phone.body("setup", setup.buf));
	start.i(1, 7).u(2, 0);
	phone.msg(3, aap::kEncrypted, 0x8001, phone.body("start", start.buf));
	phone.msg(3, aap::kEncrypted, 0x0001, {0, 0, 0, 1, 0x67, 0x42});
	std::vector<u8> big(8 + 40000);
	for (usize i = 8; i < big.size(); i++)
		big[i] = (u8)i;
	big[6] = 0x03;                                   // timestamp 1000 us
	big[7] = 0xe8;
	phone.msg(3, aap::kEncrypted, 0x0000, big);
	// the second frame comes at once (timestamp 9 us: 1 ms older than the
	// first's, so 1 ms "older" on arrival): ack pacing holds its ack for a
	// frame period (25 fps: 40 ms)
	phone.msg(3, aap::kEncrypted, 0x0000, {0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 1, 0x41});
	phone.flush();
	CHECK_EQ(phone.config_status, 2);
	CHECK_EQ(phone.config_unacked, 1);
	CHECK(phone.focus);
	CHECK_EQ(phone.acks, 2);                         // codec config + first frame
	CHECK_EQ(hu.ms_to_next(50), 40);
	CHECK_EQ(hu.ms_to_next(10), 10);
	phone.clock += 39;
	hu.tick();
	CHECK_EQ(phone.acks, 2);
	CHECK_EQ(hu.ms_to_next(50), 1);
	phone.clock += 1;
	hu.tick();
	CHECK_EQ(phone.acks, 3);
	CHECK_EQ(hu.ms_to_next(50), 50);
	CHECK_EQ(hu.stats().acks_held, 1);
	CHECK_EQ(hu.stats().ack_wait_ms_max, 40);
	CHECK_EQ(hu.stats().age_ms, 1);
	// a frame 100 ms later: acked at once (no burst saved up, no wait)
	phone.clock += 100;
	phone.msg(3, aap::kEncrypted, 0x0000, {0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 1, 0x41});
	phone.flush();
	CHECK_EQ(phone.acks, 4);
	CHECK_EQ(hu.stats().acks_held, 1);
	CHECK_EQ(hu.stats().age_ms, 141);                // its timestamp 9 us again, 140 ms later
	CHECK_EQ(hu.stats().age_ms_max, 141);
	CHECK_EQ(phone.ack_session, 7);
	CHECK_EQ(phone.video_calls, 4);
	CHECK_EQ(phone.video_configs, 1);
	CHECK_EQ(phone.video_got.size(), 6 + 40000 + 5 + 5);
	CHECK_EQ(phone.video_got[6 + 1], 9);                 // byte 9 of `big`
	CHECK_EQ(hu.stats().video_frames, 3);

	// focus: audio and navigation granted, video re-sent on request
	pb::Writer af, nf, vf;
	af.u(1, 1);
	nf.u(1, 2);
	vf.u(2, 1).u(3, 0);
	phone.focus = false;
	phone.msg(0, aap::kEncrypted, 18, phone.body("audio_focus", af.buf));
	phone.msg(0, aap::kEncrypted, 13, phone.body("nav_focus", nf.buf));
	phone.msg(3, aap::kEncrypted, 0x8007, phone.body("video_focus", vf.buf));
	phone.flush();
	CHECK_EQ(phone.audio_focus_state, 1);
	CHECK_EQ(phone.nav_focus, 2);
	CHECK(phone.focus);

	// microphone: opened (no data follows), answered OK
	pb::Writer mr;
	mr.b(1, true);
	phone.msg(7, aap::kEncrypted, 0x8005, phone.body("mic_request", mr.buf));
	phone.flush();
	CHECK_EQ(phone.mic_status, 0);

	// a location before the phone asks for it: dropped
	aa::Location loc;
	loc.lat_e7 = -338688000;               // south and west: negative int32 fields
	loc.lon_e7 = -1512093000;
	loc.accuracy_mm = 5000;
	loc.altitude_cm = 2163;
	loc.speed_mm_s = 17358;
	hu.set_location(loc);
	phone.flush();
	CHECK_EQ(phone.locations, 0);

	// sensors: driving status and night mode answered with a batch each,
	// speed refused, location accepted (no batch until a position comes);
	// key binding accepted
	pb::Writer s1, s2, s3, s4, kb;
	s1.u(1, 13).i(2, 0);
	s2.u(1, 10).i(2, 1000);
	s3.u(1, 3).i(2, 100);
	s4.u(1, 1).i(2, 1000);
	kb.packed(1, {19, 20, 23, 65536});
	phone.msg(2, aap::kEncrypted, 0x8001, phone.body("sensor_driving", s1.buf));
	phone.msg(2, aap::kEncrypted, 0x8001, phone.body("sensor_night", s2.buf));
	phone.msg(2, aap::kEncrypted, 0x8001, phone.body("sensor_speed", s3.buf));
	phone.msg(2, aap::kEncrypted, 0x8001, phone.body("sensor_location", s4.buf));
	phone.msg(1, aap::kEncrypted, 0x8002, phone.body("key_binding", kb.buf));
	phone.flush();
	CHECK(phone.sensor_statuses == std::vector<int>({0, 0, -9, 0}));
	CHECK_EQ(phone.sensor_batches, 2);
	CHECK_EQ(phone.night, 0);              // day until set_night()
	CHECK_EQ(phone.key_binding_status, 0);
	// night mode: a change goes out at once, the same value again doesn't
	hu.set_night(true);
	phone.flush();
	CHECK_EQ(phone.sensor_batches, 3);
	CHECK_EQ(phone.night, 1);
	hu.set_night(true);
	phone.flush();
	CHECK_EQ(phone.sensor_batches, 3);
	hu.set_night(false);
	phone.flush();
	CHECK_EQ(phone.sensor_batches, 4);
	CHECK_EQ(phone.night, 0);
	// locations, now asked for: every one goes out, fields left out stay out
	hu.set_location(loc);
	phone.flush();
	CHECK_EQ(phone.locations, 1);
	CHECK_EQ(phone.loc_lat, -338688000);
	CHECK_EQ(phone.loc_lon, -1512093000);
	CHECK_EQ(phone.loc_speed, 17358);
	CHECK_EQ(phone.loc_bearing, -1);
	loc.bearing_e6 = 106700000;
	hu.set_location(loc);
	phone.flush();
	CHECK_EQ(phone.locations, 2);
	CHECK_EQ(phone.loc_bearing, 106700000);
	CHECK_EQ(hu.stats().locations, 2u);
	CHECK_EQ(phone.sensor_batches, 6);
	CHECK_EQ(hu.stats().unknown, 0);

	// turn-by-turn (navstatus.h): the channel opens, every message is read,
	// none is answered
	phone.msg(aa::kChNavStatus, aap::kEncrypted | aap::kControl, 7, open_req);
	phone.flush();
	CHECK_EQ(phone.open_status[aa::kChNavStatus], 0);
	int sent_before = phone.hu_msgs;
	pb::Writer ns, st, st1, st1m, st1r, st1l1, st1l1a, st1l1b, st1l2, st1l2a, st1c, st2, st2m, sd;
	pb::Writer pos, psd, psdd, pdd, pddd, prd, te, de;
	ns.u(1, 1);
	st1m.u(1, 8);
	st1r.s(1, "D\xc5\x82uga");
	st1l1a.u(1, 1);
	st1l1b.u(1, 5).b(2, true);
	st1l1.msg(1, st1l1a).msg(1, st1l1b);
	st1l2a.u(1, 5).b(2, true);
	st1l2.msg(1, st1l2a);
	st1c.s(1, "Turn right").s(1, "Right");
	st1.msg(1, st1m).msg(2, st1r).msg(3, st1l1).msg(3, st1l2).msg(4, st1c);
	st2m.u(1, 32).i(2, 2).i(3, 90);
	st2.msg(1, st2m);
	sd.s(1, "Rynek 1, Krak\xc3\xb3w");
	st.msg(1, st1).msg(1, st2).msg(2, sd);
	psdd.i(1, 350).s(2, "350").u(3, 1);
	psd.msg(1, psdd).i(2, 25);
	pddd.i(1, 12300).s(2, "12.3").u(3, 3);
	pdd.msg(1, pddd).s(2, "14:35").i(3, 840);
	prd.s(1, "A4");
	pos.msg(1, psd).msg(2, pdd).msg(3, prd);
	const u8 png[16] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
	te.s(1, "Main St").u(2, 2).u(3, 4).bytes(4, png, sizeof png).i(6, 90);
	de.i(1, 350).i(2, 25).i(3, 350000).u(4, 1);
	phone.msg(aa::kChNavStatus, aap::kEncrypted, 0x8001, {});   // START: no fields, 0 bytes
	phone.flush();
	CHECK(hu.stats().nav_last == "START");
	phone.msg(aa::kChNavStatus, aap::kEncrypted, 0x8003, phone.body("nav_status", ns.buf));
	phone.flush();
	CHECK(hu.stats().nav_last == "STATUS: ACTIVE");
	phone.msg(aa::kChNavStatus, aap::kEncrypted, 0x8006, phone.body("nav_state", st.buf));
	phone.flush();
	CHECK(hu.stats().nav_last ==
	      "STATE: 2 steps: [1] TURN_NORMAL_RIGHT onto \"D\xc5\x82uga\", lanes straight+right*|right*, "
	      "cue \"Turn right\" / \"Right\"; [2] ROUNDABOUT_ENTER_AND_EXIT_CW exit 2 angle 90; "
	      "destination \"Rynek 1, Krak\xc3\xb3w\"");
	phone.msg(aa::kChNavStatus, aap::kEncrypted, 0x8007, phone.body("nav_position", pos.buf));
	phone.flush();
	CHECK(hu.stats().nav_last ==
	      "CURRENT_POSITION: next step 350 m (shown 350 m) in 25 s, destination 12300 m (shown 12.3 "
	      "km_p1), ETA \"14:35\" in 840 s, on \"A4\"");
	phone.msg(aa::kChNavStatus, aap::kEncrypted, 0x8004, phone.body("nav_turn", te.buf));
	phone.flush();
	CHECK(hu.stats().nav_last ==
	      "TURN_EVENT: road \"Main St\", side right, TURN, image 16 bytes PNG, turn angle 90");
	phone.msg(aa::kChNavStatus, aap::kEncrypted, 0x8005, phone.body("nav_distance", de.buf));
	phone.flush();
	CHECK(hu.stats().nav_last == "DISTANCE_EVENT: 350 m, in 25 s, shown 350.0 m");
	CHECK_EQ(hu.stats().nav_messages, 6u);
	CHECK_EQ(hu.stats().unknown, 0);
	CHECK_EQ(phone.hu_msgs, sent_before);            // nothing answered

	// touch: a second finger down, with both pointers; the timestamp in us
	aa::Pointer two[2] = {{400, 240, 0}, {799, 479, 1}};
	hu.touch(aa::Touch::PointerDown, 1, two, 2);
	phone.flush();
	CHECK_EQ(hu.stats().touches, 1u);
	CHECK_EQ(phone.touch_action, 5);
	CHECK_EQ(phone.touch_index, 1);
	CHECK_EQ(phone.touch_pointers, 2);
	CHECK_EQ(phone.touch_x, 799);                    // get_bytes: the last pointer
	CHECK_EQ(phone.touch_y, 479);
	CHECK_EQ(phone.touch_ts, (u64)phone.clock * 1000);

	// pings: ours after ping_ms, the phone's answered
	phone.clock += 1500;
	hu.tick();
	CHECK_EQ(phone.pings_from_hu, 1);
	pb::Writer ping, pong;
	ping.i(1, 123);
	phone.msg(0, 0, 11, phone.body("ping", ping.buf));
	pong.i(1, 2140);                                 // our ping's timestamp back
	phone.msg(0, 0, 12, phone.body("pong", pong.buf));
	phone.flush();
	CHECK_EQ(phone.pong, 1);
	CHECK_EQ(hu.stats().pongs, 1);
	CHECK_EQ(hu.stats().last_rtt_ms, 500);

	// bye-bye from the phone
	pb::Writer bye;
	bye.u(1, 1);
	phone.msg(0, aap::kEncrypted, 15, phone.body("byebye", bye.buf));
	phone.flush();
	CHECK(phone.bye_answered);
	CHECK(hu.phase() == aa::Phase::Ended);
	CHECK(phone.phase_seen == "version,TLS handshake,service discovery,running,ended,");
	if (phone.index)
		std::fclose(phone.index);
}

// System sounds only: video, system audio, mic, sensors, input.
void test_system_audio_only()
{
	struct Null : aa::Host {
		void send(const u8 *, usize) override {}
		unsigned now_ms() override { return 0; }
	} host;
	aa::Config cfg;
	cfg.audio_media = false;
	aa::Session hu(cfg, host);
	std::vector<u8> d = hu.discovery_response();
	pb::Reader r(d.data(), d.size());
	pb::Field f;
	std::vector<u64> ids;
	while (r.next(f)) {
		u64 id = 0;
		if (f.num == 1 && pb::get_u(f.p, f.n, 1, id))
			ids.push_back(id);
	}
	CHECK(ids == std::vector<u64>({aa::kChVideo, aa::kChSystemAudio, aa::kChMic, aa::kChSensor,
	                               aa::kChNavStatus, aa::kChInput}));
	// nav=0: no turn-by-turn service
	cfg.nav_status = false;
	aa::Session off(cfg, host);
	d = off.discovery_response();
	pb::Reader r2(d.data(), d.size());
	ids.clear();
	while (r2.next(f)) {
		u64 id = 0;
		if (f.num == 1 && pb::get_u(f.p, f.n, 1, id))
			ids.push_back(id);
	}
	CHECK(ids == std::vector<u64>({aa::kChVideo, aa::kChSystemAudio, aa::kChMic, aa::kChSensor, aa::kChInput}));
}

// The video service's VideoConfiguration and the touch screen of cfg's
// discovery response: resolution, dpi, touch width x height.
struct VideoOffer {
	u64 res = 0, dpi = 0, touch_w = 0, touch_h = 0;
};

VideoOffer video_offer(const aa::Config &cfg)
{
	struct Null : aa::Host {
		void send(const u8 *, usize) override {}
		unsigned now_ms() override { return 0; }
	} host;
	aa::Session hu(cfg, host);
	std::vector<u8> d = hu.discovery_response();
	VideoOffer o;
	pb::Reader r(d.data(), d.size());
	pb::Field f;
	while (r.next(f)) {
		u64 id = 0;
		const u8 *p = nullptr, *q = nullptr, *v = nullptr;
		usize n = 0, m = 0, k = 0;
		if (f.num != 1 || !pb::get_u(f.p, f.n, 1, id))
			continue;
		if (id == aa::kChVideo && pb::get_bytes(f.p, f.n, 3, p, n) && pb::get_bytes(p, n, 4, q, m)) {
			pb::get_u(q, m, 1, o.res);
			pb::get_u(q, m, 5, o.dpi);
		}
		if (id == aa::kChInput && pb::get_bytes(f.p, f.n, 4, p, n) && pb::get_bytes(p, n, 2, v, k)) {
			pb::get_u(v, k, 1, o.touch_w);
			pb::get_u(v, k, 2, o.touch_h);
		}
	}
	return o;
}

// ui_config (field 11) = UiConfig { margins = 1: Insets { bottom 2, right 4 } }
// and pixel_aspect_ratio_e4 (field 8), only when asked for.
void test_ui_config()
{
	struct Null : aa::Host {
		void send(const u8 *, usize) override {}
		unsigned now_ms() override { return 0; }
	} host;
	for (int on = 0; on < 2; on++) {
		aa::Config cfg;
		cfg.margin_w = 80;
		cfg.margin_h = 48;
		cfg.ui_config = on != 0;
		cfg.pixel_aspect_e4 = on ? 11111 : 0;
		aa::Session hu(cfg, host);
		std::vector<u8> d = hu.discovery_response();
		pb::Reader r(d.data(), d.size());
		pb::Field f;
		bool found = false;
		while (r.next(f)) {
			u64 id = 0, aspect = 0, top = 7, bottom = 0, right = 0;
			const u8 *sink, *conf, *ui, *ins;
			usize sn, cn, un, in;
			if (f.num != 1 || !pb::get_u(f.p, f.n, 1, id) || id != aa::kChVideo ||
			    !pb::get_bytes(f.p, f.n, 3, sink, sn) || !pb::get_bytes(sink, sn, 4, conf, cn))
				continue;
			found = true;
			CHECK_EQ(pb::get_u(conf, cn, 8, aspect), on != 0);
			bool has_ui = pb::get_bytes(conf, cn, 11, ui, un);
			CHECK_EQ(has_ui, on != 0);
			if (!has_ui)
				continue;
			CHECK(pb::get_bytes(ui, un, 1, ins, in));
			CHECK(pb::get_u(ins, in, 2, bottom) && pb::get_u(ins, in, 4, right));
			CHECK(!pb::get_u(ins, in, 1, top));
			CHECK_EQ(aspect, 11111u);
			CHECK_EQ(bottom, 48u);
			CHECK_EQ(right, 80u);
		}
		CHECK(found);
	}
}

void test_video_size()
{
	CHECK_EQ(aa::video_resolution(800, 480), 1u);
	CHECK_EQ(aa::video_resolution(1280, 720), 2u);
	CHECK_EQ(aa::video_resolution(1920, 1080), 3u);
	CHECK_EQ(aa::video_resolution(3840, 2160), 5u);
	CHECK_EQ(aa::video_resolution(720, 432), 0u);

	VideoOffer o = video_offer(aa::Config{});
	CHECK_EQ(o.res, 1u);
	CHECK_EQ(o.dpi, 140u);
	CHECK_EQ(o.touch_w, 800u);
	CHECK_EQ(o.touch_h, 480u);

	aa::Config cfg;
	cfg.video_w = 1280;
	cfg.video_h = 720;
	cfg.dpi = 210;
	o = video_offer(cfg);
	CHECK_EQ(o.res, 2u);
	CHECK_EQ(o.dpi, 210u);
	CHECK_EQ(o.touch_w, 1280u);
	CHECK_EQ(o.touch_h, 720u);

	cfg.video_w = 1000;                  // not a size Android Auto knows: 800x480
	o = video_offer(cfg);
	CHECK_EQ(o.res, 1u);
	CHECK_EQ(o.touch_w, 800u);
	CHECK_EQ(o.touch_h, 480u);
}

// Config::video_ack_by_host: video frames wait for ack_video(); the codec
// config and audio are acked as before; request_idr() sends focus native,
// then projected, both unsolicited.
void test_host_acks(const std::string &crt, const std::string &key)
{
	Phone phone;
	CHECK(phone.tls.init(crt, key));
	phone.tls.out = &phone.junk;
	aa::Config cfg;
	cfg.video_ack_by_host = true;
	aa::Session hu(cfg, phone);
	phone.hu = &hu;
	hu.request_idr();                                // not running yet: nothing
	CHECK(hu.start(crt, key));
	for (int i = 0; i < 10 && hu.phase() != aa::Phase::Running; i++)
		phone.flush();
	CHECK(hu.phase() == aa::Phase::Running);
	CHECK(phone.focus_modes.empty());
	hu.request_idr();                                // no video channel yet: nothing
	phone.flush();
	CHECK(phone.focus_modes.empty());

	pb::Writer open, setup, start;
	open.si(1, -1).i(2, 3);
	phone.msg(3, aap::kEncrypted | aap::kControl, 7, phone.body("channel_open", open.buf));
	setup.u(1, 3);
	phone.msg(3, aap::kEncrypted, 0x8000, phone.body("setup", setup.buf));
	start.i(1, 7).u(2, 0);
	phone.msg(3, aap::kEncrypted, 0x8001, phone.body("start", start.buf));
	phone.msg(3, aap::kEncrypted, 0x0001, {0, 0, 0, 1, 0x67, 0x42});
	phone.flush();
	CHECK_EQ(phone.acks, 1);                         // the codec config
	CHECK(phone.focus_modes == std::vector<int>({10}));   // projected, solicited (SETUP)
	CHECK_EQ(hu.video_unacked(), 0u);
	for (int i = 0; i < 2; i++)
		phone.msg(3, aap::kEncrypted, 0x0000, {0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, 1, 0x41});
	phone.flush();
	CHECK_EQ(phone.acks, 1);
	CHECK_EQ(hu.video_unacked(), 2u);
	phone.clock += 1000;
	hu.tick();                                       // no pacing of its own
	phone.flush();
	CHECK_EQ(phone.acks, 1);
	hu.ack_video();
	phone.flush();
	CHECK_EQ(phone.acks, 2);
	CHECK_EQ(phone.ack_session, 7);
	CHECK_EQ(hu.video_unacked(), 1u);
	hu.request_idr();
	phone.flush();
	CHECK(phone.focus_modes == std::vector<int>({10, 21, 11}));
	// a new video session: the old frames' acks are not sent
	phone.msg(3, aap::kEncrypted, 0x8001, phone.body("start", start.buf));
	phone.flush();
	CHECK_EQ(hu.video_unacked(), 0u);
	hu.ack_video();
	phone.flush();
	CHECK_EQ(phone.acks, 2);
}

// navstatus.h on what a phone could get wrong: broken protobuf, unknown
// fields and ids, enum values past the tables
void test_navstatus()
{
	const u8 cut[] = {0x0a, 0x05, 0x0a};            // a step 5 bytes long, 1 there
	CHECK(aa::nav::describe(aa::nav::kState, cut, sizeof cut) == "STATE: 0 steps (malformed)");
	const u8 extra[] = {0x08, 0x03, 0x10, 0x01};    // REROUTING + an unknown field 2
	CHECK(aa::nav::describe(aa::nav::kStatus, extra, sizeof extra) == "STATUS: REROUTING ?f2");
	const u8 big[] = {0x08, 0x63};                  // status 99
	CHECK(aa::nav::describe(aa::nav::kStatus, big, sizeof big) == "STATUS: #99");
	CHECK(aa::nav::describe(0x8009, big, sizeof big) == "0x8009: 2 bytes");
	CHECK(aa::nav::describe(aa::nav::kStop, nullptr, 0) == "STOP");
	CHECK(aa::nav::hex(big, sizeof big, 1) == "08 ...");
	CHECK(aa::nav::hex(big, sizeof big, 8) == "08 63");
}

void test_bad_cert()
{
	struct Null : aa::Host {
		void send(const u8 *, usize) override {}
		unsigned now_ms() override { return 0; }
	} host;
	aa::Session hu(aa::Config{}, host);
	CHECK(!hu.start("not a cert", "not a key"));
	CHECK(hu.phase() == aa::Phase::Failed);
	CHECK(hu.stats().error.find("certificate") != std::string::npos);
}

void test_suites()
{
	// the library itself was built with our config: nothing but ChaCha20
	int n = 0;
	for (const int *s = mbedtls_ssl_list_ciphersuites(); *s != 0; s++, n++)
		CHECK(std::strstr(mbedtls_ssl_get_ciphersuite_name(*s), "CHACHA20") != nullptr);
	CHECK_EQ(n, 2);                      // ECDHE-RSA and ECDHE-ECDSA
}

// USB data lost below the session: it skips to the next record that
// authenticates and goes on. When nothing does, it fails and passes
// mbedTLS's fatal alert on. The next session on the same link drops the old
// one's encrypted frames until its own handshake ends, and fails if that
// takes too long.
void test_decrypt_recovery(const std::string &crt, const std::string &key)
{
	CHECK_EQ(aap::plausible_header(nullptr, 0), -1);
	const u8 hdr_ok[] = {3, 0x0b, 0x2e, 0xc8, 0x17, 0x03, 0x03};
	const u8 hdr_tls[] = {3, 0x0b, 0x2e, 0xc8, 0x16, 0x03, 0x03};
	const u8 hdr_ch[] = {0x41, 0x0b, 0x00, 0x10};
	const u8 hdr_big[] = {3, 0x0b, 0xff, 0xff};
	const u8 hdr_first[] = {3, 0x09, 0x10, 0x00, 0, 0, 0x20, 0, 0x17, 0x03, 0x03};
	CHECK_EQ(aap::plausible_header(hdr_ok, 3), -1);
	CHECK_EQ(aap::plausible_header(hdr_ok, sizeof hdr_ok), 1);
	CHECK_EQ(aap::plausible_header(hdr_ok, 4), 1);    // no payload bytes yet
	CHECK_EQ(aap::plausible_header(hdr_tls, sizeof hdr_tls), 0);
	CHECK_EQ(aap::plausible_header(hdr_ch, sizeof hdr_ch), 0);
	CHECK_EQ(aap::plausible_header(hdr_big, sizeof hdr_big), 0);
	CHECK_EQ(aap::plausible_header(hdr_first, sizeof hdr_first), 1);   // 8-byte header

	// encrypted_frame_start: one whole application-data record
	{
		const u8 good[] = {3, 0x0b, 0x00, 0x20, 0x17, 0x03, 0x03, 0x00, 0x1b};
		const u8 badlen[] = {3, 0x0b, 0x00, 0x20, 0x17, 0x03, 0x03, 0x00, 0x1c};
		const u8 plain[] = {3, 0x03, 0x00, 0x20, 0x17, 0x03, 0x03, 0x00, 0x1b};
		const u8 first[] = {3, 0x09, 0x00, 0x20, 0, 0, 0x40, 0, 0x17, 0x03, 0x03, 0x00, 0x1b};
		CHECK_EQ(aap::encrypted_frame_start(good, sizeof good), 1);
		CHECK_EQ(aap::encrypted_frame_start(good, 8), -1);
		CHECK_EQ(aap::encrypted_frame_start(badlen, sizeof badlen), 0);
		CHECK_EQ(aap::encrypted_frame_start(plain, sizeof plain), 0);
		CHECK_EQ(aap::encrypted_frame_start(first, sizeof first), 1);
		CHECK_EQ(aap::encrypted_frame_start(first, 12), -1);
	}
	// the decoder resyncs over junk once told to
	{
		std::vector<u8> s;
		std::vector<u8> rec(5 + 40, 0x55);
		rec[0] = 0x17, rec[1] = 3, rec[2] = 3, rec[3] = 0, rec[4] = 40;
		aap::put_frame(s, 3, aap::kEncrypted | aap::kBulk, 0, rec.data(), rec.size());
		const u8 junk[] = {0x07, 0x00, 0xff, 0xff, 0x01, 0x02, 0x03};
		s.insert(s.end(), junk, junk + sizeof junk);
		aap::put_frame(s, 4, aap::kEncrypted | aap::kBulk, 0, rec.data(), rec.size());
		aap::Decoder d;
		std::vector<u8> chans;
		auto cb = [&](const aap::Frame &f) { chans.push_back(f.channel); };
		CHECK(d.feed(s.data(), s.size(), cb) == aap::Decoder::Result::Bad);
		d.reset();
		chans.clear();
		d.set_resync_on_bad(true);
		for (usize i = 0; i < s.size(); i += 5)        // in small pieces
			CHECK(d.feed(s.data() + i, std::min<usize>(5, s.size() - i), cb) ==
			      aap::Decoder::Result::Ok);
		CHECK_EQ(chans.size(), 2u);
		CHECK(chans.size() == 2 && chans[1] == 4);
		CHECK(d.take_slip());
		CHECK(!d.take_slip());
		CHECK_EQ(d.skipped(), (u64)sizeof junk);
	}

	aa::Config cfg;
	// a running session with channel 3 open
	auto up = [&](Phone &ph, aa::Session &hu) {
		CHECK(ph.tls.init(crt, key));
		ph.tls.out = &ph.junk;
		ph.hu = &hu;
		CHECK(hu.start(crt, key));
		for (int i = 0; i < 10 && hu.phase() != aa::Phase::Running; i++)
			ph.flush();
		CHECK(hu.phase() == aa::Phase::Running);
		CHECK(hu.stats().suite.find("CHACHA20") != std::string::npos);
		pb::Writer open;
		open.si(1, -1).i(2, 3);
		ph.msg(3, aap::kEncrypted | aap::kControl, 7, open.buf);
		ph.flush();
	};
	const u32 kOpenResp = 3u << 16 | 8;
	auto open_again = [&](Phone &ph) {
		pb::Writer open;
		open.si(1, -1).i(2, 3);
		ph.msg(3, aap::kEncrypted | aap::kControl, 7, open.buf);
	};

	// one damaged byte inside a record: skipped, the session goes on
	{
		Phone ph;
		aa::Session hu(cfg, ph);
		up(ph, hu);
		int opens = ph.got[kOpenResp];
		ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(3000, 0x41));
		ph.to_hu[100] ^= 0x01;
		open_again(ph);
		ph.flush();
		CHECK(hu.phase() == aa::Phase::Running);
		CHECK_EQ(hu.stats().recoveries, 1u);
		CHECK_EQ(hu.stats().records_lost, 1u);
		CHECK(!hu.alert_sent());
		CHECK(!ph.fatal_alert);
		CHECK_EQ(ph.got[kOpenResp], opens + 1);      // our answer still authenticates
		ph.hu = nullptr;
	}
	// 1024 bytes lost inside a frame (two USB packets): the next frame
	// begins inside the span the broken header claims
	{
		Phone ph;
		aa::Session hu(cfg, ph);
		up(ph, hu);
		int opens = ph.got[kOpenResp];
		ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(4900, 0x41));
		ph.to_hu.erase(ph.to_hu.begin() + 512, ph.to_hu.begin() + 1536);
		open_again(ph);
		ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(3000, 0x43));
		open_again(ph);
		ph.flush();
		CHECK(hu.phase() == aa::Phase::Running);
		CHECK_EQ(hu.stats().recoveries, 1u);
		CHECK_EQ(hu.stats().records_lost, 1u);
		CHECK_EQ(ph.got[kOpenResp], opens + 2);
		CHECK(!ph.fatal_alert);
		ph.hu = nullptr;
	}
	// the loss takes the next frame's header with it: two records gone
	{
		Phone ph;
		aa::Session hu(cfg, ph);
		up(ph, hu);
		int opens = ph.got[kOpenResp];
		ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(3000, 0x41));
		usize end_a = ph.to_hu.size();
		ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(200, 0x42));
		ph.to_hu.erase(ph.to_hu.begin() + (isize)end_a - 50, ph.to_hu.begin() + (isize)end_a + 10);
		open_again(ph);
		ph.flush();
		CHECK(hu.phase() == aa::Phase::Running);
		CHECK_EQ(hu.stats().recoveries, 1u);
		CHECK_EQ(hu.stats().records_lost, 2u);
		CHECK_EQ(ph.got[kOpenResp], opens + 1);
		ph.hu = nullptr;
	}
	// the end of the last frame lost: the phone waits for an ack, nothing
	// comes to complete it. After kPartialMs the ack and an IDR request go
	// out, and the next frame is taken.
	{
		Phone ph;
		aa::Session hu(cfg, ph);
		up(ph, hu);
		pb::Writer start;
		start.i(1, 7).u(2, 0);
		ph.msg(3, aap::kEncrypted, 0x8001, start.buf);
		ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(500, 0x40));
		ph.flush();
		ph.clock += 100;                               // the paced ack
		hu.tick();
		int acks = ph.acks, opens = ph.got[kOpenResp];
		usize focus = ph.focus_modes.size();
		CHECK_EQ(acks, 1);
		ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(4900, 0x41));
		ph.to_hu.resize(ph.to_hu.size() - 1024);
		ph.flush();
		ph.clock += 499;
		hu.tick();
		CHECK_EQ(ph.acks, acks);
		ph.clock += 1;
		hu.tick();
		CHECK_EQ(ph.acks, acks + 1);
		CHECK_EQ(ph.focus_modes.size(), focus + 2);
		open_again(ph);
		ph.flush();
		CHECK(hu.phase() == aa::Phase::Running);
		CHECK_EQ(hu.stats().recoveries, 1u);
		CHECK_EQ(hu.stats().records_lost, 1u);
		CHECK_EQ(ph.got[kOpenResp], opens + 1);
		ph.clock += 5000;                              // and nothing is left half done
		hu.tick();
		CHECK(hu.phase() == aa::Phase::Running);
		CHECK_EQ(ph.acks, acks + 1);
		ph.hu = nullptr;
	}
	// a message in fragments losing its middle: dropped, the next one comes
	{
		Phone ph;
		aa::Session hu(cfg, ph);
		up(ph, hu);
		int opens = ph.got[kOpenResp];
		ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(9000, 0x41), 3000);
		ph.to_hu[3100 + 200] ^= 0x80;                  // inside the second fragment
		open_again(ph);
		ph.flush();
		CHECK(hu.phase() == aa::Phase::Running);
		CHECK_EQ(hu.stats().recoveries, 1u);
		CHECK_EQ(ph.got[kOpenResp], opens + 1);
		ph.hu = nullptr;
	}
	// nothing authenticates any more: give up after kRecoverTries frames,
	// with the alert passed on
	{
		Phone ph;
		aa::Session hu(cfg, ph);
		up(ph, hu);
		for (int i = 0; i < 7; i++) {
			usize at = ph.to_hu.size();
			ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(500, 0x41));
			ph.to_hu[at + 60] ^= 0x01;
		}
		ph.flush();
		CHECK(hu.phase() == aa::Phase::Failed);
		CHECK(hu.stats().error.find("lost USB data") != std::string::npos);
		CHECK(hu.alert_sent());
		CHECK(ph.fatal_alert);
		ph.hu = nullptr;
	}
	// or nothing comes: give up after kRecoverMs
	{
		Phone ph;
		aa::Session hu(cfg, ph);
		up(ph, hu);
		ph.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(500, 0x41));
		ph.to_hu[60] ^= 0x01;
		ph.flush();
		CHECK(hu.phase() == aa::Phase::Running);
		ph.clock += 2999;
		hu.tick();
		CHECK(hu.phase() == aa::Phase::Running);
		ph.clock += 1;
		hu.tick();
		CHECK(hu.phase() == aa::Phase::Failed);
		CHECK(hu.stats().error.find("in time") != std::string::npos);
		ph.hu = nullptr;
	}
	Phone old;                                         // its session outlives the head unit's
	{
		aa::Session hu(cfg, old);
		up(old, hu);
		old.hu = nullptr;
	}

	// the phone kept its session: its frames reach a new head unit session
	auto stale = [&](aa::Session &hu) {
		old.msg(3, aap::kEncrypted, 0x0000, std::vector<u8>(500, 0x42));
		std::vector<u8> b;
		b.swap(old.to_hu);
		hu.rx(b.data(), b.size());
	};
	{
		Phone ph;
		CHECK(ph.tls.init(crt, key));
		ph.tls.out = &ph.junk;
		aa::Session hu(cfg, ph);
		ph.hu = &hu;
		CHECK(hu.start(crt, key));
		stale(hu);                                     // before VERSION_RESPONSE
		CHECK(hu.phase() == aa::Phase::Version);
		std::vector<u8> b;
		b.swap(ph.to_hu);                              // VERSION_RESPONSE only
		hu.rx(b.data(), b.size());
		CHECK(hu.phase() == aa::Phase::Handshake);
		stale(hu);                                     // during the handshake
		for (int i = 0; i < 10 && hu.phase() != aa::Phase::Running; i++)
			ph.flush();
		CHECK(hu.phase() == aa::Phase::Running);
		CHECK(!hu.alert_sent());
	}
	{
		Phone ph;                                      // never answers
		CHECK(ph.tls.init(crt, key));
		ph.tls.out = &ph.junk;
		aa::Session hu(cfg, ph);
		ph.hu = &hu;
		CHECK(hu.start(crt, key));
		stale(hu);
		ph.clock += 7999;
		hu.tick();
		CHECK(hu.phase() == aa::Phase::Version);
		ph.clock += 1;
		hu.tick();
		CHECK(hu.phase() == aa::Phase::Failed);
		CHECK(hu.stats().error.find("previous session") != std::string::npos);
		CHECK(!hu.alert_sent());
	}
}

} // namespace

int main(int argc, char **argv)
{
	const char *prog = argv[0];
	std::string pbdir;
	if (argc > 2 && std::string(argv[1]) == "--pb") {
		pbdir = argv[2];
		argc -= 2;
		argv += 2;
	}
	const char *crt = argc > 2 ? argv[1] : "third_party/aasdk-cert/headunit.crt";
	const char *key = argc > 2 ? argv[2] : "third_party/aasdk-cert/headunit.key";
	std::string c = slurp(crt), k = slurp(key);
	if (c.empty() || k.empty()) {
		std::fprintf(stderr, "%s: no head unit certificate (%s, %s)\n", prog, crt, key);
		return 2;
	}
	test_pb();
	test_frames();
	test_session(c, k, pbdir);
	test_system_audio_only();
	test_ui_config();
	test_video_size();
	test_host_acks(c, k);
	test_navstatus();
	test_bad_cert();
	test_suites();
	test_decrypt_recovery(c, k);
	CHECK_DONE();
}
