// tls.cpp - see tls.h.
// The record counters (in_ctr, cur_out_ctr) are private fields; the
// recovery after a lost record moves them (decrypt_lost, undo_alert).
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include "tls.h"
#include "types.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/debug.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#ifdef __QNX__
#include <sys/neutrino.h>
#else
#include <time.h>
#endif

extern "C" {
#include "log.h"
}

namespace aa {

namespace {

constexpr usize kReadChunk = 16384;

u64 cycles()
{
#ifdef __QNX__
	// On SH, ClockCycles() returns the TMU1 count shifted up by
	// CLOCKCYCLES_INCR_BIT (32): its low 32 bits are always 0.
#ifdef CLOCKCYCLES_INCR_BIT
	return ClockCycles() >> CLOCKCYCLES_INCR_BIT;
#else
	return ClockCycles();
#endif
#else
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (u64)ts.tv_sec * 1000000000u + (u64)ts.tv_nsec;
#endif
}

void debug_cb(void *, int level, const char *file, int line, const char *msg)
{
	const char *base = std::strrchr(file, '/');
	usize n = std::strlen(msg);
	if (n > 0 && msg[n - 1] == '\n')
		n--;
	log_msg("tls[%d] %s:%d %.*s", level, base ? base + 1 : file, line, (int)n, msg);
}

} // namespace

// The unit has no /dev/random (sloginfo: "Using pseudo random generator"),
// so the random bytes come from the timing jitter of the CPU's cycle
// counter around system calls, mixed with whatever /dev/urandom or
// /dev/random gives where there is one. CTR-DRBG's seed takes it directly
// (seed_source), which runs it through AES before use. Weak, but what it protects is
// a USB cable inside the car; the session keys also get the phone's
// randomness through ECDHE.
int entropy_source(void *, u8 *out, usize len, usize *olen)
{
	usize got = 0;
	for (const char *dev : {"/dev/urandom", "/dev/random"}) {
		int fd = open(dev, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;
		isize r = read(fd, out, len);
		close(fd);
		if (r > 0)
			got = (usize)r;
		break;
	}
	for (usize i = 0; i < len; i++) {
		u8 acc = 0;
		for (int k = 0; k < 8; k++) {
			u64 t0 = cycles();
			getpid();                        // a kernel call: its time varies
			u64 t1 = cycles();
			acc = (u8)((acc << 1 | acc >> 7) ^ (u8)(t1 - t0) ^ (u8)(t1 >> 3));
		}
		out[i] = i < got ? (u8)(out[i] ^ acc) : acc;
	}
	*olen = len;
	return 0;
}

// CTR-DRBG's seed straight from entropy_source, without mbedTLS's entropy
// pool: on the unit mbedtls_entropy_func fails (-0x003c, CTR-DRBG "entropy
// source failed") while the same code passes on a PC and under qemu-sh4.
static int seed_source(void *, u8 *out, usize len)
{
	while (len > 0) {
		u8 buf[MBEDTLS_ENTROPY_MAX_GATHER];
		usize n = len < sizeof(buf) ? len : sizeof(buf), got = 0;
		if (entropy_source(nullptr, buf, n, &got) != 0 || got == 0)
			return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
		if (got > n)
			got = n;
		std::memcpy(out, buf, got);
		out += got;
		len -= got;
	}
	return 0;
}

struct Tls::Impl {
	mbedtls_ssl_context      ssl;
	mbedtls_ssl_config       conf;
	mbedtls_ctr_drbg_context drbg;
	mbedtls_x509_crt         cert;
	mbedtls_pk_context       key;
	std::vector<int>         suites;

	std::vector<u8>  in;       // from the phone, not yet read by mbedTLS
	usize                in_off = 0;
	std::vector<u8> *out = nullptr;   // where mbedTLS writes, during a call
	bool                  done = false;

	Impl()
	{
		mbedtls_ssl_init(&ssl);
		mbedtls_ssl_config_init(&conf);
		mbedtls_ctr_drbg_init(&drbg);
		mbedtls_x509_crt_init(&cert);
		mbedtls_pk_init(&key);
	}
	~Impl()
	{
		mbedtls_ssl_free(&ssl);
		mbedtls_ssl_config_free(&conf);
		mbedtls_ctr_drbg_free(&drbg);
		mbedtls_x509_crt_free(&cert);
		mbedtls_pk_free(&key);
	}

	static int send_cb(void *ctx, const u8 *buf, usize len)
	{
		Impl *d = static_cast<Impl *>(ctx);
		if (d->out == nullptr)
			return MBEDTLS_ERR_SSL_WANT_WRITE;
		d->out->insert(d->out->end(), buf, buf + len);
		return (int)len;
	}
	static int recv_cb(void *ctx, u8 *buf, usize len)
	{
		Impl *d = static_cast<Impl *>(ctx);
		usize avail = d->in.size() - d->in_off;
		if (avail == 0)
			return MBEDTLS_ERR_SSL_WANT_READ;
		usize n = len < avail ? len : avail;
		std::memcpy(buf, d->in.data() + d->in_off, n);
		d->in_off += n;
		if (d->in_off == d->in.size()) {
			d->in.clear();
			d->in_off = 0;
		}
		return (int)n;
	}
	void feed(const u8 *p, usize n)
	{
		if (in_off > 0 && in_off > in.size() / 2) {
			in.erase(in.begin(), in.begin() + (isize)in_off);
			in_off = 0;
		}
		in.insert(in.end(), p, p + n);
	}
};

Tls::Tls() : d_(new Impl) {}
Tls::~Tls() = default;

void Tls::set_debug(int level)
{
	mbedtls_debug_set_threshold(level);
}

void Tls::set_error(const char *what, int rc)
{
	char buf[160];
	mbedtls_strerror(rc, buf, sizeof(buf));
	char line[256];
	std::snprintf(line, sizeof(line), "%s: -0x%04x %s", what, (unsigned)-rc, buf);
	error_ = line;
}

bool Tls::init(const std::string &cert_pem, const std::string &key_pem, std::string *err,
               bool chacha_only)
{
	static const char kPers[] = "mmi3g android_auto";
	int rc = mbedtls_ctr_drbg_seed(&d_->drbg, seed_source, nullptr,
	                           reinterpret_cast<const u8 *>(kPers), sizeof(kPers) - 1);
	if (rc != 0) {
		set_error("random generator", rc);
		goto fail;
	}
	// PEM parsing wants the terminating NUL counted
	rc = mbedtls_x509_crt_parse(&d_->cert, reinterpret_cast<const u8 *>(cert_pem.c_str()),
	                            cert_pem.size() + 1);
	if (rc != 0) {
		set_error("certificate", rc);
		goto fail;
	}
	rc = mbedtls_pk_parse_key(&d_->key, reinterpret_cast<const u8 *>(key_pem.c_str()),
	                          key_pem.size() + 1, nullptr, 0, mbedtls_ctr_drbg_random, &d_->drbg);
	if (rc != 0) {
		set_error("private key", rc);
		goto fail;
	}
	rc = mbedtls_ssl_config_defaults(&d_->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
	                                 MBEDTLS_SSL_PRESET_DEFAULT);
	if (rc != 0) {
		set_error("ssl config", rc);
		goto fail;
	}
	if (chacha_only) {
		d_->suites.clear();
		const int *all = mbedtls_ssl_list_ciphersuites();
		for (int i = 0; all[i] != 0; i++) {
			const char *name = mbedtls_ssl_get_ciphersuite_name(all[i]);
			if (name != nullptr && std::strstr(name, "CHACHA20") != nullptr)
				d_->suites.push_back(all[i]);
		}
		d_->suites.push_back(0);
		if (d_->suites.size() > 1)
			mbedtls_ssl_conf_ciphersuites(&d_->conf, d_->suites.data());
	}
	mbedtls_ssl_conf_authmode(&d_->conf, MBEDTLS_SSL_VERIFY_NONE);
	mbedtls_ssl_conf_rng(&d_->conf, mbedtls_ctr_drbg_random, &d_->drbg);
	mbedtls_ssl_conf_dbg(&d_->conf, debug_cb, nullptr);
	mbedtls_ssl_conf_min_tls_version(&d_->conf, MBEDTLS_SSL_VERSION_TLS1_2);
	mbedtls_ssl_conf_max_tls_version(&d_->conf, MBEDTLS_SSL_VERSION_TLS1_2);
	rc = mbedtls_ssl_conf_own_cert(&d_->conf, &d_->cert, &d_->key);
	if (rc == 0)
		rc = mbedtls_ssl_setup(&d_->ssl, &d_->conf);
	if (rc != 0) {
		set_error("ssl setup", rc);
		goto fail;
	}
	mbedtls_ssl_set_bio(&d_->ssl, d_.get(), Impl::send_cb, Impl::recv_cb, nullptr);
	return true;
fail:
	if (err)
		*err = error_;
	return false;
}

Tls::Step Tls::handshake(const u8 *in, usize n, std::vector<u8> &out)
{
	if (n > 0)
		d_->feed(in, n);
	d_->out = &out;
	int rc = mbedtls_ssl_handshake(&d_->ssl);
	d_->out = nullptr;
	if (rc == 0) {
		d_->done = true;
		return Step::Done;
	}
	if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE)
		return Step::More;
	set_error("handshake", rc);
	return Step::Failed;
}

bool Tls::done() const
{
	return d_->done;
}

usize Tls::in_pending() const
{
	return d_->in.size() >= d_->in_off ? d_->in.size() - d_->in_off : 0;
}

std::string Tls::suite() const
{
	const char *s = mbedtls_ssl_get_ciphersuite(&d_->ssl);
	const char *v = mbedtls_ssl_get_version(&d_->ssl);
	return std::string(v ? v : "?") + " " + (s ? s : "?");
}

bool Tls::encrypt(const u8 *p, usize n, std::vector<u8> &out)
{
	d_->out = &out;
	usize off = 0;
	while (off < n) {
		int rc = mbedtls_ssl_write(&d_->ssl, p + off, n - off);
		if (rc <= 0) {
			d_->out = nullptr;
			set_error("encrypt", rc);
			return false;
		}
		off += (usize)rc;
	}
	d_->out = nullptr;
	return true;
}

bool Tls::decrypt(const u8 *p, usize n, std::vector<u8> &out)
{
	d_->feed(p, n);
	alert_.clear();
	std::memcpy(out_ctr_, d_->ssl.cur_out_ctr, sizeof(out_ctr_));
	d_->out = &alert_;                    // a fatal alert mbedTLS sends on a bad record
	for (;;) {
		usize at = out.size();
		out.resize(at + kReadChunk);
		int rc = mbedtls_ssl_read(&d_->ssl, out.data() + at, kReadChunk);
		if (rc > 0) {
			out.resize(at + (usize)rc);
			continue;
		}
		out.resize(at);
		d_->out = nullptr;
		if (rc == MBEDTLS_ERR_SSL_WANT_READ)
			return true;
		set_error("decrypt", rc == 0 ? MBEDTLS_ERR_SSL_CONN_EOF : rc);
		return false;
	}
}

void Tls::undo_alert()
{
	if (alert_.empty())
		return;
	std::memcpy(d_->ssl.cur_out_ctr, out_ctr_, sizeof(out_ctr_));
	alert_.clear();
}

namespace {

void ctr_add(u8 *ctr, u64 k)
{
	for (int i = 7; i >= 0 && k != 0; i--) {
		u64 v = (u64)ctr[i] + (k & 0xff);
		ctr[i] = (u8)v;
		k = (k >> 8) + (v >> 8);
	}
}

} // namespace

bool Tls::decrypt_lost(const u8 *p, usize n, std::vector<u8> &out, unsigned max_lost,
                       unsigned *lost)
{
	// Exactly one application-data record, or a try would wait for more.
	if (n < 5 + 16 || p[0] != 0x17 || p[1] != 0x03 || p[2] != 0x03 ||
	    ((usize)p[3] << 8 | p[4]) != n - 5) {
		set_error("decrypt after a lost record", MBEDTLS_ERR_SSL_INVALID_RECORD);
		return false;
	}
	u8 *ctr = d_->ssl.in_ctr;
	u8 base[8];
	std::memcpy(base, ctr, sizeof(base));
	// Whatever is left of the record that failed is of no use.
	d_->in.clear();
	d_->in_off = 0;
	usize at = out.size();
	for (unsigned k = 0; k <= max_lost; k++) {
		std::memcpy(ctr, base, sizeof(base));
		ctr_add(ctr, k);
		out.resize(at);
		if (decrypt(p, n, out)) {
			*lost = k;
			return true;
		}
		d_->in.clear();
		d_->in_off = 0;
		if (k < max_lost)
			undo_alert();
	}
	std::memcpy(ctr, base, sizeof(base));
	out.resize(at);
	return false;
}

} // namespace aa
