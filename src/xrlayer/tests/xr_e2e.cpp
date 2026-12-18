// End-to-end test of the whole OpenXR path without a headset:
//
//   ovrmc-wizard --openxr --auto            (an OpenXR application: the setup wizard itself)
//        |  the real OpenXR loader
//   XR_APILAYER_NOVENDOR_oxrmc_autocal      (the layer under test, loaded as an explicit layer)
//        |
//   oxrmc_null_runtime                      (tests/null_runtime.cpp: headset on a simulated rig + telemetry)
//
// The wizard clicks through by itself: source, recording, solve, apply, verification. Checked: its
// result line, the pivot it found against the simulated rig's, what the runtime saw (frames, layers,
// the panel picture), and the layer's log.
//
// Exit codes: 0 ok, 1 a check failed, 77 skipped (an OVRMC backend or every telemetry mapping is in use).
#include <windows.h>
#include <sddl.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "../../client/ovrmc_client.h"
#include "../../core/virtual_tracker.h"

using namespace ovrmc;

namespace {

int g_failures = 0, g_passes = 0;
void check(bool ok, const char* fmt, ...) {
	char text[768];
	va_list args;
	va_start(args, fmt);
	vsnprintf(text, sizeof(text), fmt, args);
	va_end(args);
	std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", text);
	std::fflush(stdout);
	if (ok) ++g_passes;
	else ++g_failures;
}

std::string readFile(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary);
	std::stringstream s;
	s << in.rdbuf();
	return s.str();
}

// Other implicit API layers installed on this machine (OpenXR Toolkit, ...) have no business in the
// test: every implicit layer names an environment variable that switches it off.
void disableInstalledLayers() {
	for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
		HKEY key;
		if (RegOpenKeyExW(root, L"SOFTWARE\\Khronos\\OpenXR\\1\\ApiLayers\\Implicit", 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
		for (DWORD i = 0;; ++i) {
			wchar_t name[1024];
			DWORD size = static_cast<DWORD>(std::size(name));
			if (RegEnumValueW(key, i, name, &size, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
			const std::string json = readFile(name);
			const size_t at = json.find("\"disable_environment\"");
			if (at == std::string::npos) continue;
			const size_t open = json.find('"', json.find(':', at) + 1);
			const size_t close = open == std::string::npos ? open : json.find('"', open + 1);
			if (close == std::string::npos) continue;
			const std::string variable = json.substr(open + 1, close - open - 1);
			SetEnvironmentVariableA(variable.c_str(), "1");
			std::printf("       switched off for this test: %ls (%s)\n", name, variable.c_str());
		}
		RegCloseKey(key);
	}
}

bool isElevated() {
	HANDLE token = nullptr;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
	TOKEN_ELEVATION elevation{};
	DWORD size = 0;
	const bool ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) != 0;
	CloseHandle(token);
	return ok && elevation.TokenIsElevated != 0;
}

// The OpenXR loader ignores XR_RUNTIME_JSON and XR_API_LAYER_PATH in a process above medium integrity (and
// would go to the real runtime). From an elevated test run - or on a machine with UAC switched off, where
// everything is elevated - the wizard is therefore started with a copy of this process's token lowered to
// medium integrity. It inherits this process's environment.
bool startProcess(std::wstring commandLine, PROCESS_INFORMATION& process) {
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	if (!isElevated()) return CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != 0;
	bool started = false;
	HANDLE own = nullptr, token = nullptr;
	PSID medium = nullptr;
	if (OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ADJUST_DEFAULT | TOKEN_ASSIGN_PRIMARY, &own) &&
	    DuplicateTokenEx(own, 0, nullptr, SecurityImpersonation, TokenPrimary, &token) &&
	    ConvertStringSidToSidW(L"S-1-16-8192", &medium)) {
		TOKEN_MANDATORY_LABEL label{};
		label.Label.Attributes = SE_GROUP_INTEGRITY;
		label.Label.Sid = medium;
		if (SetTokenInformation(token, TokenIntegrityLevel, &label, sizeof(label) + GetLengthSid(medium)))
			started = CreateProcessAsUserW(token, nullptr, commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != 0;
	}
	const DWORD error = GetLastError();
	if (medium) LocalFree(medium);
	if (token) CloseHandle(token);
	if (own) CloseHandle(own);
	SetLastError(error);
	return started;
}
std::map<std::string, std::string> parseReport(const std::string& line) {
	std::map<std::string, std::string> out;
	size_t i = 0;
	while (i < line.size()) {
		while (i < line.size() && line[i] == ' ') ++i;
		const size_t eq = line.find('=', i);
		if (eq == std::string::npos) break;
		const size_t space = line.find(' ', i);
		if (space != std::string::npos && space < eq) { // a word without '=' (the WIZARD_RESULT tag)
			i = space + 1;
			continue;
		}
		const std::string key = line.substr(i, eq - i);
		size_t end;
		std::string value;
		if (eq + 1 < line.size() && line[eq + 1] == '"') {
			end = line.find('"', eq + 2);
			if (end == std::string::npos) end = line.size();
			value = line.substr(eq + 2, end - eq - 2);
			++end;
		} else {
			end = line.find(' ', eq);
			if (end == std::string::npos) end = line.size();
			value = line.substr(eq + 1, end - eq - 1);
		}
		out[key] = value;
		i = end;
	}
	return out;
}

} // namespace

int main() {
	setvbuf(stdout, nullptr, _IONBF, 0);
	{
		Client probe;
		if (probe.connect(nullptr) && probe.driverAlive(1500)) {
			std::printf("SKIP: an OVRMC backend is running (SteamVR with the driver, or a game with the layer)\n");
			return 77;
		}
	}
	// A telemetry source no real motion software is publishing right now.
	struct Candidate {
		TrackerType type;
		const char* name;
	};
	const Candidate candidates[] = {{TrackerType::Srs, "srs"}, {TrackerType::FlyPt, "flypt"}};
	const char* source = nullptr;
	for (const Candidate& c : candidates) {
		const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, VirtualTracker::mappingName(c.type));
		if (mapping) CloseHandle(mapping);
		else if (!source) source = c.name;
	}
	if (!source) {
		std::printf("SKIP: every telemetry mapping exists already (motion software is running)\n");
		return 77;
	}

	wchar_t temp[MAX_PATH];
	GetTempPathW(MAX_PATH, temp);
	const std::filesystem::path work = std::filesystem::path(temp) / (L"oxrmc_e2e_" + std::to_wstring(GetCurrentProcessId()));
	std::error_code ec;
	std::filesystem::remove_all(work, ec);
	std::filesystem::create_directories(work, ec);
	const std::filesystem::path report = work / L"report.txt", stats = work / L"stats.txt", dump = work / L"panel.bmp";

	disableInstalledLayers();
	SetEnvironmentVariableW(L"OVRMC_CONFIG_DIR", work.c_str());
	SetEnvironmentVariableA("XR_RUNTIME_JSON", OXRMC_NULL_RUNTIME_JSON);
	SetEnvironmentVariableA("XR_API_LAYER_PATH", OXRMC_LAYER_DIR);
	SetEnvironmentVariableA("XR_ENABLE_API_LAYERS", OXRMC_LAYER_NAME);
	SetEnvironmentVariableA("OXRMC_NULLRT_SOURCE", source);
	SetEnvironmentVariableW(L"OXRMC_NULLRT_STATS", stats.c_str());
	SetEnvironmentVariableW(L"OXRMC_NULLRT_DUMP", dump.c_str());

	std::wstring commandLine = L"\"" + std::filesystem::path(OVRMC_WIZARD_EXE).wstring() + L"\" --openxr --auto --hidden --motion external --verify-seconds 6 --source ";
	commandLine += std::wstring(source, source + std::strlen(source));
	commandLine += L" --report \"" + report.wstring() + L"\"";
	std::printf("       starting: %ls\n", commandLine.c_str());
	PROCESS_INFORMATION process{};
	if (!startProcess(commandLine, process)) {
		if (isElevated()) {
			std::printf("SKIP: this test run is elevated and the wizard could not be started at medium integrity (error %lu); "
			            "the OpenXR loader ignores the test runtime in elevated processes\n", GetLastError());
			return 77;
		}
		check(false, "the wizard starts (error %lu)", GetLastError());
		return 1;
	}
	if (isElevated()) std::printf("       (elevated test run: the wizard was started at medium integrity)\n");
	const DWORD waited = WaitForSingleObject(process.hProcess, 200'000);
	DWORD exitCode = 999;
	if (waited != WAIT_OBJECT_0) {
		TerminateProcess(process.hProcess, 998);
		check(false, "the wizard finishes within 200 s");
	} else {
		GetExitCodeProcess(process.hProcess, &exitCode);
	}
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	check(exitCode == 0, "wizard exit code is 0 (%lu)", exitCode);

	// ---- what the wizard says
	const std::string reportText = readFile(report);
	std::printf("       %s\n", reportText.substr(0, reportText.find('\n')).c_str());
	auto r = parseReport(reportText.substr(0, reportText.find('\n')));
	const auto number = [&r](const char* key) { return r.count(key) ? std::atof(r[key].c_str()) : NAN; };
	check(r["ok"] == "1" && r["solved"] == "1" && r["verified"] == "1", "the wizard ran to the end: ok=%s solved=%s verified=%s error=\"%s\"",
	      r["ok"].c_str(), r["solved"].c_str(), r["verified"].c_str(), r["error"].c_str());
	check(r["source"] == source, "source: %s", r["source"].c_str());
	check(number("rmsBeforeMm") > 10 && number("rmsAfterMm") < 2, "recording: %.1f mm of head movement, %.2f mm left by the solution",
	      number("rmsBeforeMm"), number("rmsAfterMm"));
	check(number("verifyRmsMm") < 2.0, "verification with compensation on: %.2f mm RMS, %.2f mm max", number("verifyRmsMm"), number("verifyMaxMm"));
	{
		// The simulated rig's pivot (null_runtime.cpp: kCor) in the tracking space.
		double x = 0, y = 0, z = 0;
		sscanf_s(r["corWorld"].c_str(), "%lf,%lf,%lf", &x, &y, &z);
		const double off = std::sqrt((x - 0.20) * (x - 0.20) + (y - 0.35) * (y - 0.35) + (z + 0.10) * (z + 0.10));
		check(off < 0.015, "the pivot was found: (%.3f, %.3f, %.3f) m, %.1f mm from the simulated rig's", x, y, z, off * 1000);
	}

	// ---- what the runtime saw
	const std::string statsText = readFile(stats);
	int frames = 0, maxLayers = 0, uploads = 0;
	sscanf_s(statsText.c_str(), "frames=%d maxLayers=%d uploads=%d", &frames, &maxLayers, &uploads);
	check(frames > 300, "the wizard ran a frame loop through the loader (%d frames)", frames);
	check(maxLayers >= 1 && uploads >= 2, "it submitted its panel as a quad layer (up to %d layers, %d texture uploads)", maxLayers, uploads);
	{
		const std::string bmp = readFile(dump);
		bool varied = false;
		if (bmp.size() > 54 + 1200 * 800 * 4 - 1) {
			const unsigned char* pixels = reinterpret_cast<const unsigned char*>(bmp.data()) + 54;
			for (size_t i = 4; i < 1200 * 800 * 4 && !varied; i += 4)
				if (pixels[i] != pixels[0] || pixels[i + 1] != pixels[1] || pixels[i + 2] != pixels[2]) varied = true;
		}
		check(varied, "the panel texture holds the wizard's picture (%zu bytes dumped)", bmp.size());
	}

	// ---- the layer
	const std::string log = readFile(work / L"layer.log");
	check(log.find("OXRMC AutoCal layer") != std::string::npos && log.find("ovrmc-wizard.exe") != std::string::npos,
	      "the loader loaded the layer into the wizard (layer.log)");
	check(log.find("runtime \"OXRMC null runtime\"") != std::string::npos && log.find("time conversion exact") != std::string::npos,
	      "the layer sees the runtime and its time conversion");
	check(log.find("passive") == std::string::npos && log.find("[E]") == std::string::npos && log.find("ERROR") == std::string::npos,
	      "no errors in the layer's log");
	{
		// one line per calibration attempt, with the figures needed to judge it from a user's log
		const size_t at = log.find("Automatic calibration attempt 1 (measured with the headset): solved |");
		const std::string line = at == std::string::npos ? "" : log.substr(at, log.find('\n', at) - at);
		check(line.find("explained") != std::string::npos && line.find("samples in") != std::string::npos,
		      "layer.log has one line about the calibration attempt: \"%s\"", line.c_str());
	}
	// The simulated rig moves the instant it is reported (solved latency about 0): there is no reaction time to hide
	// the default filter's delay in, so the wizard must have switched its default filter off again.
	check(r["attempts"] == "1" && r["failedAttempts"] == "0" && r["filter"] == "0",
	      "one attempt, none rejected, and the default vibration filter switched off for a rig without reaction time "
	      "(attempts=%s failedAttempts=%s filter=%s)", r["attempts"].c_str(), r["failedAttempts"].c_str(), r["filter"].c_str());
	const std::string ini = readFile(work / L"OXRMC-AutoCal.ini");
	check(ini.find("[input_stabilizer]") != std::string::npos &&
	      (ini.find("enabled = 0", ini.find("[input_stabilizer]")) != std::string::npos || ini.find("enabled=0", ini.find("[input_stabilizer]")) != std::string::npos),
	      "the ini records the vibration filter as off");
	check(ini.find("wizard_completed = 1") != std::string::npos || ini.find("wizard_completed=1") != std::string::npos,
	      "the ini records the completed setup");

	if (g_failures) {
		std::printf("---- layer.log ----\n%s\n", log.c_str());
	} else {
		std::filesystem::remove_all(work, ec);
	}
	std::printf("%d passed, %d failed\n", g_passes, g_failures);
	return g_failures ? 1 : 0;
}
