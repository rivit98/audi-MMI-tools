// tls.h - the head unit's TLS 1.2 client (mbedTLS) over memory, no socket.
//
// Android Auto tunnels the handshake through control messages
// (ENCAPSULATED_SSL) and afterwards sends each encrypted frame's payload as
// TLS records. So this class only turns bytes into bytes:
//   handshake(): peer handshake bytes in, ours out, until done
//   encrypt():   plaintext in, records out
//   decrypt():   records in, plaintext out
//
// The head unit is the client and authenticates with its certificate; the
// phone's certificate is not checked (aasdk doesn't either).
#ifndef ANDROID_AUTO_TLS_H
#define ANDROID_AUTO_TLS_H

#include <cstddef>
#include "types.h"
#include <memory>
#include <string>
#include <vector>

namespace aa {

class Tls {
public:
	enum class Step { More, Done, Failed };

	Tls();
	~Tls();
	Tls(const Tls &) = delete;
	Tls &operator=(const Tls &) = delete;

	// cert_pem / key_pem: the head unit's certificate and private key.
	// chacha_only: restrict offered ciphersuites to ChaCha20-Poly1305
	// (session.h, Config::tls_chacha_only).
	// false (with *err) if they don't parse or mbedTLS won't set up.
	bool init(const std::string &cert_pem, const std::string &key_pem, std::string *err,
	          bool chacha_only = false);

	// Feed the phone's handshake bytes (none for the first call); appends
	// what to send back to out, possibly nothing.
	Step handshake(const u8 *in, usize n, std::vector<u8> &out);
	bool done() const;

	// Appends the TLS records for p[0..n) to out.
	bool encrypt(const u8 *p, usize n, std::vector<u8> &out);
	// Appends the plaintext of whatever complete records p[0..n) finishes
	// (a record may span calls) to out.
	bool decrypt(const u8 *p, usize n, std::vector<u8> &out);
	// After decrypt() failed: the records mbedTLS wrote for the peer (a
	// fatal alert, bad_record_mac for a record that would not
	// authenticate), encrypted with our side's keys; empty if none. It
	// takes a sequence number, so nothing we encrypt after it would
	// authenticate on the peer either.
	const std::vector<u8> &alert() const { return alert_; }
	// Forget that alert: our outgoing sequence number goes back to what it
	// was before the failed decrypt(), so the peer still accepts what we
	// send next. For a record lost on the way rather than an attack.
	void undo_alert();
	// After a record failed (bytes lost below us): decrypts the next
	// record p[0..n), trying the incoming sequence number moved on by 0,
	// 1, ... max_lost records (those lost with the failed one). On success
	// *lost = the records skipped. On failure the counter stays where it
	// was and alert() holds the alert of the last try.
	bool decrypt_lost(const u8 *p, usize n, std::vector<u8> &out, unsigned max_lost,
	                  unsigned *lost);

	// The last mbedTLS error as text, and the negotiated suite.
	const std::string &error() const { return error_; }
	std::string suite() const;
	// Unconsumed ciphertext bytes buffered waiting for a complete record.
	usize in_pending() const;

	// mbedTLS's own trace (handshake steps) at this level to log_msg: 0
	// off, 1 errors, 2 state changes, 3+ verbose.
	static void set_debug(int level);

private:
	struct Impl;
	std::unique_ptr<Impl> d_;
	std::string           error_;
	std::vector<u8>       alert_;
	u8                    out_ctr_[8] = {};   // cur_out_ctr before the last decrypt()

	void set_error(const char *what, int rc);
};

// Entropy for the random generator; platform-specific (tls.cpp). The unit
// has no /dev/random.
int entropy_source(void *data, u8 *out, usize len, usize *olen);

} // namespace aa

#endif
