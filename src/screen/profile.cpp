#include "profile.h"

#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>

#include "../runtime/runtime.h"
#include "games.h"

namespace ovrmc::screen {

namespace {

const char* const kAxisNames[6] = {"TX", "TY", "TZ", "Yaw", "Pitch", "Roll"};
const char* const kAxisKeys[6] = {"tx", "ty", "tz", "yaw", "pitch", "roll"};

std::string trim(const std::string& s) {
	size_t a = 0, b = s.size();
	while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
	return s.substr(a, b - a);
}

std::string lower(std::string s) {
	for (char& c : s) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
	return s;
}

std::string num(double v) {
	if (!std::isfinite(v)) v = 0;
	char buf[64];
	const auto r = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::general, 12);
	return std::string(buf, r.ptr);
}

bool parseNum(const std::string& sIn, double& out) {
	const std::string s = trim(sIn);
	if (s.empty()) return false;
	const char* b = s.data();
	const char* e = b + s.size();
	if (*b == '+') ++b;
	double v = 0;
	const auto r = std::from_chars(b, e, v);
	if (r.ec != std::errc() || r.ptr != e || !std::isfinite(v)) return false;
	out = v;
	return true;
}

// Notes may span lines: stored with "\n" escapes.
std::string escape(const std::string& s) {
	std::string o;
	for (char c : s) {
		if (c == '\n') o += "\\n";
		else if (c == '\r') continue;
		else if (c == '\\') o += "\\\\";
		else o += c;
	}
	return o;
}
std::string unescape(const std::string& s) {
	std::string o;
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] == '\\' && i + 1 < s.size()) {
			++i;
			o += s[i] == 'n' ? '\n' : s[i];
		} else {
			o += s[i];
		}
	}
	return o;
}

using Section = std::map<std::string, std::string>;

struct Reader {
	const Section& s;
	void get(const char* key, double& v, double lo, double hi) const {
		const auto it = s.find(key);
		double x;
		if (it != s.end() && parseNum(it->second, x)) v = std::clamp(x, lo, hi);
	}
	void get(const char* key, int& v, int lo, int hi) const {
		double x = v;
		get(key, x, lo, hi);
		v = static_cast<int>(std::lround(x));
	}
	void get(const char* key, bool& v) const {
		const auto it = s.find(key);
		if (it == s.end()) return;
		const std::string t = lower(trim(it->second));
		if (t == "1" || t == "true" || t == "yes" || t == "on") v = true;
		else if (t == "0" || t == "false" || t == "no" || t == "off") v = false;
	}
	void get(const char* key, std::string& v) const {
		const auto it = s.find(key);
		if (it != s.end()) v = unescape(it->second);
	}
	bool has(const char* key) const { return s.count(key) != 0; }
};

bool isRotation(int axis) { return axis >= 3; }

int nearestChoice(int v, bool rotation, bool output) {
	if (v == kClampAuto) return v;
	const int* b;
	const int* e;
	if (rotation) {
		b = output ? std::begin(kRotationMaxOutput) : std::begin(kRotationMaxInput);
		e = output ? std::end(kRotationMaxOutput) : std::end(kRotationMaxInput);
	} else {
		b = output ? std::begin(kTranslationMaxOutput) : std::begin(kTranslationMaxInput);
		e = output ? std::end(kTranslationMaxOutput) : std::end(kTranslationMaxInput);
	}
	int best = *b;
	for (const int* p = b; p != e; ++p)
		if (std::abs(*p - v) < std::abs(best - v)) best = *p;
	return best;
}

const char* filterName(FilterKind k) {
	switch (k) {
	case FilterKind::Smoothness: return "smoothness";
	case FilterKind::Ewma: return "ewma";
	case FilterKind::Accela: return "accela";
	default: return "none";
	}
}

void readProfile(const Section& sec, Profile& p) {
	const Reader r{sec};
	r.get("notes", p.notes);
	std::string list;
	r.get("games", list);
	p.gameExes = parseExeList(list);
	list.clear();
	r.get("trackir_ids", list);
	p.gameIds = parseIdList(list);
	r.get("update_rate", p.updateRate, kMinUpdateRate, kMaxUpdateRate);
	r.get("master_gain", p.masterGain, 0.0, kMasterGainMax);
	std::string src;
	r.get("source", src);
	if (!src.empty()) parseSourceType(src, p.source.type);
	std::string gain;
	r.get("gain", gain);
	if (!gain.empty()) {
		std::istringstream is(gain);
		std::string tok;
		for (size_t i = 0; i < kDofCount && (is >> tok); ++i) {
			double v;
			if (parseNum(tok, v)) p.source.gain[i] = std::clamp(v, -100.0, 100.0);
		}
	}
	r.get("latency", p.source.latency, -1.0, 1.0);
	r.get("constant_pitch", p.source.constantPitch, -180.0, 180.0);

	GeometrySettings& g = p.geometry;
	r.get("geometry_from_vr", g.fromVr);
	r.get("eye_forward", g.eyeForward, -500.0, 500.0);
	r.get("eye_up", g.eyeUp, -500.0, 500.0);
	r.get("eye_right", g.eyeRight, -500.0, 500.0);
	r.get("trim_forward", g.trimForward, -200.0, 200.0);
	r.get("trim_up", g.trimUp, -200.0, 200.0);
	r.get("trim_right", g.trimRight, -200.0, 200.0);
	std::string layout;
	r.get("screen_layout", layout);
	if (!layout.empty()) parseScreenLayout(layout, g.layout);
	r.get("screen_width", g.screenWidth, 0.0, 2000.0);
	r.get("screen_height", g.screenHeight, 0.0, 2000.0);
	r.get("eye_distance", g.eyeDistance, 0.0, 2000.0);
	r.get("bezel", g.bezel, 0.0, 50.0);
	r.get("side_angle", g.sideAngle, 0.0, 89.0);
	r.get("curve_radius", g.curveRadius, 0.0, 10000.0);
	std::string fovType;
	r.get("game_fov_type", fovType);
	if (!fovType.empty()) parseFovType(fovType, g.fovType);
	r.get("game_fov", g.gameFov, 0.0, 179.0);
	r.get("mix_enabled", g.mixEnabled);
	r.get("mix_yaw", g.mixYaw, -kFactorLimit, kFactorLimit);
	r.get("mix_pitch", g.mixPitch, -kFactorLimit, kFactorLimit);

	for (int i = 0; i < 6; ++i) {
		AxisSettings& a = p.axes[static_cast<size_t>(i)];
		const std::string k = std::string(kAxisKeys[i]) + ".";
		r.get((k + "enabled").c_str(), a.enabled);
		r.get((k + "factor").c_str(), a.factor, -kFactorLimit, kFactorLimit);
		r.get((k + "source").c_str(), a.source, 0, kSourceDisabled);
		r.get((k + "invert_pre").c_str(), a.invertPre);
		r.get((k + "invert_post").c_str(), a.invertPost);
		r.get((k + "zero").c_str(), a.zero, -600.0, 600.0);
		r.get((k + "limit").c_str(), a.limit, 0.0, 600.0);
		r.get((k + "max_input").c_str(), a.maxInput, 1, kClampAuto);
		r.get((k + "max_output").c_str(), a.maxOutput, 1, kClampAuto);
		a.maxInput = nearestChoice(a.maxInput, isRotation(i), false);
		a.maxOutput = nearestChoice(a.maxOutput, isRotation(i), true);
		r.get((k + "asymmetric").c_str(), a.asymmetric);
		std::string pts;
		if (r.has((k + "points").c_str())) {
			r.get((k + "points").c_str(), pts);
			a.points = pointsFromString(pts);
		}
		if (r.has((k + "points_alt").c_str())) {
			r.get((k + "points_alt").c_str(), pts);
			a.pointsAlt = pointsFromString(pts);
		}
	}

	SmoothingSettings& f = p.filter;
	std::string fk;
	r.get("filter", fk);
	fk = lower(trim(fk));
	if (fk == "none") f.kind = FilterKind::None;
	else if (fk == "smoothness") f.kind = FilterKind::Smoothness;
	else if (fk == "ewma") f.kind = FilterKind::Ewma;
	else if (fk == "accela") f.kind = FilterKind::Accela;
	r.get("smooth_rotation", f.smoothRotation, 0.0, 5.0);
	r.get("smooth_translation", f.smoothTranslation, 0.0, 5.0);
	r.get("ewma_min", f.ewmaMin, 0.01, 1.0);
	r.get("ewma_max", f.ewmaMax, 0.01, 1.0);
	r.get("ewma_curve", f.ewmaCurve, 0.1, 5.0);
	r.get("accela_rot_sensitivity", f.accelaRotSensitivity, 0.05, 2.5);
	r.get("accela_pos_sensitivity", f.accelaPosSensitivity, 0.05, 1.5);
	r.get("accela_rot_deadzone", f.accelaRotDeadzone, 0.0, 0.2);
	r.get("accela_pos_deadzone", f.accelaPosDeadzone, 0.0, 1.0);

	OutputSettings& o = p.outputs;
	r.get("out.freetrack", o.freetrack);
	r.get("out.trackir", o.trackir);
	r.get("out.trackir_process", o.trackirProcess);
	r.get("out.game_list", o.gameList);
	r.get("out.vjoy", o.vjoy);
	r.get("out.vjoy_device", o.vjoyDevice, 1, 16);
	std::string map;
	r.get("out.vjoy_axes", map);
	if (!map.empty()) {
		std::istringstream is(map);
		std::string tok;
		for (size_t i = 0; i < 6 && (is >> tok); ++i) {
			double v;
			if (parseNum(tok, v)) o.vjoyAxis[i] = std::clamp(static_cast<int>(std::lround(v)), -1, 5);
		}
	}
	r.get("out.vjoy_translation_range", o.vjoyTranslationRange, 1.0, 600.0);
	r.get("out.vjoy_rotation_range", o.vjoyRotationRange, 1.0, 180.0);
	r.get("out.udp", o.udp);
	r.get("out.udp_host", o.udpHost);
	r.get("out.udp_port", o.udpPort, 1, 65535);
}

void writeProfile(std::ostream& os, const Profile& p) {
	os << "[profile:" << p.name << "]\n";
	os << "notes = " << escape(p.notes) << "\n";
	os << "; games this profile is selected for automatically: executable names and TrackIR game ids\n";
	os << "games = " << escape(formatExeList(p.gameExes)) << "\n";
	os << "trackir_ids = " << formatIdList(p.gameIds) << "\n";
	os << "; poses sent per second; best at the game's physics / frame rate (Assetto Corsa: 333)\n";
	os << "update_rate = " << num(p.updateRate) << "\n";
	os << "; scales the whole compensation: 1 = physically correct, 0 = none, up to 2\n";
	os << "master_gain = " << num(p.masterGain) << "\n";
	os << "; telemetry source: auto, main, flypt, srs, yaw, rotovr\n";
	os << "source = " << sourceTypeName(p.source.type) << "\n";
	os << "; telemetry gains in the order sway surge heave yaw roll pitch\n";
	os << "gain =";
	for (double g : p.source.gain) os << " " << num(g);
	os << "\n";
	os << "latency = " << num(p.source.latency) << "\n";
	os << "constant_pitch = " << num(p.source.constantPitch) << "\n";
	const GeometrySettings& g = p.geometry;
	os << "; eye point relative to the centre of rotation, cm\n";
	os << "geometry_from_vr = " << (g.fromVr ? 1 : 0) << "\n";
	os << "eye_forward = " << num(g.eyeForward) << "\n";
	os << "eye_up = " << num(g.eyeUp) << "\n";
	os << "eye_right = " << num(g.eyeRight) << "\n";
	os << "trim_forward = " << num(g.trimForward) << "\n";
	os << "trim_up = " << num(g.trimUp) << "\n";
	os << "trim_right = " << num(g.trimRight) << "\n";
	os << "; screens: single, triple or curved; cm and degrees\n";
	os << "screen_layout = " << screenLayoutName(g.layout) << "\n";
	os << "screen_width = " << num(g.screenWidth) << "\n";
	os << "screen_height = " << num(g.screenHeight) << "\n";
	os << "eye_distance = " << num(g.eyeDistance) << "\n";
	os << "bezel = " << num(g.bezel) << "\n";
	os << "side_angle = " << num(g.sideAngle) << "\n";
	os << "curve_radius = " << num(g.curveRadius) << "\n";
	os << "; game FOV: horizontal (one screen), horizontal_total (one image across three screens), vertical\n";
	os << "game_fov_type = " << fovTypeName(g.fovType) << "\n";
	os << "game_fov = " << num(g.gameFov) << "\n";
	os << "mix_enabled = " << (g.mixEnabled ? 1 : 0) << "\n";
	os << "mix_yaw = " << num(g.mixYaw) << "\n";
	os << "mix_pitch = " << num(g.mixPitch) << "\n";
	for (int i = 0; i < 6; ++i) {
		const AxisSettings& a = p.axes[static_cast<size_t>(i)];
		const std::string k = std::string(kAxisKeys[i]) + ".";
		os << k << "enabled = " << (a.enabled ? 1 : 0) << "\n";
		os << k << "factor = " << num(a.factor) << "\n";
		os << k << "source = " << a.source << "\n";
		os << k << "invert_pre = " << (a.invertPre ? 1 : 0) << "\n";
		os << k << "invert_post = " << (a.invertPost ? 1 : 0) << "\n";
		os << k << "zero = " << num(a.zero) << "\n";
		os << k << "limit = " << num(a.limit) << "\n";
		os << k << "max_input = " << a.maxInput << "\n";
		os << k << "max_output = " << a.maxOutput << "\n";
		os << k << "asymmetric = " << (a.asymmetric ? 1 : 0) << "\n";
		os << k << "points = " << pointsToString(a.points) << "\n";
		os << k << "points_alt = " << pointsToString(a.pointsAlt) << "\n";
	}
	const SmoothingSettings& f = p.filter;
	os << "; smoothing: none, smoothness, ewma, accela\n";
	os << "filter = " << filterName(f.kind) << "\n";
	os << "smooth_rotation = " << num(f.smoothRotation) << "\n";
	os << "smooth_translation = " << num(f.smoothTranslation) << "\n";
	os << "ewma_min = " << num(f.ewmaMin) << "\n";
	os << "ewma_max = " << num(f.ewmaMax) << "\n";
	os << "ewma_curve = " << num(f.ewmaCurve) << "\n";
	os << "accela_rot_sensitivity = " << num(f.accelaRotSensitivity) << "\n";
	os << "accela_pos_sensitivity = " << num(f.accelaPosSensitivity) << "\n";
	os << "accela_rot_deadzone = " << num(f.accelaRotDeadzone) << "\n";
	os << "accela_pos_deadzone = " << num(f.accelaPosDeadzone) << "\n";
	const OutputSettings& o = p.outputs;
	os << "out.freetrack = " << (o.freetrack ? 1 : 0) << "\n";
	os << "out.trackir = " << (o.trackir ? 1 : 0) << "\n";
	os << "; start a TrackIR.exe stand-in process (only for games that look for that process)\n";
	os << "out.trackir_process = " << (o.trackirProcess ? 1 : 0) << "\n";
	os << "; optional game list of your own for games that need a per-game key (none is shipped); empty = no keys\n";
	os << "out.game_list = " << escape(o.gameList) << "\n";
	os << "out.vjoy = " << (o.vjoy ? 1 : 0) << "\n";
	os << "out.vjoy_device = " << o.vjoyDevice << "\n";
	os << "; vJoy axis (0..5 = X Y Z RX RY RZ, -1 = none) for TX TY TZ yaw pitch roll\n";
	os << "out.vjoy_axes =";
	for (int a : o.vjoyAxis) os << " " << a;
	os << "\n";
	os << "out.vjoy_translation_range = " << num(o.vjoyTranslationRange) << "\n";
	os << "out.vjoy_rotation_range = " << num(o.vjoyRotationRange) << "\n";
	os << "out.udp = " << (o.udp ? 1 : 0) << "\n";
	os << "out.udp_host = " << escape(o.udpHost) << "\n";
	os << "out.udp_port = " << o.udpPort << "\n\n";
}

} // namespace

const char* axisName(int axis) { return axis >= 0 && axis < 6 ? kAxisNames[axis] : "?"; }
const char* axisKey(int axis) { return axis >= 0 && axis < 6 ? kAxisKeys[axis] : "?"; }
const char* axisUnit(int axis) { return axis < 3 ? "cm" : "deg"; }

const char* sourceTypeName(SourceType t) {
	switch (t) {
	case SourceType::Main: return "main";
	case SourceType::Yaw: return "yaw";
	case SourceType::Srs: return "srs";
	case SourceType::FlyPt: return "flypt";
	case SourceType::RotoVr: return "rotovr";
	default: return "auto";
	}
}

bool parseSourceType(const std::string& sIn, SourceType& out) {
	const std::string s = lower(trim(sIn));
	for (SourceType t : {SourceType::Auto, SourceType::Main, SourceType::Yaw, SourceType::Srs, SourceType::FlyPt,
	                     SourceType::RotoVr}) {
		if (s == sourceTypeName(t)) {
			out = t;
			return true;
		}
	}
	return false;
}

const char* screenLayoutName(ScreenLayout l) {
	switch (l) {
	case ScreenLayout::Triple: return "triple";
	case ScreenLayout::Curved: return "curved";
	default: return "single";
	}
}

bool parseScreenLayout(const std::string& sIn, ScreenLayout& out) {
	const std::string s = lower(trim(sIn));
	for (ScreenLayout l : {ScreenLayout::Single, ScreenLayout::Triple, ScreenLayout::Curved}) {
		if (s == screenLayoutName(l)) {
			out = l;
			return true;
		}
	}
	return false;
}

const char* fovTypeName(FovType t) {
	switch (t) {
	case FovType::HorizontalTotal: return "horizontal_total";
	case FovType::Vertical: return "vertical";
	default: return "horizontal";
	}
}

bool parseFovType(const std::string& sIn, FovType& out) {
	const std::string s = lower(trim(sIn));
	for (FovType t : {FovType::Horizontal, FovType::HorizontalTotal, FovType::Vertical}) {
		if (s == fovTypeName(t)) {
			out = t;
			return true;
		}
	}
	return false;
}

const char* trackerTypeLabel(TrackerType t) {
	switch (t) {
	case TrackerType::Yaw: return "Yaw VR (Local\\YawVRGEFile)";
	case TrackerType::Srs: return "Sim Racing Studio (Local\\SimRacingStudioMotionRigPose)";
	case TrackerType::FlyPt: return "FlyPT Mover / SimHub (Local\\motionRigPose)";
	case TrackerType::RotoVr: return "Roto VR (Local\\RotoVrMotionRigPose)";
	default: return "none";
	}
}

Profile::Profile() {
	for (int i = 0; i < 6; ++i) {
		AxisSettings& a = axes[static_cast<size_t>(i)];
		a.source = i;
		// Linear 1:1 everywhere (opentrack's translation default of 30 -> 75 cm is NOT used here:
		// the model already produces physically scaled values).
		if (i < 3) {
			a.maxInput = 75;
			a.maxOutput = 75;
		} else if (i == kPitchAxis) {
			a.maxInput = 90;
			a.maxOutput = 90;
		} else {
			a.maxInput = 180;
			a.maxOutput = 180;
		}
	}
}

Profile* AppSettings::find(const std::string& name) {
	for (Profile& p : profiles)
		if (p.name == name) return &p;
	return nullptr;
}

Profile& AppSettings::active() {
	if (profiles.empty()) profiles = starterProfiles();
	if (Profile* p = find(activeProfile)) return *p;
	activeProfile = profiles.front().name;
	return profiles.front();
}

std::vector<Profile> starterProfiles() {
	std::vector<Profile> out;
	{
		Profile p;
		p.name = "Default";
		p.notes = "Full 6-DOF correction through FreeTrack / TrackIR. Start here for games with positional head "
		          "tracking.\nIf the picture moves the wrong way on one axis, invert that axis (or use a negative "
		          "compensation factor) on the Axes page - games differ in axis sign and scale.";
		out.push_back(p);
	}
	{
		Profile p;
		p.name = "Rotation only";
		p.notes = "For games that only accept head rotation. Translation outputs are off; the eye's sideways and "
		          "vertical movement is mixed into yaw and pitch instead (enter screen width and in-game FOV on the "
		          "Geometry page).";
		for (size_t i = 0; i < 3; ++i) p.axes[i].enabled = false;
		p.geometry.mixEnabled = true;
		out.push_back(p);
	}
	{
		Profile p;
		p.name = "vJoy look axes";
		p.notes = "Feeds a virtual joystick instead of a head-tracking API: bind the vJoy axes to the game's look / "
		          "head-movement controls (Test page -> output axis pulse helps the game detect each axis). Uses a "
		          "smaller axis range for better resolution; set the game's axis sensitivity to linear.";
		p.outputs.freetrack = false;
		p.outputs.vjoy = true;
		p.outputs.vjoyRotationRange = 45;
		p.outputs.vjoyTranslationRange = 25;
		out.push_back(p);
	}
	return out;
}

std::string pointsToString(const std::vector<SplinePoint>& pts) {
	std::string s;
	for (const SplinePoint& p : pts) {
		if (!s.empty()) s += "; ";
		s += num(p.x) + "," + num(p.y);
	}
	return s;
}

std::vector<SplinePoint> pointsFromString(const std::string& s) {
	std::vector<SplinePoint> out;
	std::istringstream is(s);
	std::string item;
	while (std::getline(is, item, ';')) {
		const size_t comma = item.find(',');
		if (comma == std::string::npos) continue;
		SplinePoint p;
		if (parseNum(item.substr(0, comma), p.x) && parseNum(item.substr(comma + 1), p.y) && p.x >= 0 && p.y >= 0 &&
		    p.x <= 1000 && p.y <= 1000)
			out.push_back(p);
	}
	return out;
}

std::filesystem::path screenConfigPath() {
	const std::filesystem::path dir = configDirectory();
	return dir.empty() ? dir : dir / L"ScreenCorrection.ini";
}

bool loadScreenSettings(AppSettings& out, const std::filesystem::path& file, std::string* error) {
	AppSettings s;
	std::error_code ec;
	if (file.empty() || !std::filesystem::exists(file, ec)) {
		s.profiles = starterProfiles();
		s.activeProfile = s.profiles.front().name;
		out = std::move(s);
		return true;
	}
	std::ifstream in(file, std::ios::binary);
	if (!in) {
		if (error) *error = "cannot open " + file.string();
		return false;
	}
	std::vector<std::pair<std::string, Section>> sections;
	std::string line;
	bool first = true;
	while (std::getline(in, line)) {
		if (first && line.size() >= 3 && line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
		first = false;
		line = trim(line);
		if (line.empty() || line[0] == ';' || line[0] == '#') continue;
		if (line.front() == '[' && line.back() == ']') {
			sections.emplace_back(trim(line.substr(1, line.size() - 2)), Section{});
			continue;
		}
		const size_t eq = line.find('=');
		if (eq == std::string::npos || sections.empty()) continue;
		sections.back().second[lower(trim(line.substr(0, eq)))] = trim(line.substr(eq + 1));
	}
	for (const auto& [name, sec] : sections) {
		if (lower(name) == "app") {
			const Reader r{sec};
			r.get("active_profile", s.activeProfile);
			r.get("start_minimized", s.startMinimized);
			r.get("auto_start", s.autoStart);
			r.get("auto_switch", s.autoSwitch);
			r.get("show_guide", s.showGuide);
			r.get("hotkey_centre", s.hotkeyCentre);
			r.get("hotkey_toggle", s.hotkeyToggle);
			r.get("hotkey_gain_up", s.hotkeyGainUp);
			r.get("hotkey_gain_down", s.hotkeyGainDown);
			int mode = static_cast<int>(s.registration);
			r.get("registration", mode, 0, 2);
			s.registration = static_cast<RegistrationMode>(mode);
			r.get("register_freetrack", s.registerFreetrack);
			r.get("register_npclient", s.registerNpclient);
			r.get("reg_saved", s.regSaved);
			r.get("reg_prev_ft_present", s.regPrevFtPresent);
			r.get("reg_prev_np_present", s.regPrevNpPresent);
			r.get("reg_prev_ft", s.regPrevFt);
			r.get("reg_prev_np", s.regPrevNp);
		} else if (name.size() > 8 && lower(name.substr(0, 8)) == "profile:") {
			Profile p;
			p.name = trim(name.substr(8));
			if (p.name.empty() || s.find(p.name)) continue;
			readProfile(sec, p);
			s.profiles.push_back(std::move(p));
		}
	}
	if (s.profiles.empty()) s.profiles = starterProfiles();
	if (!s.find(s.activeProfile)) s.activeProfile = s.profiles.front().name;
	out = std::move(s);
	return true;
}

bool saveScreenSettings(const AppSettings& s, const std::filesystem::path& file, std::string* error) {
	if (file.empty()) {
		if (error) *error = "no configuration directory";
		return false;
	}
	std::ostringstream os;
	os << "; OpenVR-MotionCompensation - screen correction (ovrmc-screen)\n";
	os << "[app]\n";
	os << "active_profile = " << escape(s.activeProfile) << "\n";
	os << "start_minimized = " << (s.startMinimized ? 1 : 0) << "\n";
	os << "auto_start = " << (s.autoStart ? 1 : 0) << "\n";
	os << "; select a game's profile automatically while the game runs\n";
	os << "auto_switch = " << (s.autoSwitch ? 1 : 0) << "\n";
	os << "show_guide = " << (s.showGuide ? 1 : 0) << "\n";
	os << "; global hotkeys, e.g. CTRL+ALT+C; NONE disables\n";
	os << "hotkey_centre = " << escape(s.hotkeyCentre) << "\n";
	os << "hotkey_toggle = " << escape(s.hotkeyToggle) << "\n";
	os << "hotkey_gain_up = " << escape(s.hotkeyGainUp) << "\n";
	os << "hotkey_gain_down = " << escape(s.hotkeyGainDown) << "\n";
	os << "; client DLL registration: 0 = off, 1 = only while running, 2 = permanent\n";
	os << "registration = " << static_cast<int>(s.registration) << "\n";
	os << "register_freetrack = " << (s.registerFreetrack ? 1 : 0) << "\n";
	os << "register_npclient = " << (s.registerNpclient ? 1 : 0) << "\n";
	os << "reg_saved = " << (s.regSaved ? 1 : 0) << "\n";
	os << "reg_prev_ft_present = " << (s.regPrevFtPresent ? 1 : 0) << "\n";
	os << "reg_prev_np_present = " << (s.regPrevNpPresent ? 1 : 0) << "\n";
	os << "reg_prev_ft = " << escape(s.regPrevFt) << "\n";
	os << "reg_prev_np = " << escape(s.regPrevNp) << "\n\n";
	for (const Profile& p : s.profiles) writeProfile(os, p);

	std::filesystem::path tmp = file;
	tmp += L".tmp";
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out) {
			if (error) *error = "cannot write " + tmp.string();
			return false;
		}
		const std::string data = os.str();
		out.write(data.data(), static_cast<std::streamsize>(data.size()));
		out.flush();
		if (!out) {
			if (error) *error = "write failed: " + tmp.string();
			return false;
		}
	}
	if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		if (error) *error = "cannot replace " + file.string();
		std::error_code ec;
		std::filesystem::remove(tmp, ec);
		return false;
	}
	return true;
}

} // namespace ovrmc::screen
