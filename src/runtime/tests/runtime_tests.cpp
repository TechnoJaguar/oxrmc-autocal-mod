// Unit tests for ovrmc_runtime. No test framework: CHECK() counts failures, main() returns non-zero
// if any failed. Usage: ovrmc_runtime_tests [config|hotkeys|sound|recorder|control]  (no argument = all)
//
// The tests never touch the user's real configuration: OVRMC_CONFIG_DIR redirects it to a temp dir.
// The control-channel tests use private kernel object names so they cannot disturb a running driver.
#include "../runtime.h"
#include "../runtime_internal.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>

#include <windows.h>

using namespace ovrmc;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                              \
	do {                                                                         \
		++g_checks;                                                              \
		if (!(cond)) {                                                           \
			++g_failures;                                                        \
			std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
		}                                                                        \
	} while (0)

#define CHECK_EQ_STR(a, b)                                                                                 \
	do {                                                                                                   \
		++g_checks;                                                                                        \
		const std::string va = (a), vb = (b);                                                              \
		if (va != vb) {                                                                                    \
			++g_failures;                                                                                  \
			std::printf("  FAILED %s:%d: %s == %s  ('%s' vs '%s')\n", __FILE__, __LINE__, #a, #b, va.c_str(), vb.c_str()); \
		}                                                                                                  \
	} while (0)

std::filesystem::path makeTempDir(const wchar_t* tag) {
	wchar_t buf[MAX_PATH];
	GetTempPathW(MAX_PATH, buf);
	std::filesystem::path dir = std::filesystem::path(buf) / (L"ovrmc_rt_test_" + std::to_wstring(GetCurrentProcessId()) + L"_" + tag);
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	std::filesystem::create_directories(dir, ec);
	return dir;
}

void removeDir(const std::filesystem::path& dir) {
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
}

std::string readAll(const std::filesystem::path& p) {
	std::ifstream f(p, std::ios::binary);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

void writeAll(const std::filesystem::path& p, const std::string& s) {
	std::ofstream f(p, std::ios::binary | std::ios::trunc);
	f.write(s.data(), static_cast<std::streamsize>(s.size()));
}

bool has(const std::string& text, const char* needle) { return text.find(needle) != std::string::npos; }

bool sameSettings(const Settings& a, const Settings& b) {
	bool same = true;
	for (const std::string& key : configKeys()) {
		if (getConfigValue(a, key) != getConfigValue(b, key)) {
			std::printf("  differs: %s ('%s' vs '%s')\n", key.c_str(), getConfigValue(a, key).c_str(), getConfigValue(b, key).c_str());
			same = false;
		}
	}
	return same;
}

// ------------------------------------------------------------------ config

void testConfig() {
	const std::filesystem::path dir = makeTempDir(L"config");
	SetEnvironmentVariableW(detail::kConfigDirEnvVar, dir.c_str());
	const std::filesystem::path file = configFilePath();
	CHECK(configDirectory() == dir);
	CHECK(file == dir / L"OpenVR-MotionCompensation.ini");

	const Settings defaults = defaultSettings();
	const std::vector<std::string> keys = configKeys();
	CHECK(keys.size() > 80);

	// expected key names
	for (const char* k : {"startup.enabled", "startup.auto_activate", "startup.auto_activate_delay", "startup.auto_activate_countdown",
	                      "startup.compensate_controllers", "startup.audio_feedback", "compensation.rotation", "compensation.zero_velocities",
	                      "compensation.align_timestamps", "tracker.type", "tracker.serial", "tracker.offset_forward", "tracker.offset_down",
	                      "tracker.offset_right", "tracker.offset_yaw_angle", "tracker.non_neutral_calibration", "tracker.constant_pitch_angle",
	                      "tracker.connection_timeout", "tracker.connection_check", "tracker.load_ref_pose_from_file", "tracker.cor_x",
	                      "tracker.cor_y", "tracker.cor_z", "tracker.cor_a", "tracker.cor_b", "tracker.cor_c", "tracker.cor_d",
	                      "translation_filter.strength", "translation_filter.order", "translation_filter.vertical_factor",
	                      "rotation_filter.strength", "rotation_filter.order", "input_stabilizer.enabled", "input_stabilizer.strength",
	                      "input_stabilizer.roll", "input_stabilizer.pitch", "input_stabilizer.yaw", "input_stabilizer.surge",
	                      "input_stabilizer.sway", "input_stabilizer.heave", "pose_modifier.enabled", "pose_modifier.tracker_roll",
	                      "pose_modifier.tracker_heave", "pose_modifier.hmd_roll", "pose_modifier.hmd_heave", "shortcuts.activate",
	                      "shortcuts.toggle_controllers", "shortcuts.fast_modifier", "debug.log_verbose"}) {
		CHECK(std::find(keys.begin(), keys.end(), k) != keys.end());
	}
	// one shortcut key per action
	for (uint32_t a = 1; a < static_cast<uint32_t>(Action::Count); ++a) {
		const char* name = actionName(static_cast<Action>(a));
		CHECK(name != nullptr);
		if (name) CHECK(std::find(keys.begin(), keys.end(), std::string("shortcuts.") + name) != keys.end());
	}

	// default shortcuts mirror OXRMC
	CHECK_EQ_STR(getConfigValue(defaults, "shortcuts.activate"), "CTRL+INS");
	CHECK_EQ_STR(getConfigValue(defaults, "shortcuts.calibrate"), "CTRL+DEL");
	CHECK_EQ_STR(getConfigValue(defaults, "shortcuts.lock_reference_pose"), "CTRL+SHIFT+HOME");
	CHECK_EQ_STR(getConfigValue(defaults, "shortcuts.toggle_recording"), "CTRL+SHIFT+PERIOD");
	CHECK_EQ_STR(getConfigValue(defaults, "shortcuts.toggle_controllers"), "NONE");
	CHECK_EQ_STR(getConfigValue(defaults, "shortcuts.fast_modifier"), "ALT");
	CHECK_EQ_STR(getConfigValue(defaults, "tracker.type"), "physical");
	CHECK_EQ_STR(getConfigValue(defaults, "translation_filter.strength"), "0.5");

	// --- missing file: created with defaults and comments
	{
		CHECK(!std::filesystem::exists(file));
		Settings s = defaultSettings();
		std::string error;
		CHECK(loadConfig(s, &error));
		CHECK(std::filesystem::exists(file));
		CHECK(sameSettings(s, defaults));
		const std::string text = readAll(file);
		CHECK(has(text, "[startup]"));
		CHECK(has(text, "[tracker]"));
		CHECK(has(text, "[shortcuts]"));
		CHECK(has(text, "[debug]"));
		CHECK(has(text, "; value between 0.0 (filter off)"));
		CHECK(has(text, "activate = CTRL+INS"));
		CHECK(has(text, "fast_modifier = ALT"));
		CHECK(!std::filesystem::exists(dir / L"OpenVR-MotionCompensation.ini.tmp"));
	}

	// --- every key is gettable and settable; build a settings object with every value changed
	Settings modified = defaultSettings();
	{
		const char* candidates[] = {"0.25", "1", "0", "2", "yaw", "CTRL+SHIFT+F5", "LHR-ABC123"};
		for (const std::string& key : keys) {
			const std::string def = getConfigValue(defaults, key);
			Settings tmp = defaultSettings();
			CHECK(setConfigValue(tmp, key, def)); // its own output is always accepted
			CHECK_EQ_STR(getConfigValue(tmp, key), def);
			bool changed = false;
			for (const char* c : candidates) {
				Settings probe = defaultSettings();
				if (setConfigValue(probe, key, c) && getConfigValue(probe, key) != def) {
					CHECK(setConfigValue(modified, key, c));
					changed = true;
					break;
				}
			}
			if (!changed) std::printf("  no candidate value changes %s\n", key.c_str());
			CHECK(changed);
		}
		CHECK(modified.stabilizer.factor[kRoll] == 0.25);
		CHECK(modified.modifier.hmd[kHeave] == 0.25);
		CHECK(modified.tracker.type == TrackerType::Yaw);
		CHECK(modified.tracker.serial == "0.25");
		CHECK(modified.general.verboseLogging);
		CHECK(!modified.general.compensateRotation);
		CHECK(modified.filter.translationOrder == 1);
		CHECK(modified.shortcuts[Action::ToggleControllers] == "1");
		// a saved reference orientation is normalised on load, so use a unit quaternion for the round trip
		for (const char* k : {"tracker.cor_a", "tracker.cor_b", "tracker.cor_c", "tracker.cor_d"}) CHECK(setConfigValue(modified, k, "0.5"));
	}

	// --- round trips
	{
		std::string error;
		CHECK(saveConfig(modified, &error));
		Settings loaded = defaultSettings();
		CHECK(loadConfig(loaded, &error));
		CHECK(sameSettings(loaded, modified));
		CHECK(loaded.tracker.savedRef.p.x == modified.tracker.savedRef.p.x);

		DeleteFileW(file.c_str());
		CHECK(saveConfig(defaults, &error)); // save without an existing file
		Settings loaded2 = modified;
		CHECK(loadConfig(loaded2, &error));
		CHECK(sameSettings(loaded2, defaults));

		// the latency key: no C-locale formatting, a decimal comma is read, trailing junk is refused
		{
			Settings lat = defaultSettings();
			CHECK(setConfigValue(lat, "tracker.telemetry_latency_ms", "12,5"));
			CHECK(std::abs(lat.tracker.latency - 0.0125) < 1e-12);
			CHECK(getConfigValue(lat, "tracker.telemetry_latency_ms") == "12.5");
			CHECK(!setConfigValue(lat, "tracker.telemetry_latency_ms", "12abc"));
			CHECK(setConfigValue(lat, "tracker.telemetry_latency_ms", "-400"));
			CHECK(lat.tracker.latency == -0.25);
			lat.tracker.latency = 0.0651234;
			CHECK(getConfigValue(lat, "tracker.telemetry_latency_ms") == "65.1");
		}

		// room setup fingerprint: SteamVR's chaperone file, one entry per universe
		{
			const std::filesystem::path chap = dir / L"chaperone_test.vrchap";
			const auto write = [&](const char* yawOfSecond) {
				std::ofstream out(chap, std::ios::binary);
				out << "{\n \"jsonid\" : \"chaperone_info\",\n \"universes\" : [\n"
				       "  { \"collision_bounds\" : [ [ [ 1, 0, 1 ], [ 1, 2, 1 ] ] ], \"play_area\" : [ 1, 1 ],\n"
				       "    \"seated\" : { \"translation\" : [ 9, 9, 9 ], \"yaw\" : 9 },\n"
				       "    \"standing\" : { \"translation\" : [ 0.0406891108, 1.795398, 0.752412915 ], \"yaw\" : 2.6288352 },\n"
				       "    \"time\" : \"Fri Nov 20 01:46:47 2026\", \"universeID\" : \"1773250693\" },\n"
				       "  { \"collision_bounds\" : [], \"play_area\" : [ 2.3, 1.6 ],\n"
				       "    \"standing\" : { \"translation\" : [ -0.807854891, 1.61895692, 2.70718002 ], \"yaw\" : " << yawOfSecond << " },\n"
				       "    \"time\" : \"Sun Dec 13 02:06:49 2026\", \"universeID\" : \"1797145497\" }\n ],\n \"version\" : 5\n}\n";
			};
			write("0.663225174");
			const std::string first = roomSetupFingerprint(1773250693ull, chap);
			CHECK(first == "1773250693:41,1795,752,1506");
			const std::string newest = roomSetupFingerprint(0, chap); // no universe given: the latest room setup
			CHECK(newest == "1797145497:-808,1619,2707,380");
			CHECK(roomSetupFingerprint(1797145497ull, chap) == newest);
			CHECK(roomSetupFingerprint(42, chap).empty()); // a universe without room setup
			write("0.70"); // room setup redone: the origin turned by two degrees
			CHECK(roomSetupFingerprint(0, chap) != newest);
			CHECK(roomSetupFingerprint(1773250693ull, chap) == first); // the other universe is untouched
			CHECK(roomSetupFingerprint(0, dir / L"missing.vrchap").empty());
			{
				std::ofstream out(chap, std::ios::binary);
				out << "not json at all {{{";
			}
			CHECK(roomSetupFingerprint(0, chap).empty());
			std::error_code ec;
			std::filesystem::remove(chap, ec);
			Settings room = defaultSettings();
			CHECK(setConfigValue(room, "tracker.room_setup", newest));
			CHECK(getConfigValue(room, "tracker.room_setup") == newest);
		}

		// awkward doubles survive exactly
		Settings precise = defaultSettings();
		precise.tracker.offsetForward = 12.345678901234567;
		precise.filter.translationStrength = 1.0 / 3.0;
		precise.tracker.savedRef = {{1.25, -0.000123456789, 3e-9}, normalize(Quat{0.1, 0.2, 0.3, 0.4})};
		CHECK(saveConfig(precise, &error));
		Settings loaded3 = defaultSettings();
		CHECK(loadConfig(loaded3, &error));
		CHECK(loaded3.tracker.offsetForward == precise.tracker.offsetForward);
		CHECK(loaded3.filter.translationStrength == precise.filter.translationStrength);
		CHECK(loaded3.tracker.savedRef.p.y == precise.tracker.savedRef.p.y);
		CHECK(loaded3.tracker.savedRef.p.z == precise.tracker.savedRef.p.z);
		CHECK(loaded3.tracker.savedRef.q.w == precise.tracker.savedRef.q.w);
		CHECK(loaded3.tracker.savedRef.q.z == precise.tracker.savedRef.q.z);
	}

	// --- comments, unknown lines and formatting survive a save
	{
		writeAll(file, "; my personal header\n"
		               "\n"
		               "[translation_filter]\n"
		               "# hash comment\n"
		               "strength=0.50   ; my note\n"
		               "  Order = 3\n"
		               "\n"
		               "[overlay]\n"
		               "marker_size = 10.0\n"
		               "\n"
		               "[rotation_filter]\n"
		               "strength = 0.50\n"
		               "some line without meaning\n"
		               "[tracker]\n"
		               "type = flypt\n"
		               "side = left\n"
		               "serial =\n");
		Settings s = defaultSettings();
		std::string error;
		CHECK(loadConfig(s, &error));
		CHECK(s.filter.translationStrength == 0.5);
		CHECK(s.filter.translationOrder == 3);
		CHECK(s.tracker.type == TrackerType::FlyPt);
		CHECK(s.tracker.serial.empty());
		s.filter.translationStrength = 0.7;
		s.tracker.serial = "LHR-1";
		CHECK(saveConfig(s, &error));
		const std::string text = readAll(file);
		CHECK(has(text, "; my personal header\n"));
		CHECK(has(text, "# hash comment\n"));
		CHECK(has(text, "strength=0.7   ; my note\n"));
		CHECK(has(text, "  Order = 3\n"));
		CHECK(has(text, "[overlay]\nmarker_size = 10.0\n"));
		CHECK(has(text, "[rotation_filter]\nstrength = 0.50\n")); // unchanged value keeps its spelling
		CHECK(has(text, "some line without meaning\n"));
		CHECK(has(text, "side = left\n"));
		CHECK(has(text, "serial = LHR-1\n"));
		CHECK(has(text, "type = flypt\n"));
		CHECK(!has(text, "\r\n")); // line ending style is kept
		// missing keys were added to their sections, missing sections appended
		CHECK(has(text, "vertical_factor = 1\n"));
		CHECK(has(text, "[shortcuts]\n"));
		CHECK(has(text, "offset_forward = 0\n"));
		CHECK(text.find("vertical_factor") < text.find("[overlay]"));
		CHECK(text.find("order = 2") > text.find("[rotation_filter]"));
		CHECK(text.find("order = 2") < text.find("[tracker]"));
		Settings again = defaultSettings();
		CHECK(loadConfig(again, &error));
		CHECK(sameSettings(again, s));
		// saving the same settings again changes nothing
		CHECK(saveConfig(again, &error));
		CHECK(readAll(file) == text);
	}

	// --- clamping
	{
		writeAll(file, "[translation_filter]\r\nstrength = 5\r\norder = 9\r\nvertical_factor = -3\r\n"
		               "[rotation_filter]\r\nstrength = -0.2\r\norder = 0\r\n"
		               "[input_stabilizer]\r\nstrength = 1e9\r\nroll = -1\r\n"
		               "[tracker]\r\noffset_yaw_angle = 270\r\nconnection_timeout = -50\r\nconnection_check = -1\r\noffset_forward = 99999\r\n"
		               "[startup]\r\nauto_activate_delay = -1\r\n");
		Settings s = defaultSettings();
		CHECK(loadConfig(s));
		CHECK(s.filter.translationStrength == 1.0);
		CHECK(s.filter.translationOrder == 3);
		CHECK(s.filter.verticalFactor == 0.0);
		CHECK(s.filter.rotationStrength == 0.0);
		CHECK(s.filter.rotationOrder == 1);
		CHECK(s.stabilizer.strength == 1.0);
		CHECK(s.stabilizer.factor[kRoll] == 0.0);
		CHECK(s.tracker.offsetYaw == -90.0);
		CHECK(s.tracker.connectionTimeout == -1.0);
		CHECK(s.tracker.connectionCheck == 0.0);
		CHECK(s.tracker.offsetForward == 1000.0);
		CHECK(s.general.autoActivateDelay == 0.0);
		Settings t = defaultSettings();
		CHECK(setConfigValue(t, "translation_filter.strength", "7"));
		CHECK(t.filter.translationStrength == 1.0);
		CHECK(setConfigValue(t, "rotation_filter.order", "2.0"));
		CHECK(t.filter.rotationOrder == 2);
		CHECK(setConfigValue(t, "translation_filter.strength", " 0,75 ")); // decimal comma, whitespace
		CHECK(t.filter.translationStrength == 0.75);
	}

	// --- malformed input is skipped, never fatal
	{
		std::string junk = "[translation_filter\nstrength = 0.9\n"            // unclosed section: ignored, so is the key before any section
		                   "[translation_filter]\n= 5\nnovalue\nstrength = abc\norder = \nstrength\n"
		                   "[]\n[rotation_filter]\nstrength = nan\nstrength = inf\norder = 1e400\nstrength = 0.25 extra\n"
		                   "[startup]\nenabled = maybe\nauto_activate = yes\n"
		                   "[shortcuts]\nactivate = CTRL+NOSUCHKEY\ncalibrate = CTRL++DEL\nfast_modifier = NONE+ALT\nsave_config = none\n"
		                   "[tracker]\ntype = bogus\n";
		junk += std::string(10000, 'x') + " = 1\n";
		junk += std::string("\0\x01\x02\xff\xfe = \0\n", 10);
		junk += "[rotation_filter]\norder = 3";
		writeAll(file, junk);
		Settings s = defaultSettings();
		std::string error;
		CHECK(loadConfig(s, &error));
		Settings expected = defaultSettings();
		expected.general.autoActivate = true;
		expected.filter.rotationOrder = 3; // last line without a newline still counts
		expected.shortcuts[Action::SaveConfig] = "NONE";
		CHECK(sameSettings(s, expected));

		// binary garbage
		std::string bin;
		for (int i = 0; i < 5000; ++i) bin += static_cast<char>((i * 131 + 7) & 0xff);
		writeAll(file, bin);
		Settings b = defaultSettings();
		CHECK(loadConfig(b, &error));
		CHECK(sameSettings(b, defaults));
		CHECK(saveConfig(b, &error)); // and it can still be saved over
		Settings c = modified;
		CHECK(loadConfig(c, &error));
		CHECK(sameSettings(c, defaults));

		// empty file and a UTF-8 BOM
		writeAll(file, "");
		Settings e = defaultSettings();
		CHECK(loadConfig(e, &error));
		CHECK(sameSettings(e, defaults));
		writeAll(file, "\xEF\xBB\xBF[startup]\nenabled = 0\n");
		CHECK(loadConfig(e, &error));
		CHECK(!e.general.enabled);
	}

	// --- by-name access details
	{
		Settings s = defaultSettings();
		for (const char* alias : {"controller", "vive", "physical", "Controller", " VIVE "}) {
			s.tracker.type = TrackerType::Srs;
			CHECK(setConfigValue(s, "tracker.type", alias));
			CHECK(s.tracker.type == TrackerType::Physical);
			CHECK_EQ_STR(getConfigValue(s, "tracker.type"), "physical");
		}
		CHECK(setConfigValue(s, "tracker.type", "YAW") && s.tracker.type == TrackerType::Yaw);
		CHECK(setConfigValue(s, "tracker.type", "srs") && s.tracker.type == TrackerType::Srs);
		CHECK(setConfigValue(s, "tracker.type", "flypt") && s.tracker.type == TrackerType::FlyPt);
		CHECK(setConfigValue(s, "tracker.type", "rotovr") && s.tracker.type == TrackerType::RotoVr);
		CHECK_EQ_STR(getConfigValue(s, "tracker.type"), "rotovr");
		CHECK(!setConfigValue(s, "tracker.type", "bogus"));
		CHECK(s.tracker.type == TrackerType::RotoVr);
		CHECK(!setConfigValue(s, "tracker.nonexistent", "1"));
		CHECK(!setConfigValue(s, "", "1"));
		CHECK(!setConfigValue(s, "translation_filter.strength", ""));
		CHECK(!setConfigValue(s, "translation_filter.strength", "abc"));
		CHECK(!setConfigValue(s, "startup.enabled", "2"));
		CHECK(getConfigValue(s, "no.such.key").empty());
		CHECK(setConfigValue(s, "Translation_Filter.Strength", "0.3")); // names are case-insensitive
		CHECK(s.filter.translationStrength == 0.3);
		CHECK(setConfigValue(s, "shortcuts.activate", "ctrl + f5"));
		CHECK_EQ_STR(getConfigValue(s, "shortcuts.activate"), "CTRL+F5");
		CHECK(!setConfigValue(s, "shortcuts.activate", "CTRL+FOO"));
		CHECK_EQ_STR(getConfigValue(s, "shortcuts.activate"), "CTRL+F5");
		CHECK(setConfigValue(s, "shortcuts.activate", "NONE"));
		CHECK(setConfigValue(s, "input_stabilizer.surge", "0.5") && s.stabilizer.factor[kSurge] == 0.5);
		CHECK(setConfigValue(s, "input_stabilizer.sway", "0.6") && s.stabilizer.factor[kSway] == 0.6);
		CHECK(setConfigValue(s, "input_stabilizer.heave", "0.7") && s.stabilizer.factor[kHeave] == 0.7);
		CHECK(setConfigValue(s, "input_stabilizer.yaw", "0.8") && s.stabilizer.factor[kYaw] == 0.8);
		CHECK(setConfigValue(s, "input_stabilizer.pitch", "0.9") && s.stabilizer.factor[kPitch] == 0.9);
		CHECK(setConfigValue(s, "pose_modifier.tracker_pitch", "2") && s.modifier.tracker[kPitch] == 2.0);
		CHECK(setConfigValue(s, "pose_modifier.hmd_sway", "3") && s.modifier.hmd[kSway] == 3.0);
		CHECK(setConfigValue(s, "tracker.cor_a", "0.5") && s.tracker.savedRef.q.w == 0.5);
		CHECK(setConfigValue(s, "tracker.cor_b", "0.5") && s.tracker.savedRef.q.x == 0.5);
		CHECK(setConfigValue(s, "tracker.cor_c", "0.5") && s.tracker.savedRef.q.y == 0.5);
		CHECK(setConfigValue(s, "tracker.cor_d", "0.5") && s.tracker.savedRef.q.z == 0.5);
		CHECK(setConfigValue(s, "compensation.rotation", "off") && !s.general.compensateRotation);
		CHECK(setConfigValue(s, "debug.log_verbose", "TRUE") && s.general.verboseLogging);
	}

	// --- an OXRMC file: unknown keys ignored, all-zero cor quaternion becomes identity
	{
		writeAll(file, "[startup]\r\nenabled = 1\r\nphysical_enabled = 1\r\n[tracker]\r\ntype = controller\r\nside = left\r\n"
		               "cor_x = 1.5\r\ncor_a = 0.0\r\ncor_b = 0.0\r\ncor_c = 0.0\r\ncor_d = 0.0\r\n"
		               "[shortcuts]\r\ntoggle_overlay = CTRL+D\r\nactivate = CTRL+INS\r\n");
		Settings s = defaultSettings();
		s.tracker.type = TrackerType::Yaw;
		CHECK(loadConfig(s));
		CHECK(s.tracker.type == TrackerType::Physical);
		CHECK(s.tracker.savedRef.p.x == 1.5);
		CHECK(s.tracker.savedRef.q.w == 1.0 && s.tracker.savedRef.q.x == 0.0);
		CHECK(saveConfig(s));
		const std::string text = readAll(file);
		CHECK(has(text, "toggle_overlay = CTRL+D\r\n"));
		CHECK(has(text, "type = controller\r\n")); // alias with the same meaning is left alone
		CHECK(has(text, "cor_a = 1\r\n"));
	}

	SetEnvironmentVariableW(detail::kConfigDirEnvVar, nullptr);
	removeDir(dir);
}

// ------------------------------------------------------------------ hotkeys

std::set<int> g_keysDown;
int g_keyQueries = 0;
bool fakeKeyState(int vk) {
	++g_keyQueries;
	if (g_keysDown.count(vk)) return true;
	// generic modifiers follow their left/right variants, as the real keyboard does
	if (vk == VK_CONTROL) return g_keysDown.count(VK_LCONTROL) || g_keysDown.count(VK_RCONTROL);
	if (vk == VK_SHIFT) return g_keysDown.count(VK_LSHIFT) || g_keysDown.count(VK_RSHIFT);
	if (vk == VK_MENU) return g_keysDown.count(VK_LMENU) || g_keysDown.count(VK_RMENU);
	return false;
}

std::vector<ActionEvent> pollAt(Hotkeys& h, double t) {
	std::vector<ActionEvent> out;
	h.poll(t, out);
	return out;
}

void testHotkeys() {
	using detail::ParsedShortcut;
	using detail::parseShortcut;

	// --- parsing
	{
		ParsedShortcut p;
		std::string err;
		CHECK(parseShortcut("CTRL+SHIFT+HOME", p, &err) && p.count == 3);
		CHECK(p.keys[0] == VK_CONTROL && p.keys[1] == VK_SHIFT && p.keys[2] == VK_HOME);
		CHECK(parseShortcut("ctrl + ins", p) && p.count == 2 && p.keys[1] == VK_INSERT);
		CHECK(parseShortcut("NONE", p) && p.count == 0);
		CHECK(parseShortcut("none", p) && p.count == 0);
		CHECK(parseShortcut("", p) && p.count == 0);
		CHECK(parseShortcut("A", p) && p.count == 1 && p.keys[0] == 'A');
		CHECK(parseShortcut("z", p) && p.keys[0] == 'Z');
		CHECK(parseShortcut("0", p) && p.keys[0] == '0');
		CHECK(parseShortcut("CTRL+9", p) && p.keys[1] == '9');
		CHECK(parseShortcut("F1", p) && p.keys[0] == VK_F1);
		CHECK(parseShortcut("F12", p) && p.keys[0] == VK_F12);
		CHECK(parseShortcut("F24", p) && p.keys[0] == VK_F24);
		CHECK(parseShortcut("CTRL+CTRL+A", p) && p.count == 2); // duplicates collapse
		struct { const char* name; int vk; } names[] = {
			{"SHIFT", VK_SHIFT}, {"CTRL", VK_CONTROL}, {"ALT", VK_MENU}, {"LSHIFT", VK_LSHIFT}, {"RSHIFT", VK_RSHIFT},
			{"LCTRL", VK_LCONTROL}, {"RCTRL", VK_RCONTROL}, {"LALT", VK_LMENU}, {"RALT", VK_RMENU}, {"BACKQUOTE", VK_OEM_3},
			{"TAB", VK_TAB}, {"CAPS", VK_CAPITAL}, {"PLUS", VK_OEM_PLUS}, {"MINUS", VK_OEM_MINUS}, {"OPENBRACKET", VK_OEM_4},
			{"CLOSEBRACKET", VK_OEM_6}, {"SEMICOLON", VK_OEM_1}, {"QUOTE", VK_OEM_7}, {"BACKSLASH", VK_OEM_5},
			{"COMMA", VK_OEM_COMMA}, {"PERIOD", VK_OEM_PERIOD}, {"SLASH", VK_OEM_2}, {"BACK", VK_BACK}, {"CLR", VK_CLEAR},
			{"RETURN", VK_RETURN}, {"ESC", VK_ESCAPE}, {"SPACE", VK_SPACE}, {"LEFT", VK_LEFT}, {"UP", VK_UP}, {"RIGHT", VK_RIGHT},
			{"DOWN", VK_DOWN}, {"INS", VK_INSERT}, {"DEL", VK_DELETE}, {"HOME", VK_HOME}, {"END", VK_END}, {"PGUP", VK_PRIOR},
			{"PGDN", VK_NEXT}, {"NUM0", VK_NUMPAD0}, {"NUM5", VK_NUMPAD5}, {"NUM9", VK_NUMPAD9}, {"NUMLOCK", VK_NUMLOCK},
			{"NUMDIVIDE", VK_DIVIDE}, {"NUMMULTIPLY", VK_MULTIPLY}, {"NUMSUBTRACT", VK_SUBTRACT}, {"NUMADD", VK_ADD},
			{"NUMDECIMAL", VK_DECIMAL}, {"NUMSEPARATOR", VK_SEPARATOR}, {"PRTSC", VK_SNAPSHOT}, {"SCROLL", VK_SCROLL},
			{"PAUSE", VK_PAUSE}, {"SELECT", VK_SELECT}, {"PRINT", VK_PRINT}, {"HELP", VK_HELP}, {"EXEC", VK_EXECUTE},
		};
		for (const auto& n : names) {
			const bool ok = parseShortcut(n.name, p) && p.count == 1 && p.keys[0] == n.vk;
			if (!ok) std::printf("  key name %s\n", n.name);
			CHECK(ok);
		}
		// errors
		CHECK(!parseShortcut("CTRL+FOO", p, &err) && p.count == 0);
		CHECK(err.find("FOO") != std::string::npos);
		CHECK(!parseShortcut("CTRL+", p));
		CHECK(!parseShortcut("+A", p));
		CHECK(!parseShortcut("CTRL++A", p));
		CHECK(!parseShortcut("NONE+A", p));
		CHECK(!parseShortcut("CTRL+NONE", p));
		CHECK(!parseShortcut("F0", p));
		CHECK(!parseShortcut("F25", p));
		CHECK(!parseShortcut("F01", p));
		CHECK(!parseShortcut("NUM10", p));
		CHECK(!parseShortcut("!", p));
		CHECK(!parseShortcut("A+B+C+D+E+F+G+H+I", p)); // more than 8 keys
		CHECK(parseShortcut("A+B+C+D+E+F+G+H", p) && p.count == 8);
		CHECK(!parseShortcut(std::string(1000, 'A'), p));
		// every default shortcut parses
		const Settings defaults = defaultSettings();
		for (const auto& [action, text] : defaults.shortcuts) CHECK(parseShortcut(text, p));
		CHECK(defaults.shortcuts.size() == static_cast<size_t>(Action::Count) - 1);
	}

	detail::setKeyStateSource(fakeKeyState);
	g_keysDown.clear();

	// --- configure reports unparsable entries, the rest keeps working
	{
		Settings s = defaultSettings();
		s.shortcuts[Action::Calibrate] = "CTRL+NOPE";
		s.shortcuts[static_cast<Action>(9999)] = "CTRL+A"; // invalid action id is ignored
		s.fastModifier = "BOGUS";
		std::vector<std::string> errors;
		Hotkeys h;
		h.configure(s, &errors);
		CHECK(errors.size() == 2);
		bool sawCalibrate = false, sawFast = false;
		for (const auto& e : errors) {
			sawCalibrate = sawCalibrate || e.find("calibrate") != std::string::npos;
			sawFast = sawFast || e.find("fast_modifier") != std::string::npos;
		}
		CHECK(sawCalibrate && sawFast);
		CHECK(pollAt(h, 0.0).empty());
		g_keysDown = {VK_CONTROL, VK_DELETE};
		CHECK(pollAt(h, 0.1).empty()); // calibrate is unbound now
		g_keysDown = {VK_CONTROL, VK_INSERT};
		const auto ev = pollAt(h, 0.2);
		CHECK(ev.size() == 1 && ev[0].action == Action::ToggleActive && !ev[0].fast);
		g_keysDown.clear();
		h.configure(s); // errors pointer is optional
	}

	Hotkeys h;
	std::vector<std::string> errors;
	h.configure(defaultSettings(), &errors);
	CHECK(errors.empty());
	double t = 100.0;
	const auto step = [&](double dt) {
		t += dt;
		return pollAt(h, t);
	};

	// --- press edge, no repeat for non-repeating actions
	{
		g_keysDown.clear();
		CHECK(step(0.001).empty());
		g_keysDown = {VK_CONTROL};
		CHECK(step(0.001).empty());
		g_keysDown = {VK_CONTROL, VK_INSERT};
		auto ev = step(0.001);
		CHECK(ev.size() == 1 && ev[0].action == Action::ToggleActive && !ev[0].fast);
		int fired = 0;
		for (int i = 0; i < 2000; ++i) fired += static_cast<int>(step(0.001).size()); // held for 2 s
		CHECK(fired == 0);
		g_keysDown = {VK_CONTROL};
		CHECK(step(0.001).empty());
		g_keysDown = {VK_CONTROL, VK_INSERT};
		ev = step(0.001);
		CHECK(ev.size() == 1 && ev[0].action == Action::ToggleActive);
		g_keysDown.clear();
		CHECK(step(0.001).empty());
		// the key alone, without its modifier, does nothing
		g_keysDown = {VK_INSERT};
		CHECK(step(0.001).empty());
		g_keysDown.clear();
		step(0.001);
	}

	// --- auto-repeat: after 300 ms, then every ~100 ms
	{
		g_keysDown = {VK_CONTROL, VK_OEM_PLUS};
		const double t0 = t + 0.001;
		std::vector<double> times;
		for (int i = 0; i < 1000; ++i) {
			const auto ev = step(0.001);
			for (const auto& e : ev) {
				CHECK(e.action == Action::TranslationFilterInc && !e.fast);
				times.push_back(t - t0);
			}
		}
		// 1 s held: press at 0, repeats at 0.3, 0.4, ... 0.9
		CHECK(times.size() == 8);
		if (times.size() == 8) {
			CHECK(std::fabs(times[0]) < 1e-9);
			CHECK(std::fabs(times[1] - 0.3) < 0.002);
			CHECK(std::fabs(times[2] - 0.4) < 0.004);
			CHECK(std::fabs(times[7] - 0.9) < 0.01);
		}
		g_keysDown.clear();
		CHECK(step(0.001).empty());
		// released before the delay: exactly one event
		g_keysDown = {VK_CONTROL, VK_OEM_PLUS};
		int fired = 0;
		for (int i = 0; i < 250; ++i) fired += static_cast<int>(step(0.001).size());
		CHECK(fired == 1);
		g_keysDown.clear();
		step(0.001);

		// every inc/dec/offset/rotate action repeats, nothing else does
		const Settings defaults = defaultSettings();
		const std::set<Action> repeating = {Action::TranslationFilterInc, Action::TranslationFilterDec, Action::RotationFilterInc,
		                                    Action::RotationFilterDec, Action::StabilizerInc, Action::StabilizerDec, Action::OffsetForward,
		                                    Action::OffsetBack, Action::OffsetUp, Action::OffsetDown, Action::OffsetRight, Action::OffsetLeft,
		                                    Action::RotateRight, Action::RotateLeft};
		for (const auto& [action, text] : defaults.shortcuts) {
			ParsedShortcut p;
			parseShortcut(text, p);
			if (p.count == 0) continue;
			g_keysDown.clear();
			step(0.01);
			for (int i = 0; i < p.count; ++i) g_keysDown.insert(p.keys[i]);
			int count = 0;
			bool onlyThis = true;
			for (int i = 0; i < 50; ++i) { // 0.5 s
				for (const auto& e : step(0.01)) {
					++count;
					onlyThis = onlyThis && e.action == action;
				}
			}
			const int expected = repeating.count(action) ? 3 : 1; // press, +0.3, +0.4
			if (count != expected || !onlyThis) std::printf("  action %s fired %d times\n", actionName(action), count);
			CHECK(count == expected);
			CHECK(onlyThis);
		}
		g_keysDown.clear();
		step(0.01);
	}

	// --- extra modifiers suppress, the fast modifier does not
	{
		g_keysDown = {VK_CONTROL, VK_SHIFT, VK_INSERT};
		CHECK(step(0.01).empty());
		g_keysDown = {VK_CONTROL, VK_INSERT}; // releasing the extra modifier counts as a press
		CHECK(step(0.01).size() == 1);
		g_keysDown.clear();
		step(0.01);

		g_keysDown = {VK_CONTROL, VK_MENU, VK_OEM_PLUS};
		auto ev = step(0.01);
		CHECK(ev.size() == 1 && ev[0].action == Action::TranslationFilterInc && ev[0].fast);
		ev.clear();
		for (int i = 0; i < 35; ++i)
			for (const auto& e : step(0.01)) ev.push_back(e);
		CHECK(ev.size() == 1 && ev[0].fast); // repeats report it too
		g_keysDown = {VK_CONTROL, VK_OEM_PLUS};
		step(0.01);
		g_keysDown.clear();
		step(0.01);

		// CTRL+SHIFT+PERIOD is toggle_recording, not rotate_right (CTRL+PERIOD)
		g_keysDown = {VK_CONTROL, VK_SHIFT, VK_OEM_PERIOD};
		ev = step(0.01);
		CHECK(ev.size() == 1 && ev[0].action == Action::ToggleRecording && !ev[0].fast);
		g_keysDown.clear();
		step(0.01);
		g_keysDown = {VK_CONTROL, VK_OEM_PERIOD};
		ev = step(0.01);
		CHECK(ev.size() == 1 && ev[0].action == Action::RotateRight);
		g_keysDown.clear();
		step(0.01);

		// left/right variants of a modifier satisfy the generic name
		g_keysDown = {VK_RCONTROL, VK_INSERT};
		CHECK(step(0.01).size() == 1);
		g_keysDown.clear();
		step(0.01);

		// fast flag without any shortcut: no event
		g_keysDown = {VK_MENU};
		CHECK(step(0.01).empty());
		g_keysDown.clear();
		step(0.01);
	}

	// --- side-specific modifiers, custom fast modifier, NONE
	{
		Settings s = defaultSettings();
		s.shortcuts.clear();
		s.shortcuts[Action::ToggleActive] = "LCTRL+A";
		s.shortcuts[Action::OffsetUp] = "B";
		s.shortcuts[Action::Calibrate] = "NONE";
		s.fastModifier = "CTRL+SHIFT";
		Hotkeys k;
		k.configure(s, &errors);
		CHECK(errors.empty());
		double tk = 0;
		const auto kstep = [&]() {
			tk += 0.01;
			return pollAt(k, tk);
		};
		g_keysDown.clear();
		kstep();
		g_keysDown = {VK_LCONTROL, 'A'};
		CHECK(kstep().size() == 1);
		g_keysDown.clear();
		kstep();
		g_keysDown = {VK_RCONTROL, 'A'};
		CHECK(kstep().empty()); // wrong side
		g_keysDown.clear();
		kstep();
		g_keysDown = {VK_LCONTROL, VK_RCONTROL, 'A'};
		CHECK(kstep().size() == 1); // right ctrl belongs to the fast modifier (generic CTRL), so it is tolerated
		g_keysDown.clear();
		kstep();
		g_keysDown = {'B'};
		auto ev = kstep();
		CHECK(ev.size() == 1 && ev[0].action == Action::OffsetUp && !ev[0].fast);
		g_keysDown.clear();
		kstep();
		g_keysDown = {'B', VK_CONTROL};
		ev = kstep();
		CHECK(ev.size() == 1 && !ev[0].fast); // only half of the fast modifier
		g_keysDown.clear();
		kstep();
		g_keysDown = {'B', VK_CONTROL, VK_SHIFT};
		ev = kstep();
		CHECK(ev.size() == 1 && ev[0].fast);
		g_keysDown.clear();
		kstep();
		g_keysDown = {'B', VK_MENU};
		CHECK(kstep().empty()); // ALT is an unrelated modifier here
		g_keysDown.clear();
		kstep();

		// no fast modifier at all
		s.fastModifier = "NONE";
		k.configure(s, &errors);
		g_keysDown.clear();
		kstep();
		g_keysDown = {'B'};
		ev = kstep();
		CHECK(ev.size() == 1 && !ev[0].fast);
		g_keysDown = {'B', VK_MENU};
		CHECK(kstep().empty());
		g_keysDown.clear();
	}

	// --- keys already held when configure() runs do not fire (reload_config must not loop)
	{
		Settings s = defaultSettings();
		Hotkeys k;
		g_keysDown = {VK_CONTROL, VK_SHIFT, 'L'};
		k.configure(s);
		int fired = 0;
		for (int i = 0; i < 100; ++i) fired += static_cast<int>(pollAt(k, i * 0.01).size());
		CHECK(fired == 0);
		k.configure(s); // reconfigure while held
		for (int i = 100; i < 200; ++i) fired += static_cast<int>(pollAt(k, i * 0.01).size());
		CHECK(fired == 0);
		g_keysDown.clear();
		CHECK(pollAt(k, 2.01).empty());
		g_keysDown = {VK_CONTROL, VK_SHIFT, 'L'};
		const auto ev = pollAt(k, 2.02);
		CHECK(ev.size() == 1 && ev[0].action == Action::ReloadConfig);
		g_keysDown.clear();
	}

	// --- robustness: unconfigured object, odd clock values, bounded key queries
	{
		Hotkeys k;
		CHECK(pollAt(k, 0).empty());
		k.configure(defaultSettings());
		g_keysDown = {VK_CONTROL, VK_OEM_PLUS};
		pollAt(k, 10.0);
		g_keysDown.clear();
		pollAt(k, 10.1);
		g_keysDown = {VK_CONTROL, VK_OEM_PLUS};
		CHECK(pollAt(k, 10.2).size() == 1);
		CHECK(pollAt(k, 5.0).empty());            // clock jumped back: repeat timer restarts
		CHECK(pollAt(k, 5.2).empty());
		CHECK(pollAt(k, 5.31).size() == 1);
		CHECK(pollAt(k, std::nan("")).empty());
		g_keyQueries = 0;
		pollAt(k, 6.0);
		CHECK(g_keyQueries > 0 && g_keyQueries <= 40); // each distinct key is sampled once per poll
		g_keysDown.clear();
	}

	detail::setKeyStateSource(nullptr);
	{
		Hotkeys k; // real keyboard source: must simply not crash
		k.configure(defaultSettings());
		std::vector<ActionEvent> out;
		k.poll(0.0, out);
		k.poll(0.001, out);
	}
}

// ------------------------------------------------------------------ sound

uint32_t rd32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }
uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

void testSound() {
	// No audio is played here; only the generated buffers are checked.
	const int count = static_cast<int>(Sound::RecordingStopped) + 1;
	std::vector<std::string> blobs;
	for (int i = 0; i < count; ++i) {
		const detail::WavView w = detail::soundWav(static_cast<Sound>(i));
		CHECK(w.data != nullptr && w.size > 44);
		if (!w.data || w.size <= 44) continue;
		CHECK(std::memcmp(w.data, "RIFF", 4) == 0);
		CHECK(std::memcmp(w.data + 8, "WAVE", 4) == 0);
		CHECK(std::memcmp(w.data + 12, "fmt ", 4) == 0);
		CHECK(std::memcmp(w.data + 36, "data", 4) == 0);
		CHECK(rd32(w.data + 4) == w.size - 8);
		CHECK(rd32(w.data + 16) == 16);
		CHECK(rd16(w.data + 20) == 1); // PCM
		const uint16_t channels = rd16(w.data + 22);
		const uint32_t rate = rd32(w.data + 24);
		const uint16_t bits = rd16(w.data + 34);
		CHECK(channels == 1 && bits == 16 && rate >= 8000 && rate <= 48000);
		CHECK(rd32(w.data + 28) == rate * channels * bits / 8);
		CHECK(rd16(w.data + 32) == channels * bits / 8);
		const uint32_t dataBytes = rd32(w.data + 40);
		CHECK(dataBytes == w.size - 44);
		CHECK(dataBytes % 2 == 0);
		const double seconds = static_cast<double>(dataBytes / 2) / rate;
		CHECK(seconds > 0.02 && seconds < 0.4);
		int peak = 0;
		for (size_t k = 44; k + 1 < w.size; k += 2) {
			const int v = static_cast<int16_t>(rd16(w.data + k));
			peak = std::max(peak, std::abs(v));
		}
		CHECK(peak > 2000);              // audible
		CHECK(peak <= 32767 * 26 / 100); // about -12 dBFS at most
		CHECK(static_cast<int16_t>(rd16(w.data + 44)) == 0); // starts at silence (no click)
		blobs.emplace_back(reinterpret_cast<const char*>(w.data), w.size);
		// the same buffer is returned every time
		CHECK(detail::soundWav(static_cast<Sound>(i)).data == w.data);
	}
	for (size_t a = 0; a < blobs.size(); ++a)
		for (size_t b = a + 1; b < blobs.size(); ++b) CHECK(blobs[a] != blobs[b]); // all cues differ
	CHECK(detail::soundWav(static_cast<Sound>(999)).data == nullptr);
	playSound(static_cast<Sound>(999)); // out of range: ignored
	detail::shutdownSound();            // nothing running: no-op

	// lazy construction is thread-safe
	std::vector<std::thread> threads;
	std::atomic<int> bad{0};
	for (int i = 0; i < 8; ++i)
		threads.emplace_back([&] {
			for (int k = 0; k < count; ++k)
				if (!detail::soundWav(static_cast<Sound>(k)).data) ++bad;
		});
	for (auto& th : threads) th.join();
	CHECK(bad == 0);
}

// ------------------------------------------------------------------ recorder

std::vector<std::string> splitLinesOf(const std::string& text) {
	std::vector<std::string> lines;
	size_t pos = 0;
	while (pos < text.size()) {
		size_t nl = text.find('\n', pos);
		if (nl == std::string::npos) nl = text.size();
		std::string line = text.substr(pos, nl - pos);
		if (!line.empty() && line.back() == '\r') line.pop_back();
		lines.push_back(line);
		pos = nl + 1;
	}
	return lines;
}

std::vector<std::string> splitCsv(const std::string& line) {
	std::vector<std::string> cells;
	size_t pos = 0;
	while (true) {
		const size_t c = line.find(',', pos);
		cells.push_back(line.substr(pos, c == std::string::npos ? std::string::npos : c - pos));
		if (c == std::string::npos) break;
		pos = c + 1;
	}
	return cells;
}

std::vector<std::filesystem::path> recordings(const std::filesystem::path& dir) {
	std::vector<std::filesystem::path> files;
	std::error_code ec;
	for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
		const std::wstring name = e.path().filename().wstring();
		if (name.rfind(L"recording_", 0) == 0 && e.path().extension() == L".csv") files.push_back(e.path());
	}
	std::sort(files.begin(), files.end());
	return files;
}

void testRecorder() {
	const std::filesystem::path dir = makeTempDir(L"recorder");
	const std::filesystem::path sub = dir / L"nested" / L"rec";

	RecordSample sample{};
	sample.time = 1.5;
	sample.rawDof = {1.0, 2.0, 3.0, 4.0, 5.0, 6.0};
	sample.tracker = {{0.1, 0.2, 0.3}, fromEuler({10 * kDegToRad, 20 * kDegToRad, 30 * kDegToRad})};
	sample.reference = {{1, 2, 3}, Quat{}};
	sample.delta = {{-0.5, 0, 0.25}, fromAxisAngle({0, 1, 0}, 90 * kDegToRad)};
	sample.hmd = {{0, 1.7, 0}, fromAxisAngle({1, 0, 0}, -45 * kDegToRad)};
	sample.active = true;

	{
		Recorder r;
		CHECK(!r.recording());
		r.add(sample); // not recording: ignored
		r.stop();
		std::string error;
		CHECK(r.start(sub, &error)); // directory is created
		CHECK(r.recording());
		auto files = recordings(sub);
		CHECK(files.size() == 1);
		if (!files.empty()) {
			// name: recording_yyyy-mm-dd_hh-mm-ss.csv
			const std::wstring name = files[0].filename().wstring();
			CHECK(name.size() == std::wcslen(L"recording_2026-01-01_00-00-00.csv"));
			CHECK(name[14] == L'-' && name[17] == L'-' && name[20] == L'_' && name[23] == L'-' && name[26] == L'-');
		}
		// nothing reaches the disk right away, the buffer is flushed after ~0.5 s
		r.add(sample);
		CHECK(!files.empty() && std::filesystem::file_size(files[0]) == 0);
		Sleep(650);
		sample.active = false;
		sample.time = 2.5;
		r.add(sample);
		CHECK(!files.empty() && std::filesystem::file_size(files[0]) > 0);
		r.stop();
		CHECK(!r.recording());
		r.add(sample); // after stop: ignored
		files = recordings(sub);
		CHECK(files.size() == 1);
		if (!files.empty()) {
			const auto lines = splitLinesOf(readAll(files[0]));
			CHECK(lines.size() == 3);
			if (lines.size() == 3) {
				const auto head = splitCsv(lines[0]);
				CHECK(head.size() == 32);
				CHECK(head[0] == "time" && head[1] == "active" && head[2] == "sway" && head[3] == "surge" && head[4] == "heave");
				CHECK(head[5] == "yaw" && head[6] == "roll" && head[7] == "pitch");
				CHECK(head[8] == "tracker_x" && head[11] == "tracker_pitch" && head[12] == "tracker_yaw" && head[13] == "tracker_roll");
				CHECK(head[14] == "reference_x" && head[20] == "delta_x" && head[26] == "hmd_x" && head[31] == "hmd_roll");
				const auto row = splitCsv(lines[1]);
				CHECK(row.size() == 32);
				if (row.size() == 32) {
					CHECK(std::stod(row[0]) == 1.5);
					CHECK(row[1] == "1");
					for (int i = 0; i < 6; ++i) CHECK(std::stod(row[2 + i]) == i + 1.0);
					CHECK(std::fabs(std::stod(row[8]) - 0.1) < 1e-6 && std::fabs(std::stod(row[10]) - 0.3) < 1e-6);
					CHECK(std::fabs(std::stod(row[11]) - 10) < 1e-3); // pitch
					CHECK(std::fabs(std::stod(row[12]) - 20) < 1e-3); // yaw
					CHECK(std::fabs(std::stod(row[13]) - 30) < 1e-3); // roll
					CHECK(std::stod(row[14]) == 1 && std::stod(row[15]) == 2 && std::stod(row[16]) == 3);
					CHECK(std::stod(row[17]) == 0 && std::stod(row[18]) == 0 && std::stod(row[19]) == 0);
					CHECK(std::fabs(std::stod(row[20]) + 0.5) < 1e-9);
					CHECK(std::fabs(std::stod(row[24]) - 90) < 1e-3);  // delta yaw
					CHECK(std::fabs(std::stod(row[27]) - 1.7) < 1e-9);
					CHECK(std::fabs(std::stod(row[29]) + 45) < 1e-3);  // hmd pitch
				}
				const auto row2 = splitCsv(lines[2]);
				CHECK(row2.size() == 32 && row2[1] == "0" && std::stod(row2[0]) == 2.5);
			}
		}
	}

	// roll-over after 36000 rows; odd values do not break the format
	{
		Recorder r;
		CHECK(r.start(dir));
		const int total = detail::kRecorderMaxRows + 500;
		for (int i = 0; i < total; ++i) {
			sample.time = i * 0.001;
			if (i == 10) {
				RecordSample odd = sample;
				odd.rawDof[0] = std::nan("");
				odd.tracker.p.x = INFINITY;
				odd.hmd.p.y = 1e300;
				odd.delta.q = Quat{0, 0, 0, 0};
				odd.reference.q = Quat{std::nan(""), 0, 0, 0};
				r.add(odd);
			} else {
				r.add(sample);
			}
		}
		CHECK(r.recording());
		const auto during = recordings(dir);
		CHECK(during.size() == 2);
		{
			Recorder second; // a second recording in the same second gets its own file
			CHECK(second.start(dir));
			CHECK(recordings(dir).size() == 3);
		} // destructor stops it
		r.stop();
		const auto files = recordings(dir);
		CHECK(files.size() == 3);
		size_t rowsTotal = 0;
		std::vector<size_t> counts;
		for (const auto& f : files) {
			const auto lines = splitLinesOf(readAll(f));
			CHECK(!lines.empty() && lines[0].rfind("time,active,sway,", 0) == 0);
			bool wellFormed = true;
			for (size_t i = 1; i < lines.size(); ++i) wellFormed = wellFormed && std::count(lines[i].begin(), lines[i].end(), ',') == 31;
			CHECK(wellFormed);
			counts.push_back(lines.empty() ? 0 : lines.size() - 1);
			rowsTotal += counts.back();
		}
		std::sort(counts.begin(), counts.end());
		CHECK(rowsTotal == static_cast<size_t>(total));
		CHECK(counts.size() == 3 && counts[0] == 0 && counts[1] == 500 && counts[2] == static_cast<size_t>(detail::kRecorderMaxRows));
	}

	// failure: the "directory" is a file
	{
		const std::filesystem::path blocker = dir / L"blocker";
		writeAll(blocker, "x");
		Recorder r;
		std::string error;
		CHECK(!r.start(blocker, &error));
		CHECK(!error.empty());
		CHECK(!r.recording());
		r.add(sample);
		CHECK(!r.start(blocker)); // error pointer is optional
	}

	removeDir(dir);
}

// ------------------------------------------------------------------ control channel

std::wstring g_testMapping, g_testMutex;

// A client written from the comments in protocol.h only.
struct TestClient {
	HANDLE mapping = nullptr;
	HANDLE mutex = nullptr;
	ControlBlock* block = nullptr;

	bool open() {
		mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, g_testMapping.c_str());
		if (!mapping) return false;
		block = static_cast<ControlBlock*>(MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(ControlBlock)));
		mutex = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, g_testMutex.c_str());
		return block && mutex;
	}
	void close() {
		if (block) UnmapViewOfFile(block);
		if (mapping) CloseHandle(mapping);
		if (mutex) CloseHandle(mutex);
		block = nullptr;
		mapping = mutex = nullptr;
	}
	~TestClient() { close(); }

	void send(const Command& c) {
		WaitForSingleObject(mutex, INFINITE);
		const long w = block->writeIndex;
		std::memcpy(&block->commands[static_cast<uint32_t>(w) % kCommandSlots], &c, sizeof(c));
		InterlockedIncrement(&block->writeIndex);
		ReleaseMutex(mutex);
	}

	bool readStatus(Status& out) const {
		for (int attempt = 0; attempt < 100000; ++attempt) {
			const long before = InterlockedCompareExchange(&block->statusSeq, 0, 0);
			if (before & 1) continue;
			std::memcpy(&out, const_cast<const void*>(static_cast<const volatile void*>(&block->status)), sizeof(out));
			const long after = InterlockedCompareExchange(&block->statusSeq, 0, 0);
			if (before == after) return true;
		}
		return false;
	}
};

Command actionCommand(Action a, bool fast = false) {
	Command c{};
	c.type = static_cast<uint32_t>(CommandType::Action);
	c.action = static_cast<uint32_t>(a);
	c.flags = fast ? 1u : 0u;
	return c;
}

Command setValueCommand(const char* text) {
	Command c{};
	c.type = static_cast<uint32_t>(CommandType::SetValue);
	std::strncpy(c.text, text, sizeof(c.text) - 1);
	return c;
}

Status patternStatus(uint32_t k) {
	Status s;
	std::memset(&s, 0, sizeof(s));
	s.flags = k;
	s.trackerType = k;
	s.translationStrength = s.rotationStrength = s.stabilizerStrength = k;
	s.offsetForward = s.offsetDown = s.offsetRight = s.offsetYaw = k;
	for (PoseStatus* p : {&s.reference, &s.tracker, &s.delta}) {
		for (double& v : p->p) v = k;
		for (double& v : p->q) v = k;
	}
	s.poseRateHz = s.hookMicrosAvg = s.hookMicrosMax = k;
	s.uptimeMs = k;
	const char ch = static_cast<char>('a' + k % 26);
	std::memset(s.message, ch, sizeof(s.message) - 1);
	for (DeviceStatus& d : s.devices) {
		d.present = d.deviceClass = d.role = static_cast<uint8_t>(k);
		std::memset(d.serial, ch, sizeof(d.serial) - 1);
	}
	return s;
}

bool patternConsistent(const Status& s) {
	const uint32_t k = s.flags;
	const char ch = static_cast<char>('a' + k % 26);
	bool ok = s.trackerType == k && s.translationStrength == k && s.rotationStrength == k && s.stabilizerStrength == k &&
	          s.offsetForward == k && s.offsetYaw == k && s.reference.p[0] == k && s.reference.q[3] == k && s.tracker.p[2] == k &&
	          s.delta.q[3] == k && s.poseRateHz == k && s.hookMicrosMax == k && s.uptimeMs == k;
	for (size_t i = 0; i + 1 < sizeof(s.message); ++i) ok = ok && s.message[i] == ch;
	ok = ok && s.message[sizeof(s.message) - 1] == 0;
	for (const DeviceStatus& d : s.devices) {
		ok = ok && d.present == static_cast<uint8_t>(k) && d.role == static_cast<uint8_t>(k);
		for (size_t i = 0; i + 1 < sizeof(d.serial); ++i) ok = ok && d.serial[i] == ch;
	}
	return ok;
}

void testControl() {
	g_testMapping = L"Local\\OVRMC_Test_Control_" + std::to_wstring(GetCurrentProcessId());
	g_testMutex = L"Local\\OVRMC_Test_Mutex_" + std::to_wstring(GetCurrentProcessId());
	detail::setControlNamesForTest(g_testMapping.c_str(), g_testMutex.c_str());

	// layout assumptions shared with the clients
	CHECK(sizeof(Command) == 128);
	CHECK(offsetof(ControlBlock, commands) == 32);

	Command c{};
	{
		ControlServer idle; // not opened: everything is a no-op
		CHECK(!idle.poll(c));
		idle.publish(patternStatus(1));
		idle.close();
		TestClient nobody;
		CHECK(!nobody.open()); // no mapping exists yet
	}

	ControlServer server;
	std::string error;
	CHECK(server.open(&error));
	if (!error.empty()) std::printf("  open: %s\n", error.c_str());

	TestClient client;
	CHECK(client.open());
	if (!client.block || !client.mutex) {
		std::printf("  client could not attach (error %lu)\n", GetLastError());
		detail::setControlNamesForTest(nullptr, nullptr);
		return;
	}
	ControlBlock* b = client.block;

	// --- header
	CHECK(b->magic == kProtocolMagic);
	CHECK(b->version == kProtocolVersion);
	CHECK(b->size == sizeof(ControlBlock));
	CHECK(b->driverPid == GetCurrentProcessId());
	CHECK(b->writeIndex == 0 && b->readIndex == 0);
	CHECK((b->statusSeq & 1) == 0);
	CHECK(!server.poll(c));
	{
		Status s;
		CHECK(client.readStatus(s));
		CHECK(s.statusCounter == 0 && s.flags == 0);
	}

	// --- commands arrive in order
	{
		client.send(actionCommand(Action::ToggleActive));
		client.send(actionCommand(Action::TranslationFilterInc, true));
		client.send(setValueCommand("translation_filter.strength=0.7"));
		Command sa{};
		sa.type = static_cast<uint32_t>(CommandType::SetActive);
		sa.value = 1.0;
		client.send(sa);

		CHECK(server.poll(c) && c.type == static_cast<uint32_t>(CommandType::Action) && c.action == static_cast<uint32_t>(Action::ToggleActive) &&
		      c.flags == 0);
		CHECK(server.poll(c) && c.action == static_cast<uint32_t>(Action::TranslationFilterInc) && c.flags == 1);
		CHECK(server.poll(c) && c.type == static_cast<uint32_t>(CommandType::SetValue) &&
		      std::strcmp(c.text, "translation_filter.strength=0.7") == 0);
		CHECK(server.poll(c) && c.type == static_cast<uint32_t>(CommandType::SetActive) && c.value == 1.0);
		CHECK(!server.poll(c));
		CHECK(!server.poll(c));
		CHECK(b->readIndex == b->writeIndex && b->readIndex == 4);
	}

	// --- wraparound far past the 64 slots, including a completely full queue
	{
		uint32_t next = 0, expected = 0;
		bool ordered = true;
		const auto drain = [&] {
			while (server.poll(c)) {
				ordered = ordered && c.type == static_cast<uint32_t>(CommandType::SetActive) && c.value == static_cast<double>(expected);
				++expected;
			}
		};
		const int batches[] = {1, 50, 64, 7, 64, 63, 33, 64, 2, 64};
		for (const int n : batches) {
			for (int i = 0; i < n; ++i) {
				Command sa{};
				sa.type = static_cast<uint32_t>(CommandType::SetActive);
				sa.value = static_cast<double>(next++);
				client.send(sa);
			}
			drain();
		}
		CHECK(ordered);
		CHECK(next == 412 && expected == next);
		CHECK(b->readIndex == b->writeIndex);
	}

	// --- garbage is dropped or sanitised
	{
		Command bad{};
		bad.type = 99; // unknown type
		client.send(bad);
		bad = Command{};
		bad.type = 0; // CommandType::None
		client.send(bad);
		client.send(actionCommand(Action::None));
		client.send(actionCommand(Action::Count));
		client.send(actionCommand(static_cast<Action>(0xFFFFFFFFu)));
		client.send(setValueCommand("no equals sign"));
		client.send(setValueCommand("=value without key"));
		client.send(setValueCommand(""));
		client.send(setValueCommand("key=va\x01lue")); // control character
		bad = Command{};
		bad.type = static_cast<uint32_t>(CommandType::SetActive);
		bad.value = std::nan("");
		client.send(bad);
		std::memset(&bad, 0xff, sizeof(bad)); // all bits set
		client.send(bad);
		client.send(actionCommand(Action::Calibrate)); // the only valid one so far
		CHECK(server.poll(c) && c.action == static_cast<uint32_t>(Action::Calibrate));
		CHECK(!server.poll(c));

		// unterminated text is cut, stray bytes after the terminator are cleared, flags are masked
		Command longText{};
		longText.type = static_cast<uint32_t>(CommandType::SetValue);
		std::memset(longText.text, 'x', sizeof(longText.text));
		longText.text[1] = '=';
		client.send(longText);
		CHECK(server.poll(c));
		CHECK(c.text[sizeof(c.text) - 1] == '\0' && std::strlen(c.text) == sizeof(c.text) - 1);

		Command tail = setValueCommand("a=b");
		std::memset(tail.text + 4, 'z', 20);
		tail.reserved = 77;
		tail.value = INFINITY;
		client.send(tail);
		CHECK(server.poll(c) && std::strcmp(c.text, "a=b") == 0 && c.text[4] == 0 && c.text[23] == 0 && c.reserved == 0 && c.value == 0);

		Command flagged = actionCommand(Action::OffsetUp);
		flagged.flags = 0xFFFFFFFFu;
		flagged.value = std::nan("");
		client.send(flagged);
		CHECK(server.poll(c) && c.action == static_cast<uint32_t>(Action::OffsetUp) && c.flags == 1 && c.value == 0);
		CHECK(!server.poll(c));
	}

	// --- a misbehaving client moves writeIndex: resync without crashing, later commands still work
	{
		InterlockedExchangeAdd(&b->writeIndex, 1000); // far more than kCommandSlots ahead
		CHECK(!server.poll(c));
		CHECK(!server.poll(c));
		CHECK(b->readIndex == b->writeIndex);
		client.send(actionCommand(Action::SaveConfig));
		CHECK(server.poll(c) && c.action == static_cast<uint32_t>(Action::SaveConfig));
		CHECK(!server.poll(c));

		InterlockedExchange(&b->writeIndex, -12345); // backwards / negative
		CHECK(!server.poll(c));
		client.send(actionCommand(Action::ReloadConfig));
		CHECK(server.poll(c) && c.action == static_cast<uint32_t>(Action::ReloadConfig));
		CHECK(!server.poll(c));

		InterlockedExchange(&b->writeIndex, 0x7FFFFFF0); // across the signed overflow of the index
		CHECK(!server.poll(c));
		for (uint32_t i = 0; i < 40; ++i) {
			Command sa{};
			sa.type = static_cast<uint32_t>(CommandType::SetActive);
			sa.value = i;
			// the documented client procedure, with unsigned arithmetic to stay defined at the overflow
			WaitForSingleObject(client.mutex, INFINITE);
			std::memcpy(&b->commands[static_cast<uint32_t>(b->writeIndex) % kCommandSlots], &sa, sizeof(sa));
			InterlockedIncrement(&b->writeIndex);
			ReleaseMutex(client.mutex);
		}
		bool ordered = true;
		uint32_t n = 0;
		while (server.poll(c)) ordered = ordered && c.value == static_cast<double>(n++);
		CHECK(ordered && n == 40);

		InterlockedExchange(&b->readIndex, 31337); // the shared readIndex is not trusted by the server
		client.send(actionCommand(Action::LogTrackerPose));
		CHECK(server.poll(c) && c.action == static_cast<uint32_t>(Action::LogTrackerPose));
		CHECK(!server.poll(c));
		CHECK(b->readIndex == b->writeIndex);
	}

	// --- status: counter, string termination
	{
		Status s = patternStatus(5);
		std::memset(s.message, 'm', sizeof(s.message)); // not terminated by the caller
		std::memset(s.devices[3].serial, 's', sizeof(s.devices[3].serial));
		s.statusCounter = 999999; // ignored, filled in by the server
		server.publish(s);
		Status r;
		CHECK(client.readStatus(r));
		CHECK(r.statusCounter == 1);
		CHECK(r.flags == 5 && r.uptimeMs == 5);
		CHECK(r.message[sizeof(r.message) - 1] == 0 && r.message[0] == 'm');
		CHECK(r.devices[3].serial[sizeof(r.devices[3].serial) - 1] == 0);
		server.publish(patternStatus(6));
		CHECK(client.readStatus(r) && r.statusCounter == 2 && patternConsistent(r));
		CHECK((b->statusSeq & 1) == 0);
	}

	// --- seqlock: a reader hammering the status never sees a torn snapshot
	{
		std::atomic<bool> stop{false};
		std::atomic<int> torn{0}, reads{0}, failed{0};
		std::atomic<uint64_t> lastCounter{0};
		std::atomic<int> backwards{0};
		std::thread reader([&] {
			Status s;
			while (!stop.load(std::memory_order_relaxed)) {
				if (!client.readStatus(s)) {
					++failed;
					continue;
				}
				++reads;
				if (!patternConsistent(s)) ++torn;
				if (s.statusCounter < lastCounter.load()) ++backwards;
				lastCounter.store(s.statusCounter);
			}
		});
		const ULONGLONG start = GetTickCount64();
		uint32_t k = 7;
		while (GetTickCount64() - start < 1500) {
			for (int i = 0; i < 200; ++i) server.publish(patternStatus(k++));
			SwitchToThread(); // give the reader a chance on small machines
		}
		stop.store(true);
		reader.join();
		std::printf("  seqlock: %u publishes, %d consistent reads, %d torn, %d gave up\n", k - 7, reads.load(), torn.load(), failed.load());
		CHECK(reads > 100);
		CHECK(torn == 0);
		CHECK(backwards == 0);
		Status last;
		CHECK(client.readStatus(last) && last.flags == k - 1 && last.statusCounter == 2 + (k - 7));
	}

	// --- commands and status at the same time from several client threads
	{
		std::vector<std::thread> producers;
		for (int p = 0; p < 4; ++p)
			producers.emplace_back([p] {
				TestClient cl;
				if (!cl.open()) return;
				for (int i = 0; i < 200; ++i) {
					Command sa{};
					sa.type = static_cast<uint32_t>(CommandType::SetActive);
					sa.value = p * 1000 + i;
					// simple flow control, as a polite client would do: wait while the queue is full
					while (static_cast<uint32_t>(cl.block->writeIndex) - static_cast<uint32_t>(cl.block->readIndex) >= kCommandSlots - 8)
						SwitchToThread();
					cl.send(sa);
				}
			});
		int received = 0;
		int nextPer[4] = {0, 0, 0, 0};
		bool ordered = true;
		const ULONGLONG start = GetTickCount64();
		while (received < 800 && GetTickCount64() - start < 20000) {
			while (server.poll(c)) {
				const int v = static_cast<int>(c.value);
				const int p = v / 1000;
				ordered = ordered && p >= 0 && p < 4 && v % 1000 == nextPer[p];
				if (p >= 0 && p < 4) ++nextPer[p];
				++received;
			}
			server.publish(patternStatus(static_cast<uint32_t>(received)));
		}
		for (auto& th : producers) th.join();
		CHECK(received == 800);
		CHECK(ordered);
	}

	// --- a mapping left behind by an earlier instance is reused and reinitialised
	{
		client.send(actionCommand(Action::ToggleActive)); // still pending when the "old driver" goes away
		server.close();
		CHECK(!server.poll(c));
		CHECK(b->magic == kProtocolMagic); // the client's view keeps the mapping alive

		ControlServer second;
		CHECK(second.open(&error));
		CHECK(b->magic == kProtocolMagic && b->size == sizeof(ControlBlock) && b->driverPid == GetCurrentProcessId());
		CHECK(b->writeIndex == 0 && b->readIndex == 0);
		CHECK((b->statusSeq & 1) == 0);
		CHECK(!second.poll(c)); // stale command is gone
		Status s;
		CHECK(client.readStatus(s) && s.statusCounter == 0 && s.flags == 0);
		client.send(actionCommand(Action::Calibrate)); // the old client keeps working
		CHECK(second.poll(c) && c.action == static_cast<uint32_t>(Action::Calibrate));
		second.publish(patternStatus(3));
		CHECK(client.readStatus(s) && s.statusCounter == 1 && patternConsistent(s));

		CHECK(second.open(&error)); // open() twice on the same object
		client.send(actionCommand(Action::SaveConfig));
		CHECK(second.poll(c) && c.action == static_cast<uint32_t>(Action::SaveConfig));

		// a mapping whose seqlock was left odd (driver died mid-write) is repaired
		second.close();
		InterlockedExchange(&b->statusSeq, 41);
		b->magic = 0xDEADBEEF;
		CHECK(second.open(&error));
		CHECK(b->magic == kProtocolMagic && (b->statusSeq & 1) == 0);
		CHECK(client.readStatus(s));
		second.close();
		second.close(); // idempotent
	}

	// --- once every handle is closed the objects are gone, and a fresh server starts clean
	{
		client.close();
		TestClient late;
		CHECK(!late.open());
		ControlServer fresh;
		CHECK(fresh.open());
		CHECK(late.open());
		if (late.block) CHECK(late.block->magic == kProtocolMagic && late.block->writeIndex == 0);
	}

	detail::setControlNamesForTest(nullptr, nullptr);
}

struct Group {
	const char* name;
	void (*fn)();
};
const Group kGroups[] = {
	{"config", testConfig}, {"hotkeys", testHotkeys}, {"sound", testSound}, {"recorder", testRecorder}, {"control", testControl},
};

} // namespace

int main(int argc, char** argv) {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	bool ranAny = false;
	for (const Group& g : kGroups) {
		bool wanted = argc < 2;
		for (int i = 1; i < argc; ++i) wanted = wanted || std::strcmp(argv[i], g.name) == 0;
		if (!wanted) continue;
		ranAny = true;
		const int before = g_failures, checksBefore = g_checks;
		std::printf("[%s]\n", g.name);
		g.fn();
		std::printf("[%s] %d checks, %d failed\n", g.name, g_checks - checksBefore, g_failures - before);
	}
	if (!ranAny) {
		std::printf("unknown test group\n");
		return 2;
	}
	std::printf("%s (%d checks, %d failures)\n", g_failures ? "FAILED" : "OK", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
