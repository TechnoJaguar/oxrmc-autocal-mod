// Configuration file: ini parser/writer and by-name access to every setting.
#include "runtime.h"
#include "runtime_internal.h"
#include "../shared/log.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <mutex>
#include <system_error>
#include <unordered_map>

#include <windows.h>
#include <shlobj.h>

namespace ovrmc {

namespace {

constexpr size_t kMaxConfigBytes = 4u * 1024u * 1024u;
constexpr size_t kMaxLineLength = 4096;

// ---------------------------------------------------------------- string helpers

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }

std::string_view trimView(std::string_view s) {
	while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
	while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
	return s;
}

std::string lower(std::string_view s) {
	std::string r(s);
	for (char& c : r)
		if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
	return r;
}

bool parseBool(std::string_view text, bool& out) {
	const std::string v = lower(trimView(text));
	if (v == "1" || v == "true" || v == "yes" || v == "on") { out = true; return true; }
	if (v == "0" || v == "false" || v == "no" || v == "off") { out = false; return true; }
	return false;
}

bool parseDouble(std::string_view text, double& out) {
	std::string v(trimView(text));
	if (v.empty() || v.size() > 64) return false;
	// tolerate a decimal comma ("0,5")
	if (v.find('.') == std::string::npos && std::count(v.begin(), v.end(), ',') == 1) *std::find(v.begin(), v.end(), ',') = '.';
	const char* first = v.data();
	const char* last = v.data() + v.size();
	if (*first == '+') ++first;
	double d = 0;
	const auto r = std::from_chars(first, last, d);
	if (r.ec != std::errc() || r.ptr != last || !std::isfinite(d)) return false;
	out = d;
	return true;
}

std::string formatDouble(double v) {
	if (!std::isfinite(v) || v == 0) return "0";
	char buf[64];
	const auto r = std::to_chars(buf, buf + sizeof(buf), v); // shortest round-trip form
	if (r.ec != std::errc()) return "0";
	return std::string(buf, r.ptr);
}

double wrapDegrees(double a) {
	a = std::fmod(a, 360.0);
	if (a > 180.0) a -= 360.0;
	if (a <= -180.0) a += 360.0;
	return a;
}

struct TypeName { const char* name; TrackerType type; };
const TypeName kTrackerTypes[] = {
	{"physical", TrackerType::Physical}, {"yaw", TrackerType::Yaw},       {"srs", TrackerType::Srs},
	{"flypt", TrackerType::FlyPt},       {"rotovr", TrackerType::RotoVr},
	// OXRMC names for physical reference devices
	{"controller", TrackerType::Physical}, {"vive", TrackerType::Physical},
};

// ---------------------------------------------------------------- key table

struct Entry {
	std::string section;
	std::string key;
	std::string comment; // lines separated by '\n', written above the key when it is first created
	std::function<std::string(const Settings&)> get;
	std::function<bool(Settings&, std::string_view)> set;
};

using BoolRef = std::function<bool&(Settings&)>;
using DoubleRef = std::function<double&(Settings&)>;
using IntRef = std::function<int&(Settings&)>;

struct Table {
	std::vector<Entry> entries;
	std::unordered_map<std::string, size_t> index;       // "section.key" -> entries index
	std::unordered_map<std::string, std::string> sectionComments;
	std::vector<std::string> sections;                   // in file order

	void add(const char* section, const char* key, const char* comment, std::function<std::string(const Settings&)> get,
	         std::function<bool(Settings&, std::string_view)> set) {
		if (std::find(sections.begin(), sections.end(), section) == sections.end()) sections.emplace_back(section);
		index.emplace(std::string(section) + "." + key, entries.size());
		entries.push_back(Entry{section, key, comment, std::move(get), std::move(set)});
	}

	void addBool(const char* section, const char* key, const char* comment, BoolRef ref) {
		add(section, key, comment,
		    [ref](const Settings& s) { return std::string(ref(const_cast<Settings&>(s)) ? "1" : "0"); },
		    [ref](Settings& s, std::string_view v) {
			    bool b = false;
			    if (!parseBool(v, b)) return false;
			    ref(s) = b;
			    return true;
		    });
	}

	void addDouble(const char* section, const char* key, const char* comment, double lo, double hi, DoubleRef ref,
	               bool wrapAngle = false) {
		add(section, key, comment, [ref](const Settings& s) { return formatDouble(ref(const_cast<Settings&>(s))); },
		    [ref, lo, hi, wrapAngle](Settings& s, std::string_view v) {
			    double d = 0;
			    if (!parseDouble(v, d)) return false;
			    ref(s) = wrapAngle ? wrapDegrees(d) : std::clamp(d, lo, hi);
			    return true;
		    });
	}

	void addInt(const char* section, const char* key, const char* comment, int lo, int hi, IntRef ref) {
		add(section, key, comment, [ref](const Settings& s) { return std::to_string(ref(const_cast<Settings&>(s))); },
		    [ref, lo, hi](Settings& s, std::string_view v) {
			    double d = 0;
			    if (!parseDouble(v, d)) return false;
			    ref(s) = static_cast<int>(std::lround(std::clamp(d, static_cast<double>(lo), static_cast<double>(hi))));
			    return true;
		    });
	}
};

const char* shortcutComment(Action a) {
	switch (a) {
	case Action::ToggleActive: return "GENERAL\n(re)activate and deactivate motion compensation";
	case Action::Calibrate: return "calibrate neutral pose for reference tracker";
	case Action::LockReferencePose: return "lock/release reference pose within VR playspace";
	case Action::TranslationFilterInc: return "FILTER\nincrease / decrease filter strength";
	case Action::ToggleStabilizer: return "STABILIZER";
	case Action::OffsetForward: return "VIRTUAL TRACKER\nmodify offset values for virtual tracker (by 1 cm)";
	case Action::RotateRight: return "modify rig orientation on yaw axis (by 1 arc degree)";
	case Action::TogglePoseModifier: return "toggle pose modifier on/off";
	case Action::ToggleControllers: return "toggle compensation of controllers / other tracked devices on/off";
	case Action::SaveConfig: return "CONFIG\nwrite current settings into this file";
	case Action::ReloadConfig: return "reload configuration from this file";
	case Action::ToggleVerboseLogging: return "DEBUG\nenable/disable verbose logging";
	case Action::ToggleRecording: return "enable/disable writing of tracker telemetry into .csv file";
	case Action::LogTrackerPose: return "log current tracker pose";
	default: return "";
	}
}

Table buildTable() {
	Table t;
	t.sectionComments = {
		{"tracker", ""},
		{"shortcuts",
		 "key names are combined with '+' (no spaces), e.g. CTRL+SHIFT+HOME; NONE = not assigned\n"
		 "modifiers: CTRL SHIFT ALT (LCTRL RCTRL LSHIFT RSHIFT LALT RALT); keys: A-Z 0-9 F1-F24 INS DEL HOME END\n"
		 "PGUP PGDN UP DOWN LEFT RIGHT PLUS MINUS PERIOD COMMA SEMICOLON QUOTE SLASH BACKSLASH BACKQUOTE\n"
		 "OPENBRACKET CLOSEBRACKET TAB CAPS BACK RETURN ESC SPACE NUM0-NUM9 NUMADD NUMSUBTRACT NUMMULTIPLY\n"
		 "NUMDIVIDE NUMDECIMAL NUMSEPARATOR NUMLOCK PRTSC SCROLL PAUSE CLR SELECT PRINT HELP EXEC"},
		{"pose_modifier",
		 "factors to increase/decrease the compensation effect for individual axes/directions\n"
		 "tracker_* factors are applied to the reference movement, hmd_* factors to the compensation of the hmd"},
	};

	// [startup]
	t.addBool("startup", "enabled", "set to 0: disable motion compensation globally", [](Settings& s) -> bool& { return s.general.enabled; });
	t.addBool("startup", "drive_marker_device",
	          "if the motionPose driver's virtual controller (axis marker) is present, show it at this driver's reference pose",
	          [](Settings& s) -> bool& { return s.general.driveMarker; });
	t.addBool("startup", "show_marker", "show (1) or hide (0) the marker device's axis arrows",
	          [](Settings& s) -> bool& { return s.general.showMarker; });
	t.addBool("startup", "dashboard_companion", "start the in-headset dashboard tab (status, activate, recalibrate, setup wizard) with SteamVR",
	          [](Settings& s) -> bool& { return s.general.dashboardCompanion; });
	t.addBool("startup", "wizard_completed", "set to 0 to run the setup wizard again on the next SteamVR start",
	          [](Settings& s) -> bool& { return s.general.wizardCompleted; });
	t.addBool("startup", "auto_activate", "activate motion compensation automatically after startup",
	          [](Settings& s) -> bool& { return s.general.autoActivate; });
	t.addDouble("startup", "auto_activate_delay", "delay for auto activation in seconds (after the hmd is first seen)", 0.0, 3600.0,
	            [](Settings& s) -> double& { return s.general.autoActivateDelay; });
	t.addBool("startup", "auto_activate_countdown", "set to 0: disable audible countdown before auto activation",
	          [](Settings& s) -> bool& { return s.general.autoActivateCountdown; });
	t.addBool("startup", "compensate_controllers", "compensate motion controllers / other trackers alongside hmd position",
	          [](Settings& s) -> bool& { return s.general.compensateControllers; });
	t.addBool("startup", "audio_feedback", "set to 0: disable audible feedback", [](Settings& s) -> bool& { return s.general.audioFeedback; });

	// [compensation]
	t.addBool("compensation", "rotation", "set to 0: compensate translation only", [](Settings& s) -> bool& { return s.general.compensateRotation; });
	t.addBool("compensation", "zero_velocities", "report zero velocities for compensated devices (legacy option)",
	          [](Settings& s) -> bool& { return s.general.zeroVelocities; });
	t.addBool("compensation", "align_timestamps", "extrapolate the reference tracker pose to the timestamp of the compensated pose",
	          [](Settings& s) -> bool& { return s.general.alignTimestamps; });

	// [tracker]
	t.add("tracker", "type", "supported modes for 'type': physical, yaw, srs, flypt and rotovr",
	      [](const Settings& s) {
		      for (const auto& n : kTrackerTypes)
			      if (n.type == s.tracker.type) return std::string(n.name);
		      return std::string("physical");
	      },
	      [](Settings& s, std::string_view v) {
		      const std::string name = lower(trimView(v));
		      for (const auto& n : kTrackerTypes) {
			      if (name == n.name) {
				      s.tracker.type = n.type;
				      return true;
			      }
		      }
		      return false;
	      });
	t.add("tracker", "serial", "physical tracker: serial number of the reference device, empty = first generic tracker found",
	      [](const Settings& s) { return s.tracker.serial; },
	      [](Settings& s, std::string_view v) {
		      const std::string_view tv = trimView(v);
		      if (tv.size() > 59) return false; // DeviceStatus::serial holds 59 characters
		      for (const char c : tv)
			      if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) return false;
		      s.tracker.serial = std::string(tv);
		      return true;
	      });
	t.addDouble("tracker", "offset_forward",
	            "offset for center of rotation (cor) of motion rig in relation to hmd position\n"
	            "used for virtual tracker position (yaw, srs, flypt, rotovr), values in cm\n"
	            "oriented in relation to hmd's forward direction (gravity-aligned)\n"
	            "positive yaw angle value (in degrees) is rotating the forward vector to the left (counterclockwise)",
	            -1000.0, 1000.0, [](Settings& s) -> double& { return s.tracker.offsetForward; });
	t.addDouble("tracker", "offset_down", "", -1000.0, 1000.0, [](Settings& s) -> double& { return s.tracker.offsetDown; });
	t.addDouble("tracker", "offset_right", "", -1000.0, 1000.0, [](Settings& s) -> double& { return s.tracker.offsetRight; });
	t.addDouble("tracker", "offset_yaw_angle", "", -180.0, 180.0, [](Settings& s) -> double& { return s.tracker.offsetYaw; }, true);
	t.addBool("tracker", "non_neutral_calibration", "incorporate current virtual tracker pose into cor calibration (hmd + offset)",
	          [](Settings& s) -> bool& { return s.tracker.nonNeutralCalibration; });
	t.addDouble("tracker", "constant_pitch_angle", "compensate for a constant offset (in degrees) on the pitch axis in virtual tracker input data",
	            -180.0, 180.0, [](Settings& s) -> double& { return s.tracker.constantPitch; });
	t.addDouble("tracker", "connection_timeout",
	            "recovery time before deactivation after tracker connection loss, in seconds, negative value: deactivated", -1.0, 3600.0,
	            [](Settings& s) -> double& { return s.tracker.connectionTimeout; });
	t.addDouble("tracker", "connection_check", "interval to check virtual tracker connection, in seconds, 0.0: deactivated", 0.0, 3600.0,
	            [](Settings& s) -> double& { return s.tracker.connectionCheck; });
	{
		static const struct { const char* key; int index; } kGains[] = {
			{"gain_sway", kSway}, {"gain_surge", kSurge}, {"gain_heave", kHeave}, {"gain_yaw", kYaw}, {"gain_roll", kRoll}, {"gain_pitch", kPitch}};
		bool first = true;
		for (const auto& g : kGains) {
			const int index = g.index;
			t.addDouble("tracker", g.key,
			            first ? "virtual tracker: factor applied to each telemetry axis before use, negative value inverts the axis\n"
			                    "(set by the setup wizard's automatic calibration)" : "",
			            -10.0, 10.0, [index](Settings& s) -> double& { return s.tracker.gain[static_cast<size_t>(index)]; });
			first = false;
		}
	}
	t.add("tracker", "telemetry_latency_ms",
	      "virtual tracker: milliseconds the real rig lags behind the telemetry (negative: telemetry lags the rig), -250..250",
	      [](const Settings& s) {
		      // tenths of a millisecond, written without the C locale (the host process may have changed it)
		      return formatDouble(std::round(s.tracker.latency * 10000.0) / 10.0);
	      },
	      [](Settings& s, std::string_view v) {
		      double ms = 0;
		      if (!parseDouble(v, ms)) return false;
		      s.tracker.latency = (ms < -250.0 ? -250.0 : (ms > 250.0 ? 250.0 : ms)) / 1000.0;
		      return true;
	      });
	t.add("tracker", "room_setup", "room setup the saved cor pose was locked in (written by the driver; if SteamVR's room setup is\nredone, the driver says so at the next start instead of using a pose that may have moved)",
	      [](const Settings& s) { return s.tracker.roomSetup; },
	      [](Settings& s, std::string_view v) {
		      const std::string_view tv = trimView(v);
		      if (tv.size() > 120) return false;
		      for (const char c : tv)
			      if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) return false;
		      s.tracker.roomSetup = std::string(tv);
		      return true;
	      });
	t.addBool("tracker", "load_ref_pose_from_file", "load saved cor pose instead of recalibration with headset + offset",
	          [](Settings& s) -> bool& { return s.tracker.loadRefPoseFromFile; });
	t.addDouble("tracker", "cor_x", "KEYS STARTING WITH cor_ ARE NOT SUITED FOR MANUAL MODIFICATION!\nsaved cor pose (position in m, quaternion a=w b=x c=y d=z)",
	            -1000.0, 1000.0, [](Settings& s) -> double& { return s.tracker.savedRef.p.x; });
	t.addDouble("tracker", "cor_y", "", -1000.0, 1000.0, [](Settings& s) -> double& { return s.tracker.savedRef.p.y; });
	t.addDouble("tracker", "cor_z", "", -1000.0, 1000.0, [](Settings& s) -> double& { return s.tracker.savedRef.p.z; });
	t.addDouble("tracker", "cor_a", "", -1.0, 1.0, [](Settings& s) -> double& { return s.tracker.savedRef.q.w; });
	t.addDouble("tracker", "cor_b", "", -1.0, 1.0, [](Settings& s) -> double& { return s.tracker.savedRef.q.x; });
	t.addDouble("tracker", "cor_c", "", -1.0, 1.0, [](Settings& s) -> double& { return s.tracker.savedRef.q.y; });
	t.addDouble("tracker", "cor_d", "", -1.0, 1.0, [](Settings& s) -> double& { return s.tracker.savedRef.q.z; });

	// [translation_filter] / [rotation_filter]
	t.addDouble("translation_filter", "strength",
	            "value between 0.0 (filter off) and 1.0 (initial location is never changed), higher value increases smoothing and latency", 0.0,
	            1.0, [](Settings& s) -> double& { return s.filter.translationStrength; });
	t.addInt("translation_filter", "order", "single (1), double (2) or triple (3) exponential moving average filter", 1, 3,
	         [](Settings& s) -> int& { return s.filter.translationOrder; });
	t.addDouble("translation_filter", "vertical_factor", "factor for modifying filtering in vertical direction (>= 0.0)", 0.0, 100.0,
	            [](Settings& s) -> double& { return s.filter.verticalFactor; });
	t.addDouble("rotation_filter", "strength",
	            "value between 0.0 (filter off) and 1.0 (initial rotation is never changed), higher value increases smoothing and latency", 0.0,
	            1.0, [](Settings& s) -> double& { return s.filter.rotationStrength; });
	t.addInt("rotation_filter", "order", "single (1), double (2) or triple (3) slerp filter", 1, 3,
	         [](Settings& s) -> int& { return s.filter.rotationOrder; });

	// [input_stabilizer]
	t.addBool("input_stabilizer", "enabled",
	          "instead of reading only the current input value of a virtual tracker, the input data is continuously sampled\n"
	          "and a low pass filter is applied before the translational/rotational filter stage",
	          [](Settings& s) -> bool& { return s.stabilizer.enabled; });
	t.addDouble("input_stabilizer", "strength", "value between 0.0 (filtering off) and 1.0, higher value increases smoothing and latency", 0.0,
	            1.0, [](Settings& s) -> double& { return s.stabilizer.strength; });
	struct DofName { const char* name; DofIndex index; };
	static const DofName kDofs[] = {{"roll", kRoll}, {"pitch", kPitch}, {"yaw", kYaw}, {"surge", kSurge}, {"sway", kSway}, {"heave", kHeave}};
	for (const auto& d : kDofs) {
		const DofIndex i = d.index;
		t.addDouble("input_stabilizer", d.name, i == kRoll ? "factors (>= 0) to modify filter strength for individual dof(s)" : "", 0.0, 100.0,
		            [i](Settings& s) -> double& { return s.stabilizer.factor[i]; });
	}

	// [pose_modifier]
	t.addBool("pose_modifier", "enabled", "enable modification of motion compensation pose", [](Settings& s) -> bool& { return s.modifier.enabled; });
	for (const auto& d : kDofs) {
		const DofIndex i = d.index;
		const char* comment = i == kRoll ? "modify rotational compensation at tracker position"
		                                 : (i == kSurge ? "modify translational compensation at tracker position" : "");
		t.addDouble("pose_modifier", (std::string("tracker_") + d.name).c_str(), comment, 0.0, 100.0,
		            [i](Settings& s) -> double& { return s.modifier.tracker[i]; });
	}
	for (const auto& d : kDofs) {
		const DofIndex i = d.index;
		const char* comment =
			i == kRoll ? "modify rotational compensation at hmd position" : (i == kSurge ? "modify translational compensation at hmd position" : "");
		t.addDouble("pose_modifier", (std::string("hmd_") + d.name).c_str(), comment, 0.0, 100.0,
		            [i](Settings& s) -> double& { return s.modifier.hmd[i]; });
	}

	// [shortcuts]
	for (uint32_t a = 1; a < static_cast<uint32_t>(Action::Count); ++a) {
		const Action action = static_cast<Action>(a);
		const char* name = actionName(action);
		if (!name) continue;
		t.add("shortcuts", name, shortcutComment(action),
		      [action](const Settings& s) {
			      const auto it = s.shortcuts.find(action);
			      return it == s.shortcuts.end() || it->second.empty() ? std::string("NONE") : it->second;
		      },
		      [action](Settings& s, std::string_view v) {
			      detail::ParsedShortcut parsed;
			      if (!detail::parseShortcut(v, parsed)) return false;
			      s.shortcuts[action] = detail::normalizeShortcut(v);
			      return true;
		      });
	}
	t.add("shortcuts", "fast_modifier", "additional modifier(s) for faster filter, stabilizer and cor offset manipulation",
	      [](const Settings& s) { return s.fastModifier.empty() ? std::string("NONE") : s.fastModifier; },
	      [](Settings& s, std::string_view v) {
		      detail::ParsedShortcut parsed;
		      if (!detail::parseShortcut(v, parsed)) return false;
		      s.fastModifier = detail::normalizeShortcut(v);
		      return true;
	      });

	// [debug]
	t.addBool("debug", "log_verbose", "write debug level log entries", [](Settings& s) -> bool& { return s.general.verboseLogging; });
	return t;
}

const Table& table() {
	static const Table* t = new Table(buildTable()); // intentionally leaked: no static destruction order issues
	return *t;
}

const Entry* findEntry(std::string_view sectionDotKey) {
	const Table& t = table();
	const auto it = t.index.find(lower(trimView(sectionDotKey)));
	return it == t.index.end() ? nullptr : &t.entries[it->second];
}

// ---------------------------------------------------------------- ini lines

enum class LineKind { Blank, Comment, Section, KeyValue, Garbage };

struct ParsedLine {
	LineKind kind = LineKind::Garbage;
	std::string name;       // lower-cased section or key name
	size_t valueBegin = 0;  // [valueBegin, valueEnd) is the value text within the line
	size_t valueEnd = 0;
};

ParsedLine parseLine(std::string_view line) {
	ParsedLine r;
	if (line.size() > kMaxLineLength) return r;
	size_t i = 0;
	while (i < line.size() && isSpace(line[i])) ++i;
	if (i == line.size()) { r.kind = LineKind::Blank; return r; }
	if (line[i] == ';' || line[i] == '#') { r.kind = LineKind::Comment; return r; }
	if (line[i] == '[') {
		const size_t close = line.find(']', i);
		if (close == std::string_view::npos) return r;
		r.name = lower(trimView(line.substr(i + 1, close - i - 1)));
		if (r.name.empty()) return r;
		const std::string_view rest = trimView(line.substr(close + 1));
		if (!rest.empty() && rest.front() != ';' && rest.front() != '#') return r;
		r.kind = LineKind::Section;
		return r;
	}
	const size_t eq = line.find('=', i);
	if (eq == std::string_view::npos) return r;
	r.name = lower(trimView(line.substr(i, eq - i)));
	if (r.name.empty() || r.name.find_first_of(" \t[];#") != std::string::npos) return r;
	size_t vb = eq + 1;
	while (vb < line.size() && isSpace(line[vb])) ++vb;
	size_t ve = line.size();
	for (size_t k = vb; k < line.size(); ++k) { // inline comment: ';' or '#' at value start or after whitespace
		if ((line[k] == ';' || line[k] == '#') && (k == vb || isSpace(line[k - 1]))) { ve = k; break; }
	}
	while (ve > vb && isSpace(line[ve - 1])) --ve;
	r.kind = LineKind::KeyValue;
	r.valueBegin = vb;
	r.valueEnd = ve;
	return r;
}

void splitLines(std::string_view content, std::vector<std::string>& lines, bool& crlf) {
	if (content.size() >= 3 && content.substr(0, 3) == "\xEF\xBB\xBF") content.remove_prefix(3);
	crlf = content.find("\r\n") != std::string_view::npos || content.find('\n') == std::string_view::npos;
	size_t pos = 0;
	while (pos < content.size()) {
		size_t nl = content.find('\n', pos);
		if (nl == std::string_view::npos) nl = content.size();
		std::string_view line = content.substr(pos, nl - pos);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		lines.emplace_back(line);
		pos = nl + 1;
	}
}

void appendComment(std::vector<std::string>& out, const std::string& comment) {
	size_t pos = 0;
	while (pos < comment.size()) {
		size_t nl = comment.find('\n', pos);
		if (nl == std::string::npos) nl = comment.size();
		out.push_back("; " + comment.substr(pos, nl - pos));
		pos = nl + 1;
	}
}

// Updates `lines` (an existing file, possibly empty) so that it holds all values of `settings`.
void renderConfig(std::vector<std::string>& lines, const Settings& settings) {
	const Table& t = table();
	if (lines.empty()) {
		lines.push_back("; OpenVR-MotionCompensation configuration");
		lines.push_back("; changes are picked up on SteamVR start or with the reload_config shortcut");
	}

	// 1. update keys that are already present, in place
	std::vector<bool> found(t.entries.size(), false);
	Settings scratch = settings;
	std::string section;
	for (std::string& line : lines) {
		const ParsedLine p = parseLine(line);
		if (p.kind == LineKind::Section) { section = p.name; continue; }
		if (p.kind != LineKind::KeyValue || section.empty()) continue;
		const auto it = t.index.find(section + "." + p.name);
		if (it == t.index.end()) continue;
		const Entry& e = t.entries[it->second];
		found[it->second] = true;
		const std::string value = e.get(settings);
		const std::string old = line.substr(p.valueBegin, p.valueEnd - p.valueBegin);
		// keep the user's spelling ("0.50") if it already means the same value
		if (old == value || (e.set(scratch, old) && e.get(scratch) == value)) continue;
		std::string updated = line.substr(0, p.valueBegin);
		if (p.valueBegin == p.valueEnd && !updated.empty() && updated.back() == '=') updated += ' ';
		updated += value;
		if (p.valueEnd < line.size() && p.valueEnd == p.valueBegin) updated += ' ';
		updated += line.substr(p.valueEnd);
		line = std::move(updated);
	}

	// 2. add missing keys at the end of their section (creating the section if needed)
	for (const std::string& sec : t.sections) {
		std::vector<std::string> add;
		for (size_t i = 0; i < t.entries.size(); ++i) {
			const Entry& e = t.entries[i];
			if (found[i] || e.section != sec) continue;
			appendComment(add, e.comment);
			add.push_back(e.key + " = " + e.get(settings));
		}
		if (add.empty()) continue;

		// locate the first occurrence of the section and its last non-blank line
		size_t insertAt = std::string::npos;
		bool inSection = false;
		for (size_t i = 0; i < lines.size(); ++i) {
			const ParsedLine p = parseLine(lines[i]);
			if (p.kind == LineKind::Section) {
				if (inSection) break;
				if (p.name == sec) { inSection = true; insertAt = i + 1; }
			} else if (inSection && p.kind != LineKind::Blank) {
				insertAt = i + 1;
			}
		}
		if (insertAt == std::string::npos) {
			if (!lines.empty() && !trimView(lines.back()).empty()) lines.emplace_back();
			lines.push_back("[" + sec + "]");
			const auto sc = t.sectionComments.find(sec);
			if (sc != t.sectionComments.end()) appendComment(lines, sc->second);
			insertAt = lines.size();
		}
		lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insertAt), add.begin(), add.end());
	}
}

// ---------------------------------------------------------------- file I/O

std::string lastErrorText(const char* what, const std::filesystem::path& path) {
	const DWORD code = GetLastError();
	std::string s = what;
	s += " '";
	try {
		s += path.string();
	} catch (...) {
		s += "?";
	}
	s += "' failed (error " + std::to_string(code) + ")";
	return s;
}

bool fileExists(const std::filesystem::path& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool readFile(const std::filesystem::path& path, std::string& out, std::string* error) {
	const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
	                             FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) {
		if (error) *error = lastErrorText("opening", path);
		return false;
	}
	bool ok = false;
	LARGE_INTEGER size{};
	if (!GetFileSizeEx(h, &size)) {
		if (error) *error = lastErrorText("reading", path);
	} else if (size.QuadPart < 0 || static_cast<unsigned long long>(size.QuadPart) > kMaxConfigBytes) {
		if (error) *error = "config file is too large";
	} else {
		out.resize(static_cast<size_t>(size.QuadPart));
		DWORD total = 0;
		ok = true;
		while (total < out.size()) {
			DWORD got = 0;
			if (!ReadFile(h, out.data() + total, static_cast<DWORD>(out.size() - total), &got, nullptr)) {
				if (error) *error = lastErrorText("reading", path);
				ok = false;
				break;
			}
			if (got == 0) break;
			total += got;
		}
		out.resize(total);
	}
	CloseHandle(h);
	return ok;
}

// temp file + rename, so a crash never leaves a half-written config behind
bool writeFileAtomic(const std::filesystem::path& path, const std::string& content, std::string* error) {
	std::filesystem::path tmp = path;
	tmp += L".tmp";
	const HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) {
		if (error) *error = lastErrorText("creating", tmp);
		return false;
	}
	bool ok = true;
	size_t total = 0;
	while (ok && total < content.size()) {
		DWORD written = 0;
		ok = WriteFile(h, content.data() + total, static_cast<DWORD>(content.size() - total), &written, nullptr) && written > 0;
		total += written;
	}
	if (ok) ok = FlushFileBuffers(h) != 0;
	if (!ok && error) *error = lastErrorText("writing", tmp);
	CloseHandle(h);
	if (ok && !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		if (error) *error = lastErrorText("replacing", path);
		ok = false;
	}
	if (!ok) DeleteFileW(tmp.c_str());
	return ok;
}

std::mutex& configMutex() {
	static std::mutex* m = new std::mutex;
	return *m;
}

bool saveLocked(const Settings& settings, std::string* error) {
	const std::filesystem::path path = configFilePath();
	if (path.empty()) {
		if (error) *error = "config directory unavailable";
		return false;
	}
	std::vector<std::string> lines;
	bool crlf = true;
	if (fileExists(path)) {
		std::string content;
		// an unreadable or oversized existing file is replaced rather than merged
		if (readFile(path, content, nullptr)) splitLines(content, lines, crlf);
	}
	renderConfig(lines, settings);
	std::string out;
	for (const std::string& l : lines) {
		out += l;
		out += crlf ? "\r\n" : "\n";
	}
	return writeFileAtomic(path, out, error);
}

} // namespace

// ---------------------------------------------------------------- public interface

namespace {
std::wstring g_configDirName = L"OpenVR-MotionCompensation";
std::wstring g_configFileName = L"OpenVR-MotionCompensation.ini";
} // namespace

void setConfigNames(const wchar_t* directoryName, const wchar_t* fileName) {
	if (directoryName && *directoryName) g_configDirName = directoryName;
	if (fileName && *fileName) g_configFileName = fileName;
}

std::filesystem::path configDirectory() {
	try {
		std::filesystem::path dir;
		wchar_t buf[1024];
		const DWORD n = GetEnvironmentVariableW(detail::kConfigDirEnvVar, buf, static_cast<DWORD>(std::size(buf)));
		if (n > 0 && n < std::size(buf)) {
			dir = buf;
		} else {
			PWSTR p = nullptr;
			if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &p)) && p) dir = p;
			if (p) CoTaskMemFree(p);
			if (dir.empty()) {
				const DWORD m = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
				if (m > 0 && m < std::size(buf)) dir = buf;
			}
			if (dir.empty()) {
				const DWORD m = GetTempPathW(static_cast<DWORD>(std::size(buf)), buf);
				if (m > 0 && m < std::size(buf)) dir = buf;
			}
			if (dir.empty()) return {};
			dir /= g_configDirName;
		}
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		return dir;
	} catch (...) {
		return {};
	}
}

std::filesystem::path configFilePath() {
	try {
		const std::filesystem::path dir = configDirectory();
		return dir.empty() ? dir : dir / g_configFileName;
	} catch (...) {
		return {};
	}
}

std::filesystem::path calibrationConfigFile() {
	try {
		const std::filesystem::path own = configFilePath();
		std::error_code ec;
		if (own.empty() || std::filesystem::exists(own, ec)) return own;
		// The other backend's file: in the same folder when the folder is redirected, else in its own folder.
		const bool ownIsXr = g_configFileName == kXrConfigFileName;
		const wchar_t* otherDir = ownIsXr ? L"OpenVR-MotionCompensation" : kXrConfigDirName;
		const wchar_t* otherFile = ownIsXr ? L"OpenVR-MotionCompensation.ini" : kXrConfigFileName;
		const bool redirected = GetEnvironmentVariableW(detail::kConfigDirEnvVar, nullptr, 0) > 1;
		const std::filesystem::path other = (redirected ? own.parent_path() : own.parent_path().parent_path() / otherDir) / otherFile;
		return std::filesystem::exists(other, ec) ? other : own;
	} catch (...) {
		return configFilePath();
	}
}

Settings defaultSettings() {
	Settings s;
	s.shortcuts = {
		{Action::ToggleActive, "CTRL+INS"},
		{Action::Calibrate, "CTRL+DEL"},
		{Action::LockReferencePose, "CTRL+SHIFT+HOME"},
		{Action::ReleaseReferencePose, "CTRL+SHIFT+END"},
		{Action::TranslationFilterInc, "CTRL+PLUS"},
		{Action::TranslationFilterDec, "CTRL+MINUS"},
		{Action::RotationFilterInc, "CTRL+0"},
		{Action::RotationFilterDec, "CTRL+9"},
		{Action::ToggleStabilizer, "CTRL+BACKSLASH"},
		{Action::StabilizerInc, "CTRL+CLOSEBRACKET"},
		{Action::StabilizerDec, "CTRL+OPENBRACKET"},
		{Action::OffsetForward, "CTRL+UP"},
		{Action::OffsetBack, "CTRL+DOWN"},
		{Action::OffsetUp, "CTRL+PGUP"},
		{Action::OffsetDown, "CTRL+PGDN"},
		{Action::OffsetRight, "CTRL+RIGHT"},
		{Action::OffsetLeft, "CTRL+LEFT"},
		{Action::RotateRight, "CTRL+PERIOD"},
		{Action::RotateLeft, "CTRL+COMMA"},
		{Action::TogglePoseModifier, "CTRL+P"},
		{Action::ToggleControllers, "NONE"},
		{Action::SaveConfig, "CTRL+SHIFT+S"},
		{Action::ReloadConfig, "CTRL+SHIFT+L"},
		{Action::ToggleVerboseLogging, "CTRL+SHIFT+SEMICOLON"},
		{Action::ToggleRecording, "CTRL+SHIFT+PERIOD"},
		{Action::LogTrackerPose, "CTRL+SHIFT+T"},
	};
	s.fastModifier = "ALT";
	return s;
}

bool loadConfig(Settings& settings, std::string* error) {
	try {
		std::lock_guard lock(configMutex());
		const std::filesystem::path path = configFilePath();
		if (path.empty()) {
			if (error) *error = "config directory unavailable";
			return false;
		}
		if (!fileExists(path)) {
			if (!saveLocked(defaultSettings(), error)) return false;
			LOG_INFO("created default configuration file");
		}
		std::string content;
		if (!readFile(path, content, error)) return false;
		std::vector<std::string> lines;
		bool crlf = false;
		splitLines(content, lines, crlf);

		const Table& t = table();
		std::string section;
		int lineNo = 0;
		for (const std::string& line : lines) {
			++lineNo;
			const ParsedLine p = parseLine(line);
			if (p.kind == LineKind::Section) { section = p.name; continue; }
			if (p.kind == LineKind::Garbage) {
				LOG_WARN("config: line %d skipped (malformed)", lineNo);
				continue;
			}
			if (p.kind != LineKind::KeyValue || section.empty()) continue;
			const auto it = t.index.find(section + "." + p.name);
			if (it == t.index.end()) continue; // unknown key (e.g. from an OXRMC file): ignored
			const std::string_view value = std::string_view(line).substr(p.valueBegin, p.valueEnd - p.valueBegin);
			if (!t.entries[it->second].set(settings, value))
				LOG_WARN("config: line %d skipped, invalid value for %s.%s", lineNo, section.c_str(), p.name.c_str());
		}

		// a saved reference orientation must be a unit quaternion (OXRMC files hold all zeros)
		Quat& q = settings.tracker.savedRef.q;
		const double n = std::sqrt(dot(q, q));
		if (!(std::fabs(n - 1.0) < 1e-6)) q = normalize(q);
		return true;
	} catch (...) {
		if (error) *error = "unexpected error while loading the configuration";
		return false;
	}
}

bool saveConfig(const Settings& settings, std::string* error) {
	try {
		std::lock_guard lock(configMutex());
		return saveLocked(settings, error);
	} catch (...) {
		if (error) *error = "unexpected error while saving the configuration";
		return false;
	}
}

bool setConfigValue(Settings& settings, std::string_view sectionDotKey, std::string_view value) {
	try {
		const Entry* e = findEntry(sectionDotKey);
		return e && e->set(settings, trimView(value));
	} catch (...) {
		return false;
	}
}

std::string getConfigValue(const Settings& settings, std::string_view sectionDotKey) {
	try {
		const Entry* e = findEntry(sectionDotKey);
		return e ? e->get(settings) : std::string();
	} catch (...) {
		return {};
	}
}

std::vector<std::string> configKeys() {
	std::vector<std::string> keys;
	try {
		const Table& t = table();
		keys.reserve(t.entries.size());
		for (const Entry& e : t.entries) keys.push_back(e.section + "." + e.key);
	} catch (...) {
	}
	return keys;
}

} // namespace ovrmc
