// ovrmc-ctl: command line client for the OpenVR-MotionCompensation driver.
#include "client_util.h"
#include "ovrmc_client.h"
#include "../shared/math.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <windows.h>

using namespace ovrmc;

namespace {

enum ExitCode { kOk = 0, kUsage = 1, kNotRunning = 2, kSendFailed = 3 };

void printUsage(FILE* out) {
	fputs(
	    "ovrmc-ctl - control the OpenVR-MotionCompensation driver\n"
	    "\n"
	    "usage:\n"
	    "  ovrmc-ctl status [--json] [--watch]   show the driver status\n"
	    "  ovrmc-ctl devices                     list the devices the driver has seen\n"
	    "  ovrmc-ctl activate | deactivate       switch motion compensation on / off\n"
	    "  ovrmc-ctl toggle                      toggle motion compensation\n"
	    "  ovrmc-ctl calibrate                   (re)set the reference pose\n"
	    "  ovrmc-ctl action <name> [--fast]      trigger any action (see 'actions')\n"
	    "  ovrmc-ctl actions                     list the action names\n"
	    "  ovrmc-ctl set <section.key> <value>   change a setting, e.g. set translation_filter.strength 0.7\n"
	    "  ovrmc-ctl reference <serial>          use the physical device <serial> as reference tracker\n"
	    "  ovrmc-ctl save | reload               save / reload the configuration file\n"
	    "\n"
	    "exit codes: 0 ok, 1 usage error, 2 driver not running, 3 command could not be queued\n",
	    out);
}

int usageError(const char* message) {
	fprintf(stderr, "ovrmc-ctl: %s\n\n", message);
	printUsage(stderr);
	return kUsage;
}

// ---------- status access ----------

// Connects and makes sure the driver is actually publishing (a mapping can outlive a hung driver).
bool connectLive(Client& client, Status& st) {
	std::string error;
	if (!client.connect(&error)) {
		fprintf(stderr, "ovrmc-ctl: %s\n", error.c_str());
		fputs("Start SteamVR with the OpenVR-MotionCompensation driver installed and enabled,\n"
		      "or a VR game (or the setup wizard) with the OXRMC AutoCal OpenXR layer installed.\n", stderr);
		return false;
	}
	if (!client.status(st)) {
		fputs("ovrmc-ctl: driver is not running (status unavailable)\n", stderr);
		return false;
	}
	const uint64_t first = st.statusCounter;
	const ULONGLONG deadline = GetTickCount64() + 1000;
	while (st.statusCounter == first) {
		if (GetTickCount64() > deadline) {
			fputs("ovrmc-ctl: driver is not responding (status has not been updated for 1 s)\n", stderr);
			return false;
		}
		Sleep(10);
		if (!client.status(st)) {
			fputs("ovrmc-ctl: driver is not running (it exited)\n", stderr);
			return false;
		}
	}
	return true;
}

std::string safeText(const char* text, size_t capacity) {
	return std::string(text, strnlen(text, capacity));
}

// ---------- JSON ----------

std::string jsonString(const std::string& s) {
	std::string out = "\"";
	for (const char ch : s) {
		const unsigned char c = static_cast<unsigned char>(ch);
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20) {
				char buf[8];
				snprintf(buf, sizeof(buf), "\\u%04x", c);
				out += buf;
			} else {
				out += ch;
			}
		}
	}
	return out + "\"";
}

std::string jsonNumber(double v) {
	if (!std::isfinite(v)) return "null";
	char buf[40];
	snprintf(buf, sizeof(buf), "%.9g", v);
	return buf;
}

std::string jsonPose(const PoseStatus& p) {
	const Euler e = toEuler(normalize(Quat{p.q[0], p.q[1], p.q[2], p.q[3]}));
	std::string s = "{\"position\":[" + jsonNumber(p.p[0]) + "," + jsonNumber(p.p[1]) + "," + jsonNumber(p.p[2]) + "],";
	s += "\"quaternion\":[" + jsonNumber(p.q[0]) + "," + jsonNumber(p.q[1]) + "," + jsonNumber(p.q[2]) + "," +
	     jsonNumber(p.q[3]) + "],";
	s += "\"euler_deg\":{\"pitch\":" + jsonNumber(e.pitch * kRadToDeg + 0.0) + ",\"yaw\":" + jsonNumber(e.yaw * kRadToDeg) +
	     ",\"roll\":" + jsonNumber(e.roll * kRadToDeg) + "}}";
	return s;
}

// One member per line unless `compact` (used for --watch so every sample is a single line).
void printStatusJson(const Status& st, bool compact) {
	const char* nl = compact ? "" : "\n";
	const char* in = compact ? "" : "  ";
	std::string s = "{";
	const auto member = [&](const char* name, const std::string& value, bool last = false) {
		s += nl;
		s += in;
		s += "\"" + std::string(name) + "\":" + value + (last ? "" : ",");
	};
	member("running", "true");
	member("flags", std::to_string(st.flags));
	for (const auto& f : kStatusFlagNames) member(f.name, (st.flags & f.bit) ? "true" : "false");
	member("tracker_type", jsonString(trackerTypeName(st.trackerType)));
	member("translation_strength", jsonNumber(st.translationStrength));
	member("rotation_strength", jsonNumber(st.rotationStrength));
	member("stabilizer_strength", jsonNumber(st.stabilizerStrength));
	member("offset_forward_cm", jsonNumber(st.offsetForward));
	member("offset_down_cm", jsonNumber(st.offsetDown));
	member("offset_right_cm", jsonNumber(st.offsetRight));
	member("offset_yaw_deg", jsonNumber(st.offsetYaw));
	member("reference", jsonPose(st.reference));
	member("tracker", jsonPose(st.tracker));
	member("delta", jsonPose(st.delta));
	member("pose_rate_hz", jsonNumber(st.poseRateHz));
	member("hook_micros_avg", jsonNumber(st.hookMicrosAvg));
	member("hook_micros_max", jsonNumber(st.hookMicrosMax));
	member("uptime_ms", std::to_string(st.uptimeMs));
	member("status_counter", std::to_string(st.statusCounter));
	member("message", jsonString(safeText(st.message, sizeof(st.message))));
	std::string devices = "[";
	bool first = true;
	for (uint32_t i = 0; i < kMaxDevices; ++i) {
		const DeviceStatus& dev = st.devices[i];
		if (!dev.present) continue;
		if (!first) devices += ",";
		first = false;
		devices += std::string(nl) + in + in + "{\"id\":" + std::to_string(i) + ",\"class\":" +
		           jsonString(deviceClassName(dev.deviceClass)) + ",\"role\":" +
		           jsonString(dev.role == 0 ? "none" : deviceRoleName(dev.role)) + ",\"serial\":" +
		           jsonString(safeText(dev.serial, sizeof(dev.serial))) + "}";
	}
	devices += first ? "]" : std::string(nl) + in + "]";
	member("devices", devices, true);
	s += nl;
	s += "}\n";
	fputs(s.c_str(), stdout);
	fflush(stdout);
}

// ---------- human readable ----------

const char* yesNo(uint32_t flags, uint32_t bit) { return (flags & bit) ? "yes" : "no"; }

void printPose(const char* name, const PoseStatus& p) {
	const Euler e = toEuler(normalize(Quat{p.q[0], p.q[1], p.q[2], p.q[3]}));
	printf("  %-10s pos %8.2f %8.2f %8.2f cm   pitch %7.2f  yaw %7.2f  roll %7.2f deg\n", name, p.p[0] * 100, p.p[1] * 100,
	       p.p[2] * 100, e.pitch * kRadToDeg + 0.0, e.yaw * kRadToDeg, e.roll * kRadToDeg);
}

void printStatusText(const Status& st) {
	const uint32_t f = st.flags;
	const uint64_t seconds = st.uptimeMs / 1000;
	printf("Driver            running, up %llu:%02llu:%02llu\n", static_cast<unsigned long long>(seconds / 3600),
	       static_cast<unsigned long long>(seconds / 60 % 60), static_cast<unsigned long long>(seconds % 60));
	printf("Enabled           %-5s Hooked           %s\n", yesNo(f, kStatusEnabled), yesNo(f, kStatusHooked));
	printf("Active            %-5s Calibrated       %s%s\n", yesNo(f, kStatusActive), yesNo(f, kStatusCalibrated),
	       (f & kStatusReferenceLocked) ? " (reference pose locked)" : "");
	printf("HMD seen          %-5s Tracker connected %s\n", yesNo(f, kStatusHmdSeen), yesNo(f, kStatusTrackerConnected));
	printf("Controllers       %-5s Recording        %s\n", yesNo(f, kStatusControllers), yesNo(f, kStatusRecording));
	if (f & kStatusAutoActivatePending) printf("Auto activation   pending\n");
	printf("Tracker type      %s\n", trackerTypeName(st.trackerType));
	printf("Translation filter %.3f   Rotation filter %.3f\n", st.translationStrength, st.rotationStrength);
	printf("Stabilizer        %s, strength %.3f   Pose modifier %s\n", (f & kStatusStabilizer) ? "on" : "off",
	       st.stabilizerStrength, (f & kStatusModifier) ? "on" : "off");
	printf("COR offset        forward %.1f cm, down %.1f cm, right %.1f cm, yaw %.1f deg\n", st.offsetForward,
	       st.offsetDown, st.offsetRight, st.offsetYaw);
	printf("Poses\n");
	printPose("tracker", st.tracker);
	printPose("reference", st.reference);
	printPose("delta", st.delta);
	printf("Pose rate         %.1f Hz\n", st.poseRateHz);
	printf("Hook time         avg %.2f us, max %.2f us\n", st.hookMicrosAvg, st.hookMicrosMax);
	const std::string message = safeText(st.message, sizeof(st.message));
	printf("Message           %s\n", message.empty() ? "-" : message.c_str());
	fflush(stdout);
}

void printDevices(const Status& st) {
	printf("%-3s %-17s %-12s %s\n", "id", "class", "role", "serial");
	int count = 0;
	for (uint32_t i = 0; i < kMaxDevices; ++i) {
		const DeviceStatus& dev = st.devices[i];
		if (!dev.present) continue;
		++count;
		printf("%-3u %-17s %-12s %s\n", i, deviceClassName(dev.deviceClass), deviceRoleName(dev.role),
		       safeText(dev.serial, sizeof(dev.serial)).c_str());
	}
	if (count == 0) printf("(no devices seen yet)\n");
}

// ---------- commands ----------

volatile LONG g_interrupted = 0;
BOOL WINAPI onConsoleCtrl(DWORD) {
	InterlockedExchange(&g_interrupted, 1);
	return TRUE;
}

int runStatus(const std::vector<std::string>& args) {
	bool json = false, watch = false;
	for (size_t i = 1; i < args.size(); ++i) {
		if (args[i] == "--json") json = true;
		else if (args[i] == "--watch") watch = true;
		else return usageError(("unknown option for status: " + args[i]).c_str());
	}
	Client client;
	Status st{};
	if (!connectLive(client, st)) {
		if (json) fputs("{\"running\":false}\n", stdout);
		return kNotRunning;
	}
	if (!watch) {
		if (json) printStatusJson(st, false);
		else printStatusText(st);
		return kOk;
	}
	SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
	while (!g_interrupted) {
		if (!client.status(st) || !client.driverAlive(2000)) {
			fputs("ovrmc-ctl: driver stopped\n", stderr);
			if (json) fputs("{\"running\":false}\n", stdout);
			return kNotRunning;
		}
		if (json) {
			printStatusJson(st, true);
		} else {
			printStatusText(st);
			printf("\n");
		}
		for (int i = 0; i < 10 && !g_interrupted; ++i) Sleep(50);
	}
	return kOk;
}

// Sends via `sendFn`, then waits briefly for the driver to react and prints its message.
template <typename SendFn>
int sendAndReport(Client& client, const Status& before, const char* what, SendFn sendFn) {
	if (!sendFn()) {
		fprintf(stderr, "ovrmc-ctl: could not queue '%s' (command queue full or busy); try again\n", what);
		return kSendFailed;
	}
	const std::string oldMessage = safeText(before.message, sizeof(before.message));
	Status st = before;
	const ULONGLONG deadline = GetTickCount64() + 500;
	bool changed = false;
	while (GetTickCount64() < deadline) {
		Sleep(10);
		if (!client.status(st)) break;
		if (safeText(st.message, sizeof(st.message)) != oldMessage) {
			changed = true;
			break;
		}
		if (st.statusCounter >= before.statusCounter + 4) break; // driver had several cycles to react
	}
	if (changed) printf("%s: %s\n", what, safeText(st.message, sizeof(st.message)).c_str());
	else printf("%s: sent\n", what);
	return kOk;
}

int run(const std::vector<std::string>& args) {
	if (args.empty()) return usageError("missing command");
	const std::string& cmd = args[0];
	const size_t n = args.size();

	if (cmd == "help" || cmd == "--help" || cmd == "-h" || cmd == "/?") {
		printUsage(stdout);
		return kOk;
	}
	if (cmd == "actions") {
		if (n != 1) return usageError("'actions' takes no arguments");
		for (uint32_t i = 1; i < static_cast<uint32_t>(Action::Count); ++i)
			if (const char* name = actionName(static_cast<Action>(i))) printf("%s\n", name);
		return kOk;
	}
	if (cmd == "status") return runStatus(args);

	// Validate arguments before touching the driver so usage errors never depend on its state.
	Action action = Action::None;
	bool fast = false;
	if (cmd == "devices" || cmd == "activate" || cmd == "deactivate" || cmd == "toggle" || cmd == "calibrate" ||
	    cmd == "save" || cmd == "reload") {
		if (n != 1) return usageError(("'" + cmd + "' takes no arguments").c_str());
		if (cmd == "toggle") action = Action::ToggleActive;
		else if (cmd == "calibrate") action = Action::Calibrate;
		else if (cmd == "save") action = Action::SaveConfig;
		else if (cmd == "reload") action = Action::ReloadConfig;
	} else if (cmd == "action") {
		std::string name;
		for (size_t i = 1; i < n; ++i) {
			if (args[i] == "--fast") fast = true;
			else if (name.empty()) name = args[i];
			else return usageError("usage: ovrmc-ctl action <name> [--fast]");
		}
		if (name.empty()) return usageError("usage: ovrmc-ctl action <name> [--fast]");
		action = actionFromName(name.c_str());
		if (action == Action::None)
			return usageError(("unknown action '" + name + "' (run 'ovrmc-ctl actions' for the list)").c_str());
	} else if (cmd == "set") {
		if (n != 3) return usageError("usage: ovrmc-ctl set <section.key> <value>");
		const size_t dot = args[1].find('.');
		if (dot == std::string::npos || dot == 0 || dot + 1 == args[1].size() || args[1].find('=') != std::string::npos)
			return usageError("the key must have the form section.key, e.g. translation_filter.strength");
		if (args[1].size() + 1 + args[2].size() >= sizeof(Command{}.text)) return usageError("key and value are too long");
	} else if (cmd == "reference") {
		if (n != 2) return usageError("usage: ovrmc-ctl reference <serial>");
		if (sizeof("tracker.serial=") + args[1].size() > sizeof(Command{}.text)) return usageError("serial is too long");
	} else {
		return usageError(("unknown command '" + cmd + "'").c_str());
	}

	Client client;
	Status st{};
	if (!connectLive(client, st)) return kNotRunning;

	if (cmd == "devices") {
		printDevices(st);
		return kOk;
	}
	if (cmd == "activate" || cmd == "deactivate") {
		const bool on = cmd == "activate";
		return sendAndReport(client, st, cmd.c_str(), [&] { return client.setActive(on); });
	}
	if (cmd == "set") {
		const std::string what = args[1] + "=" + args[2];
		return sendAndReport(client, st, what.c_str(), [&] { return client.setValue(args[1], args[2]); });
	}
	if (cmd == "reference") {
		const std::string what = "tracker.type=physical, tracker.serial=" + args[1];
		return sendAndReport(client, st, what.c_str(), [&] {
			return client.setValue("tracker.type", "physical") && client.setValue("tracker.serial", args[1]);
		});
	}
	const char* name = actionName(action);
	const std::string what = std::string(name ? name : cmd.c_str()) + (fast ? " (fast)" : "");
	return sendAndReport(client, st, what.c_str(), [&] { return client.sendAction(action, fast); });
}

} // namespace

int main(int argc, char** argv) {
	std::vector<std::string> args;
	for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
	return run(args);
}
