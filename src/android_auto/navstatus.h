// navstatus.h - Android Auto's turn-by-turn data for an instrument cluster
// (NavigationStatusService, aasdk's aap_protobuf/service/navigationstatus),
// read into one log line per message. The head unit advertises the service
// with type ENUM (data, no pictures); the phone then sends the messages
// below on that channel and expects no answer.
//
//   0x8001 START, 0x8002 STOP          no fields
//   0x8003 STATUS                      UNAVAILABLE / ACTIVE / INACTIVE / REROUTING
//   0x8006 STATE                       the steps (maneuver, road, lanes, cue)
//                                      and the destinations
//   0x8007 CURRENT_POSITION            distance / time to the next step, to
//                                      each destination (ETA), the current road
//   0x8004 TURN_EVENT, 0x8005 DISTANCE_EVENT   deprecated, older phones
//
// Pure: no session, no logging.
#ifndef ANDROID_AUTO_NAVSTATUS_H
#define ANDROID_AUTO_NAVSTATUS_H

#include "types.h"

#include <string>

namespace aa {
namespace nav {

constexpr u16 kStart = 0x8001;
constexpr u16 kStop = 0x8002;
constexpr u16 kStatus = 0x8003;
constexpr u16 kTurnEvent = 0x8004;
constexpr u16 kDistanceEvent = 0x8005;
constexpr u16 kState = 0x8006;
constexpr u16 kPosition = 0x8007;

// NavigationStatusService.InstrumentClusterType
constexpr unsigned kTypeImage = 1;
constexpr unsigned kTypeEnum = 2;

// "STATE", "CURRENT_POSITION", ... or "0x8009" for an unknown id.
std::string message_name(u16 id);

// The message as text, e.g. "STATE: 2 steps: [1] TURN_NORMAL_RIGHT onto
// \"Main St\", lanes left/straight*; [2] DESTINATION; destination \"...\"".
// Malformed protobuf: the name and "malformed".
std::string describe(u16 id, const u8 *p, usize n);

// Up to max bytes as hex ("0a 05 ..."), "..." appended when cut.
std::string hex(const u8 *p, usize n, usize max);

} // namespace nav
} // namespace aa

#endif
