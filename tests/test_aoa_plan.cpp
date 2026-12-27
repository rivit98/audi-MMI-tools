// test_aoa_plan.cpp - when aoa_host starts the AOA handshake (src/common/aoa_plan.h).
#include "check.h"
#include "types.h"

#include "aoa_plan.h"

using namespace aoa_plan;

int main()
{
	// configured early: handshake the margin after it
	CHECK_EQ(handshake_after(0), kConfigMarginMs);
	CHECK_EQ(handshake_after(700), 700u + kConfigMarginMs);
	// configured late: never later than the old fixed wait
	CHECK_EQ(handshake_after(kHandshakeFirstMs - kConfigMarginMs), kHandshakeFirstMs);
	CHECK_EQ(handshake_after(kHandshakeFirstMs), kHandshakeFirstMs);
	CHECK_EQ(handshake_after(10000), kHandshakeFirstMs);
	// polling stops once it can no longer bring the handshake forward
	CHECK(keep_polling(0));
	CHECK(keep_polling(kHandshakeFirstMs - kConfigMarginMs - 1));
	CHECK(!keep_polling(kHandshakeFirstMs - kConfigMarginMs));
	CHECK(!keep_polling(kHandshakeFirstMs));
	// every poll result is between the first poll and the cap
	for (u32 t = 0; t < kHandshakeFirstMs; t += kConfigPollMs) {
		CHECK(handshake_after(t) > t || t >= kHandshakeFirstMs - kConfigMarginMs);
		CHECK(handshake_after(t) <= kHandshakeFirstMs);
	}
	CHECK_DONE();
}
