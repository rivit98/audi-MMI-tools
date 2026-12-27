// aoa_plan.h - when to start the AOA handshake on a newly inserted phone
// (aoa_host.cpp). Pure, tested by tests/test_aoa_plan.cpp.
//
// The media launcher probes a new device on EP0 and resets it on most
// failures; a handshake inside that probe fails (docs/usb-stack.md). The
// probe ends with usbd_select_config (SET_CONFIGURATION), after which the
// phone's GET_CONFIGURATION reads non-zero. aoa_host polls that every
// kConfigPollMs and starts the handshake kConfigMarginMs after it turns
// non-zero, but never later than kHandshakeFirstMs after the insertion
// (a phone the launcher never configures, or one that does not answer).
#ifndef COMMON_AOA_PLAN_H
#define COMMON_AOA_PLAN_H

#include "types.h"

namespace aoa_plan {

constexpr u32 kHandshakeFirstMs = 4000;  // the cap: the old fixed wait
constexpr u32 kConfigPollMs = 100;
constexpr u32 kConfigMarginMs = 200;

// ms after the insertion at which to start the handshake, the
// configuration having been seen seen_ms after the insertion
constexpr u32 handshake_after(u32 seen_ms)
{
	return seen_ms + kConfigMarginMs < kHandshakeFirstMs ? seen_ms + kConfigMarginMs
	                                                     : kHandshakeFirstMs;
}

// keep polling at since_ms after the insertion? Not once a configuration
// seen now could no longer bring the handshake forward.
constexpr bool keep_polling(u32 since_ms)
{
	return since_ms + kConfigMarginMs < kHandshakeFirstMs;
}

} // namespace aoa_plan

#endif
