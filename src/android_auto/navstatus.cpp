// navstatus.cpp - see navstatus.h. Field numbers: aasdk's
// aap_protobuf/service/navigationstatus/message/*.proto.
#include "navstatus.h"
#include "types.h"

#include "pb.h"

#include <cstdio>

namespace aa {
namespace nav {
namespace {

// NavigationManeuver.NavigationType
const char *const kManeuvers[] = {
	"UNKNOWN", "DEPART", "NAME_CHANGE", "KEEP_LEFT", "KEEP_RIGHT", "TURN_SLIGHT_LEFT",
	"TURN_SLIGHT_RIGHT", "TURN_NORMAL_LEFT", "TURN_NORMAL_RIGHT", "TURN_SHARP_LEFT",
	"TURN_SHARP_RIGHT", "U_TURN_LEFT", "U_TURN_RIGHT", "ON_RAMP_SLIGHT_LEFT",
	"ON_RAMP_SLIGHT_RIGHT", "ON_RAMP_NORMAL_LEFT", "ON_RAMP_NORMAL_RIGHT", "ON_RAMP_SHARP_LEFT",
	"ON_RAMP_SHARP_RIGHT", "ON_RAMP_U_TURN_LEFT", "ON_RAMP_U_TURN_RIGHT", "OFF_RAMP_SLIGHT_LEFT",
	"OFF_RAMP_SLIGHT_RIGHT", "OFF_RAMP_NORMAL_LEFT", "OFF_RAMP_NORMAL_RIGHT", "FORK_LEFT",
	"FORK_RIGHT", "MERGE_LEFT", "MERGE_RIGHT", "MERGE_SIDE_UNSPECIFIED", "ROUNDABOUT_ENTER",
	"ROUNDABOUT_EXIT", "ROUNDABOUT_ENTER_AND_EXIT_CW", "ROUNDABOUT_ENTER_AND_EXIT_CW_WITH_ANGLE",
	"ROUNDABOUT_ENTER_AND_EXIT_CCW", "ROUNDABOUT_ENTER_AND_EXIT_CCW_WITH_ANGLE", "STRAIGHT",
	"FERRY_BOAT", "FERRY_TRAIN", "DESTINATION", "DESTINATION_STRAIGHT", "DESTINATION_LEFT",
	"DESTINATION_RIGHT",
};
// NavigationLane.LaneDirection.Shape
const char *const kShapes[] = {
	"unknown", "straight", "slight_left", "slight_right", "left", "right", "sharp_left",
	"sharp_right", "u_turn_left", "u_turn_right",
};
// NavigationDistance.DistanceUnits (also NextTurnDistanceEvent's)
const char *const kUnits[] = {
	"?", "m", "km", "km_p1", "mi", "mi_p1", "ft", "yd",
};
// NavigationStatus.NavigationStatusEnum
const char *const kStatuses[] = {"UNAVAILABLE", "ACTIVE", "INACTIVE", "REROUTING"};
// NextTurnEvent.TurnSide (1-based)
const char *const kSides[] = {"?", "left", "right", "unspecified"};

template <usize N>
std::string pick(const char *const (&t)[N], u64 v)
{
	if (v < N)
		return t[v];
	return "#" + std::to_string(v);
}

// NextTurnEvent.NextTurnEnum (gaps at 15 and 18)
std::string next_turn(u64 v)
{
	static const char *const t[] = {
		"UNKNOWN", "DEPART", "NAME_CHANGE", "SLIGHT_TURN", "TURN", "SHARP_TURN", "U_TURN",
		"ON_RAMP", "OFF_RAMP", "FORK", "MERGE", "ROUNDABOUT_ENTER", "ROUNDABOUT_EXIT",
		"ROUNDABOUT_ENTER_AND_EXIT", "STRAIGHT", nullptr, "FERRY_BOAT", "FERRY_TRAIN", nullptr,
		"DESTINATION",
	};
	if (v < sizeof t / sizeof t[0] && t[v] != nullptr)
		return t[v];
	return "#" + std::to_string(v);
}

// A string field, quoted, control characters as '?', at most 80 bytes.
std::string quote(const pb::Field &f)
{
	std::string s = "\"";
	for (usize i = 0; i < f.n && i < 80; i++) {
		char c = (char)f.p[i];
		s += (u8)c < 0x20 || c == '"' ? '?' : c;
	}
	if (f.n > 80)
		s += "...";
	return s + "\"";
}

// Walks one message: each field to on(f) (true: known), the unknown ones
// listed after it as " ?fN", " (malformed)" when the wire format breaks.
template <class F>
std::string walk(const u8 *p, usize n, F on)
{
	pb::Reader r(p, n);
	pb::Field f;
	std::string extra;
	while (r.next(f))
		if (!on(f))
			extra += " ?f" + std::to_string(f.num);
	if (!r.ok())
		extra += " (malformed)";
	return extra;
}

void add(std::string &s, const std::string &part, const char *sep = ", ")
{
	if (part.empty())
		return;
	if (!s.empty())
		s += sep;
	s += part;
}

// NavigationDistance: "350 m (shown 350 m)"
std::string distance(const u8 *p, usize n)
{
	i64 meters = -1;
	std::string shown, unit;
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.num == 1 && f.wire == 0)
			meters = (i64)f.v;
		else if (f.num == 2 && f.wire == 2)
			shown = std::string((const char *)f.p, f.n);
		else if (f.num == 3 && f.wire == 0)
			unit = pick(kUnits, f.v);
		else
			return false;
		return true;
	});
	std::string s = meters >= 0 ? std::to_string(meters) + " m" : "? m";
	if (!shown.empty() || !unit.empty())
		s += " (shown " + (shown.empty() ? std::string("?") : shown) + " " + unit + ")";
	return s + extra;
}

// NavigationRoad: "\"Main St\""
std::string road(const u8 *p, usize n)
{
	std::string s;
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.num != 1 || f.wire != 2)
			return false;
		s = quote(f);
		return true;
	});
	return s + extra;
}

// NavigationManeuver: "ROUNDABOUT_ENTER_AND_EXIT_CW exit 2 angle 90"
std::string maneuver(const u8 *p, usize n)
{
	std::string s = "UNKNOWN", more;
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.wire != 0)
			return false;
		if (f.num == 1)
			s = pick(kManeuvers, f.v);
		else if (f.num == 2)
			more += " exit " + std::to_string((i64)f.v);
		else if (f.num == 3)
			more += " angle " + std::to_string((i64)f.v);
		else
			return false;
		return true;
	});
	return s + more + extra;
}

// NavigationLane: "straight+slight_right*" (* = the lane to take)
std::string lane(const u8 *p, usize n)
{
	std::string s;
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.num != 1 || f.wire != 2)
			return false;
		std::string shape = "unknown";
		bool lit = false;
		std::string e = walk(f.p, f.n, [&](const pb::Field &g) {
			if (g.num == 1 && g.wire == 0)
				shape = pick(kShapes, g.v);
			else if (g.num == 2 && g.wire == 0)
				lit = g.v != 0;
			else
				return false;
			return true;
		});
		add(s, shape + (lit ? "*" : "") + e, "+");
		return true;
	});
	return (s.empty() ? std::string("none") : s) + extra;
}

// NavigationStep
std::string step(const u8 *p, usize n)
{
	std::string man, rd, lanes, cue;
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.wire != 2)
			return false;
		if (f.num == 1)
			man = maneuver(f.p, f.n);
		else if (f.num == 2)
			rd = road(f.p, f.n);
		else if (f.num == 3)
			add(lanes, lane(f.p, f.n), "|");
		else if (f.num == 4) {
			std::string e = walk(f.p, f.n, [&](const pb::Field &g) {
				if (g.num != 1 || g.wire != 2)
					return false;
				add(cue, quote(g), " / ");
				return true;
			});
			cue += e;
		} else
			return false;
		return true;
	});
	std::string s = man.empty() ? "(no maneuver)" : man;
	if (!rd.empty())
		s += " onto " + rd;
	if (!lanes.empty())
		s += ", lanes " + lanes;
	if (!cue.empty())
		s += ", cue " + cue;
	return s + extra;
}

std::string state(const u8 *p, usize n)
{
	std::string steps, dests;
	unsigned k = 0;
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.wire != 2)
			return false;
		if (f.num == 1)
			add(steps, "[" + std::to_string(++k) + "] " + step(f.p, f.n), "; ");
		else if (f.num == 2) {
			std::string d;
			std::string e = walk(f.p, f.n, [&](const pb::Field &g) {
				if (g.num != 1 || g.wire != 2)
					return false;
				d = quote(g);
				return true;
			});
			add(dests, "destination " + (d.empty() ? std::string("?") : d) + e, "; ");
		} else
			return false;
		return true;
	});
	std::string s = std::to_string(k) + (k == 1 ? " step" : " steps");
	if (!steps.empty())
		s += ": " + steps;
	if (!dests.empty())
		s += "; " + dests;
	return s + extra;
}

std::string position(const u8 *p, usize n)
{
	std::string s;
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.wire != 2)
			return false;
		if (f.num == 1) {           // NavigationStepDistance
			std::string d, t;
			std::string e = walk(f.p, f.n, [&](const pb::Field &g) {
				if (g.num == 1 && g.wire == 2)
					d = distance(g.p, g.n);
				else if (g.num == 2 && g.wire == 0)
					t = std::to_string((i64)g.v) + " s";
				else
					return false;
				return true;
			});
			std::string part = "next step " + (d.empty() ? std::string("?") : d);
			if (!t.empty())
				part += " in " + t;
			add(s, part + e);
		} else if (f.num == 2) {    // NavigationDestinationDistance
			std::string d, eta, t;
			std::string e = walk(f.p, f.n, [&](const pb::Field &g) {
				if (g.num == 1 && g.wire == 2)
					d = distance(g.p, g.n);
				else if (g.num == 2 && g.wire == 2)
					eta = quote(g);
				else if (g.num == 3 && g.wire == 0)
					t = std::to_string((i64)g.v) + " s";
				else
					return false;
				return true;
			});
			std::string part = "destination " + (d.empty() ? std::string("?") : d);
			if (!eta.empty())
				part += ", ETA " + eta;
			if (!t.empty())
				part += " in " + t;
			add(s, part + e);
		} else if (f.num == 3) {
			add(s, "on " + road(f.p, f.n));
		} else
			return false;
		return true;
	});
	return (s.empty() ? std::string("(empty)") : s) + extra;
}

std::string status(const u8 *p, usize n)
{
	std::string s = "?";
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.num != 1 || f.wire != 0)
			return false;
		s = pick(kStatuses, f.v);
		return true;
	});
	return s + extra;
}

// NavigationNextTurnEvent (deprecated)
std::string turn_event(const u8 *p, usize n)
{
	std::string s;
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.num == 1 && f.wire == 2)
			add(s, "road " + quote(f));
		else if (f.num == 2 && f.wire == 0)
			add(s, "side " + pick(kSides, f.v));
		else if (f.num == 3 && f.wire == 0)
			add(s, next_turn(f.v));
		else if (f.num == 4 && f.wire == 2) {
			bool png = f.n >= 4 && f.p[0] == 0x89 && f.p[1] == 'P' && f.p[2] == 'N' && f.p[3] == 'G';
			add(s, "image " + std::to_string(f.n) + " bytes" + (png ? " PNG" : ""));
		} else if (f.num == 5 && f.wire == 0)
			add(s, "turn number " + std::to_string((i64)f.v));
		else if (f.num == 6 && f.wire == 0)
			add(s, "turn angle " + std::to_string((i64)f.v));
		else
			return false;
		return true;
	});
	return (s.empty() ? std::string("(empty)") : s) + extra;
}

// NavigationNextTurnDistanceEvent (deprecated)
std::string distance_event(const u8 *p, usize n)
{
	std::string s;
	i64 e3 = -1;
	std::string unit;
	std::string extra = walk(p, n, [&](const pb::Field &f) {
		if (f.wire != 0)
			return false;
		if (f.num == 1)
			add(s, std::to_string((i64)f.v) + " m");
		else if (f.num == 2)
			add(s, "in " + std::to_string((i64)f.v) + " s");
		else if (f.num == 3)
			e3 = (i64)f.v;
		else if (f.num == 4)
			unit = pick(kUnits, f.v);
		else
			return false;
		return true;
	});
	if (e3 >= 0 || !unit.empty()) {
		char b[48];
		std::snprintf(b, sizeof b, "shown %.1f %s", e3 >= 0 ? e3 / 1000.0 : 0.0, unit.c_str());
		add(s, b);
	}
	return (s.empty() ? std::string("(empty)") : s) + extra;
}

} // namespace

std::string message_name(u16 id)
{
	switch (id) {
	case kStart: return "START";
	case kStop: return "STOP";
	case kStatus: return "STATUS";
	case kTurnEvent: return "TURN_EVENT";
	case kDistanceEvent: return "DISTANCE_EVENT";
	case kState: return "STATE";
	case kPosition: return "CURRENT_POSITION";
	}
	char b[8];
	std::snprintf(b, sizeof b, "0x%04x", id);
	return b;
}

std::string describe(u16 id, const u8 *p, usize n)
{
	std::string body;
	switch (id) {
	case kStatus: body = status(p, n); break;
	case kTurnEvent: body = turn_event(p, n); break;
	case kDistanceEvent: body = distance_event(p, n); break;
	case kState: body = state(p, n); break;
	case kPosition: body = position(p, n); break;
	case kStart:
	case kStop:
		if (n == 0)
			return message_name(id);
		body = std::to_string(n) + " bytes";
		break;
	default:
		body = std::to_string(n) + " bytes";
		break;
	}
	return message_name(id) + ": " + body;
}

std::string hex(const u8 *p, usize n, usize max)
{
	std::string s;
	char b[4];
	for (usize i = 0; i < n && i < max; i++) {
		std::snprintf(b, sizeof b, i ? " %02x" : "%02x", p[i]);
		s += b;
	}
	if (n > max)
		s += " ...";
	return s;
}

} // namespace nav
} // namespace aa
