// ovrmc_rig_sim: plays SteamVR + motion rig + motion software so that the whole setup-wizard flow
// can be exercised with no hardware.
//
//  - fake vrserver: loads the real driver DLL, serves it a fake IVRDriverContext and submits HMD
//    (and optionally tracker) poses at 1 kHz through the hooked host interface (technique of
//    src/driver/tests/host_harness.cpp)
//  - rig: true pivot, heading, per-axis gain/sign, actuator delay + lag, seated person with a
//    small head wobble (rig_model.h)
//  - motion software: publishes the rig telemetry to a memory-mapped file and either runs a
//    built-in roll/pitch test (--self-test-motion) or listens for the wizard's DiRT / SRS game
//    telemetry on a UDP port and maps it to rig motion through a "profile" (--udp-port)
//
// It refuses to start while vrserver.exe is running or the driver's control channel exists.
//
//   ovrmc_rig_sim [--type srs|flypt|yaw] [--self-test-motion] [--udp-port N] [--invert-roll]
//                 [--tracker] [--launch-wizard] [--duration S] [--driver <dll>]
//   ovrmc_rig_sim --e2e [--wizard <exe>] [--filters off]     all end-to-end scenarios (ctest: ovrmc_wizard_e2e)
//   ovrmc_rig_sim --scenario external|sender|yaw|physical|seatbase|probe   one scenario
//       yaw:      the built-in sender on a rig that also has a yaw axis (reported 10 % too small)
//   --vibration-filter off|<strength>   scenarios: the wizard's default is on at 0.5; "off" switches it off, a
//                                       strength starts the driver with the filter already on at that strength
//       seatbase: SimHub-style telemetry referenced to a point away from the physical pivot (coupled translations)
//       probe:    a controller resting on the rig does the measuring instead of the headset
//
// Exit codes: 0 ok, 1 a check failed, 77 refused to start (SteamVR running / names in use).
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#include <openvr_driver.h>

#include "../../client/ovrmc_client.h"
#include "../rig_model.h"
#include "../udp_listener.h"

#ifndef OVRMC_DRIVER_DLL
#error "OVRMC_DRIVER_DLL must be defined to the path of the driver DLL"
#endif
#ifndef OVRMC_WIZARD_EXE
#define OVRMC_WIZARD_EXE ""
#endif

using namespace ovrmc;
using namespace ovrmc::wizard;

namespace {

constexpr int kRefused = 77;
constexpr uint16_t kE2ePort = 47831; // private port: 20777 / 33001 may belong to real motion software

// ------------------------------------------------------------------ reporting

int g_failures = 0, g_passes = 0;

void check(bool ok, const char* format, ...) {
	char text[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", text);
	(ok ? g_passes : g_failures)++;
}

void info(const char* format, ...) {
	char text[2048];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	std::printf("       %s\n", text);
}

double g_secondsPerTick = 0;
double nowSec() {
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return static_cast<double>(t.QuadPart) * g_secondsPerTick;
}

bool processRunning(const wchar_t* exeName) {
	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE) return false;
	PROCESSENTRY32W entry{};
	entry.dwSize = sizeof(entry);
	bool found = false;
	if (Process32FirstW(snapshot, &entry)) {
		do {
			if (_wcsicmp(entry.szExeFile, exeName) == 0) found = true;
		} while (!found && Process32NextW(snapshot, &entry));
	}
	CloseHandle(snapshot);
	return found;
}

// ------------------------------------------------------------------ fake vrserver

constexpr vr::PropertyContainerHandle_t kContainerBase = 0xD00000000ull;
constexpr char kHmdSerial[] = "SIM-HMD";
constexpr char kTrackerSerial[] = "SIM-TRACKER";
constexpr char kControllerSerial[] = "SIM-CTRL"; // rests rigidly on the rig: candidate calibration probe
bool g_haveTracker = false;

struct Capture {
	bool got = false;
	vr::DriverPose_t pose;
};
thread_local Capture t_capture;

class FakeHost : public vr::IVRServerDriverHost {
public:
	bool TrackedDeviceAdded(const char*, vr::ETrackedDeviceClass, vr::ITrackedDeviceServerDriver*) override { return false; }
	__declspec(noinline) void TrackedDevicePoseUpdated(uint32_t, const vr::DriverPose_t& newPose, uint32_t) override {
		t_capture.got = true;
		std::memcpy(&t_capture.pose, &newPose, sizeof(vr::DriverPose_t));
	}
	void VsyncEvent(double) override {}
	void VendorSpecificEvent(uint32_t, vr::EVREventType, const vr::VREvent_Data_t&, double) override {}
	bool IsExiting() override { return false; }
	bool PollNextEvent(vr::VREvent_t*, uint32_t) override { return false; }
	void GetRawTrackedDevicePoses(float, vr::TrackedDevicePose_t* poses, uint32_t count) override {
		if (poses) std::memset(poses, 0, sizeof(vr::TrackedDevicePose_t) * count);
	}
	void RequestRestart(const char*, const char*, const char*, const char*) override {}
	uint32_t GetFrameTimings(vr::Compositor_FrameTiming*, uint32_t) override { return 0; }
	void SetDisplayEyeToHead(uint32_t, const vr::HmdMatrix34_t&, const vr::HmdMatrix34_t&) override {}
	void SetDisplayProjectionRaw(uint32_t, const vr::HmdRect2_t&, const vr::HmdRect2_t&) override {}
	void SetRecommendedRenderTargetSize(uint32_t, uint32_t, uint32_t) override {}
};

class FakeProperties : public vr::IVRProperties {
public:
	vr::ETrackedPropertyError ReadPropertyBatch(vr::PropertyContainerHandle_t container, vr::PropertyRead_t* batch, uint32_t count) override {
		int32_t deviceClass = 0;
		const char* serial = nullptr;
		const bool validContainer = container >= kContainerBase && container < kContainerBase + vr::k_unMaxTrackedDeviceCount;
		if (validContainer) {
			const uint32_t id = static_cast<uint32_t>(container - kContainerBase);
			if (id == 0) {
				deviceClass = vr::TrackedDeviceClass_HMD;
				serial = kHmdSerial;
			} else if (id == 1 && g_haveTracker) {
				deviceClass = vr::TrackedDeviceClass_GenericTracker;
				serial = kTrackerSerial;
			} else if (id == 2) {
				deviceClass = vr::TrackedDeviceClass_Controller;
				serial = kControllerSerial;
			}
		}
		vr::ETrackedPropertyError first = vr::TrackedProp_Success;
		for (uint32_t i = 0; i < count; ++i) {
			vr::PropertyRead_t& e = batch[i];
			e.unTag = vr::k_unInvalidPropertyTag;
			e.unRequiredBufferSize = 0;
			if (!validContainer) {
				e.eError = vr::TrackedProp_InvalidContainer;
			} else if (!serial) {
				e.eError = vr::TrackedProp_UnknownProperty;
			} else if (e.prop == vr::Prop_DeviceClass_Int32) {
				e.unTag = vr::k_unInt32PropertyTag;
				e.unRequiredBufferSize = sizeof(int32_t);
				if (!e.pvBuffer || e.unBufferSize < sizeof(int32_t)) {
					e.eError = vr::TrackedProp_BufferTooSmall;
				} else {
					std::memcpy(e.pvBuffer, &deviceClass, sizeof(int32_t));
					e.eError = vr::TrackedProp_Success;
				}
			} else if (e.prop == vr::Prop_SerialNumber_String) {
				const uint32_t needed = static_cast<uint32_t>(std::strlen(serial)) + 1;
				e.unTag = vr::k_unStringPropertyTag;
				e.unRequiredBufferSize = needed;
				if (!e.pvBuffer || e.unBufferSize < needed) {
					e.eError = vr::TrackedProp_BufferTooSmall;
				} else {
					std::memcpy(e.pvBuffer, serial, needed);
					e.eError = vr::TrackedProp_Success;
				}
			} else {
				e.eError = vr::TrackedProp_UnknownProperty;
			}
			if (first == vr::TrackedProp_Success) first = e.eError;
		}
		return first;
	}
	vr::ETrackedPropertyError WritePropertyBatch(vr::PropertyContainerHandle_t, vr::PropertyWrite_t* batch, uint32_t count) override {
		for (uint32_t i = 0; i < count; ++i) batch[i].eError = vr::TrackedProp_PermissionDenied;
		return vr::TrackedProp_PermissionDenied;
	}
	const char* GetPropErrorNameFromEnum(vr::ETrackedPropertyError) override { return "FakePropError"; }
	vr::PropertyContainerHandle_t TrackedDeviceToPropertyContainer(vr::TrackedDeviceIndex_t device) override {
		if (device >= vr::k_unMaxTrackedDeviceCount) return vr::k_ulInvalidPropertyContainer;
		return kContainerBase + device;
	}
};

class FakeSettings : public vr::IVRSettings {
public:
	const char* GetSettingsErrorNameFromEnum(vr::EVRSettingsError) override { return "FakeSettingsError"; }
	void SetBool(const char*, const char*, bool, vr::EVRSettingsError* e) override { fail(e); }
	void SetInt32(const char*, const char*, int32_t, vr::EVRSettingsError* e) override { fail(e); }
	void SetFloat(const char*, const char*, float, vr::EVRSettingsError* e) override { fail(e); }
	void SetString(const char*, const char*, const char*, vr::EVRSettingsError* e) override { fail(e); }
	bool GetBool(const char*, const char*, vr::EVRSettingsError* e) override { fail(e); return false; }
	int32_t GetInt32(const char*, const char*, vr::EVRSettingsError* e) override { fail(e); return 0; }
	float GetFloat(const char*, const char*, vr::EVRSettingsError* e) override { fail(e); return 0; }
	void GetString(const char*, const char*, char* value, uint32_t len, vr::EVRSettingsError* e) override {
		if (value && len) value[0] = 0;
		fail(e);
	}
	void RemoveSection(const char*, vr::EVRSettingsError* e) override { fail(e); }
	void RemoveKeyInSection(const char*, const char*, vr::EVRSettingsError* e) override { fail(e); }

private:
	static void fail(vr::EVRSettingsError* e) {
		if (e) *e = vr::VRSettingsError_UnsetSettingHasNoDefault;
	}
};

class FakeDriverLog : public vr::IVRDriverLog {
public:
	void Log(const char* message) override { std::printf("       [vrserver log] %s", message ? message : "(null)\n"); }
};

class FakeDriverManager : public vr::IVRDriverManager {
public:
	uint32_t GetDriverCount() const override { return 0; }
	uint32_t GetDriverName(vr::DriverId_t, char* value, uint32_t size) override {
		if (value && size) value[0] = 0;
		return 0;
	}
	vr::DriverHandle_t GetDriverHandle(const char*) override { return vr::k_ulInvalidDriverHandle; }
	bool IsEnabled(vr::DriverId_t) const override { return false; }
};

class FakeResources : public vr::IVRResources {
public:
	uint32_t LoadSharedResource(const char*, char*, uint32_t) override { return 0; }
	uint32_t GetResourceFullPath(const char*, const char*, char* path, uint32_t len) override {
		if (path && len) path[0] = 0;
		return 0;
	}
};

FakeHost g_host;
FakeProperties g_properties;
FakeSettings g_settings;
FakeDriverLog g_driverLog;
FakeDriverManager g_driverManager;
FakeResources g_resources;

class FakeContext : public vr::IVRDriverContext {
public:
	__declspec(noinline) void* GetGenericInterface(const char* version, vr::EVRInitError* error) override {
		void* result = nullptr;
		if (version) {
			if (std::strcmp(version, "IVRServerDriverHost_006") == 0) result = static_cast<vr::IVRServerDriverHost*>(&g_host);
			else if (std::strcmp(version, vr::IVRProperties_Version) == 0) result = static_cast<vr::IVRProperties*>(&g_properties);
			else if (std::strcmp(version, vr::IVRSettings_Version) == 0) result = static_cast<vr::IVRSettings*>(&g_settings);
			else if (std::strcmp(version, vr::IVRDriverLog_Version) == 0) result = static_cast<vr::IVRDriverLog*>(&g_driverLog);
			else if (std::strcmp(version, vr::IVRDriverManager_Version) == 0) result = static_cast<vr::IVRDriverManager*>(&g_driverManager);
			else if (std::strcmp(version, vr::IVRResources_Version) == 0) result = static_cast<vr::IVRResources*>(&g_resources);
		}
		if (error) *error = result ? vr::VRInitError_None : vr::VRInitError_Init_InterfaceNotFound;
		return result;
	}
	vr::DriverHandle_t GetDriverHandle() override { return 0x7700000001ull; }
};

FakeContext g_context;
// Laundered through a volatile pointer so that every submission is a genuine virtual call (the driver patches the vtable target).
vr::IVRDriverContext* volatile g_contextPtr = &g_context;

vr::IVRServerDriverHost* acquireHost() {
	vr::IVRDriverContext* context = g_contextPtr;
	vr::EVRInitError error = vr::VRInitError_None;
	return static_cast<vr::IVRServerDriverHost*>(context->GetGenericInterface(vr::IVRServerDriverHost_Version, &error));
}

// The DriverPose_t a (lighthouse-like) driver with the given world-from-driver transform would submit. No velocities.
vr::DriverPose_t toDriverPose(const Pose& world, const Pose& worldFromDriver) {
	vr::DriverPose_t pose;
	std::memset(&pose, 0, sizeof(pose));
	const Quat inv = conj(worldFromDriver.q);
	const Vec3 p = rotate(inv, world.p - worldFromDriver.p);
	const Quat q = inv * world.q;
	pose.qWorldFromDriverRotation = {worldFromDriver.q.w, worldFromDriver.q.x, worldFromDriver.q.y, worldFromDriver.q.z};
	pose.vecWorldFromDriverTranslation[0] = worldFromDriver.p.x;
	pose.vecWorldFromDriverTranslation[1] = worldFromDriver.p.y;
	pose.vecWorldFromDriverTranslation[2] = worldFromDriver.p.z;
	pose.qDriverFromHeadRotation = {1, 0, 0, 0};
	pose.vecPosition[0] = p.x;
	pose.vecPosition[1] = p.y;
	pose.vecPosition[2] = p.z;
	pose.qRotation = {q.w, q.x, q.y, q.z};
	pose.result = vr::TrackingResult_Running_OK;
	pose.poseIsValid = true;
	pose.deviceIsConnected = true;
	return pose;
}

Pose worldOf(const vr::DriverPose_t& pose) {
	const Quat wfd = normalize(Quat{pose.qWorldFromDriverRotation.w, pose.qWorldFromDriverRotation.x, pose.qWorldFromDriverRotation.y,
	                                pose.qWorldFromDriverRotation.z});
	Pose world;
	world.p = Vec3{pose.vecWorldFromDriverTranslation[0], pose.vecWorldFromDriverTranslation[1], pose.vecWorldFromDriverTranslation[2]} +
	          rotate(wfd, {pose.vecPosition[0], pose.vecPosition[1], pose.vecPosition[2]});
	world.q = normalize(wfd * Quat{pose.qRotation.w, pose.qRotation.x, pose.qRotation.y, pose.qRotation.z});
	return world;
}

// ------------------------------------------------------------------ world thread

struct RunningStats { // spread of a stream of poses: RMS distance from the mean position, and from the first sample
	uint64_t n = 0;
	Vec3 sum, first;
	Quat firstQ;
	double sum2 = 0, sumFirst2 = 0, maxFirst = 0, sumRot2 = 0;
	void add(const Pose& pose) {
		if (n == 0) {
			first = pose.p;
			firstQ = pose.q;
		}
		++n;
		sum += pose.p;
		sum2 += dot(pose.p, pose.p);
		const double d = length(pose.p - first);
		sumFirst2 += d * d;
		if (d > maxFirst) maxFirst = d;
		const double r = length(logRot(pose.q * conj(firstQ)));
		sumRot2 += r * r;
	}
	double rmsAboutMeanMm() const {
		if (!n) return 0;
		const Vec3 mean = sum * (1.0 / static_cast<double>(n));
		const double var = sum2 / static_cast<double>(n) - dot(mean, mean);
		return std::sqrt(var > 0 ? var : 0) * 1000.0;
	}
	double rmsFromFirstMm() const { return n ? std::sqrt(sumFirst2 / static_cast<double>(n)) * 1000.0 : 0; }
	double maxFromFirstMm() const { return maxFirst * 1000.0; }
	double rmsRotFromFirstDeg() const { return n ? std::sqrt(sumRot2 / static_cast<double>(n)) * kRadToDeg : 0; }
};

struct World {
	RigSim rig;
	explicit World(const RigConfig& config) : rig(config) {}

	std::atomic<bool> stop{false};
	std::atomic<bool> submitTracker{false};
	void* telemetryView = nullptr; // memory-mapped telemetry file
	TrackerType telemetryType = TrackerType::Srs;

	std::mutex mutex; // guards everything below
	SimDof telemetry{}, actual{};
	double peakTelemetry[3]{}; // roll, pitch, yaw (abs)
	uint64_t submitted = 0, compensatedCount = 0;
	bool measure = false;      // host-side: spread of the compensated headset pose
	RunningStats host, raw;    // compensated (as vrserver receives it) / uncompensated
	bool verifyWindow = false; // wobble-only pose during the driver's verification window
	RunningStats wobble;
	double rigRange[2]{};
	double rigMin[2]{}, rigMax[2]{};

	void run() {
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
		HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
		vr::IVRServerDriverHost* server = acquireHost();
		const Pose hmdDriverFrame{{-0.5, 0.1, 0.4}, fromEuler({0.02, -1.1, 0.01})};
		const Pose trackerDriverFrame{{1.0, 0.2, -2.0}, fromEuler({0.0, 0.7, 0.0})};
		uint64_t tick = 0;
		while (!stop.load(std::memory_order_relaxed)) {
			LARGE_INTEGER due;
			due.QuadPart = -10000; // 1 ms
			if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
			else Sleep(1);
			rig.step(nowSec());
			const SimDof dof = rig.telemetry();
			if (telemetryView) {
				if (telemetryType == TrackerType::Yaw) {
					const float data[3] = {static_cast<float>(dof[3]), static_cast<float>(dof[5]), static_cast<float>(dof[4])}; // yaw, pitch, roll
					std::memcpy(telemetryView, data, sizeof(data));
				} else {
					std::memcpy(telemetryView, dof.data(), sizeof(double) * 6); // sway, surge, heave, yaw, roll, pitch
				}
			}
			const Pose hmd = rig.headset();
			const vr::DriverPose_t in = toDriverPose(hmd, hmdDriverFrame);
			t_capture.got = false;
			server->TrackedDevicePoseUpdated(0, in, sizeof(vr::DriverPose_t)); // virtual call into the hooked function
			const bool modified = t_capture.got && std::memcmp(&t_capture.pose, &in, sizeof(in)) != 0;
			const Pose received = t_capture.got ? worldOf(t_capture.pose) : hmd;
			if (submitTracker.load(std::memory_order_relaxed) && (tick & 1) == 0) {
				const vr::DriverPose_t tracker = toDriverPose(rig.trackerOnRig(), trackerDriverFrame);
				server->TrackedDevicePoseUpdated(1, tracker, sizeof(vr::DriverPose_t));
			}
			if ((tick & 3) == 1) { // controller on the rig, 250 Hz, same (lighthouse-like) driver frame as the headset
				const vr::DriverPose_t controller = toDriverPose(rig.controllerOnRig(), hmdDriverFrame);
				server->TrackedDevicePoseUpdated(2, controller, sizeof(vr::DriverPose_t));
			}
			++tick;

			std::lock_guard lock(mutex);
			telemetry = dof;
			actual = rig.actual();
			peakTelemetry[0] = std::fmax(peakTelemetry[0], std::fabs(dof[4]));
			peakTelemetry[1] = std::fmax(peakTelemetry[1], std::fabs(dof[5]));
			peakTelemetry[2] = std::fmax(peakTelemetry[2], std::fabs(dof[3]));
			++submitted;
			if (modified) ++compensatedCount;
			if (measure && modified) {
				host.add(received);
				raw.add(hmd);
				for (int i = 0; i < 2; ++i) {
					const double v = dof[4 + static_cast<size_t>(i)];
					if (host.n == 1) rigMin[i] = rigMax[i] = v;
					rigMin[i] = std::fmin(rigMin[i], v);
					rigMax[i] = std::fmax(rigMax[i], v);
					rigRange[i] = rigMax[i] - rigMin[i];
				}
			}
			if (verifyWindow) {
				// what a perfect compensation would leave: the head's own movement relative to the seat
				wobble.add(compose(inverse(compose(rig.platform(), rig.config().mount)), hmd));
			}
		}
		if (timer) CloseHandle(timer);
	}
};

// ------------------------------------------------------------------ helpers

struct Options {
	std::string scenario;     // "", external, sender, physical
	bool e2e = false;
	TrackerType type = TrackerType::Srs;
	bool selfTest = false;
	uint16_t udpPort = 0;
	bool invertRoll = false;
	bool tracker = false;
	bool seatBase = false;    // interactive: telemetry referenced to a seat-base point (coupled translations)
	bool launchWizard = false;
	bool filtersOff = false;
	double stabilizer = -1;    // vibration filter: < 0 the wizard's default, 0 off, else on at this strength before the wizard runs
	bool showWizard = false;
	double duration = 0;      // interactive: 0 = until Ctrl+C
	std::string driver = OVRMC_DRIVER_DLL;
	std::string wizard = OVRMC_WIZARD_EXE;
};

std::atomic<bool> g_interrupted{false};
BOOL WINAPI onConsole(DWORD) {
	g_interrupted.store(true);
	return TRUE;
}

std::map<std::string, std::string> parseReport(const std::string& line) {
	std::map<std::string, std::string> out;
	size_t i = 0;
	while (i < line.size()) {
		const size_t eq = line.find('=', i);
		if (eq == std::string::npos) break;
		const size_t keyStart = line.rfind(' ', eq);
		const std::string key = line.substr(keyStart == std::string::npos ? 0 : keyStart + 1, eq - (keyStart == std::string::npos ? 0 : keyStart + 1));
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

std::vector<double> numbers(const std::string& list) {
	std::vector<double> out;
	size_t i = 0;
	while (i <= list.size()) {
		const size_t comma = list.find(',', i);
		const std::string part = list.substr(i, comma == std::string::npos ? std::string::npos : comma - i);
		if (!part.empty()) out.push_back(std::atof(part.c_str()));
		if (comma == std::string::npos) break;
		i = comma + 1;
	}
	return out;
}

std::string readFile(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary);
	return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// "key = value" inside [section] of an ini text; "" if missing.
std::string iniValue(const std::string& text, const char* section, const char* key) {
	std::string current;
	size_t i = 0;
	while (i < text.size()) {
		size_t end = text.find('\n', i);
		if (end == std::string::npos) end = text.size();
		std::string line = text.substr(i, end - i);
		i = end + 1;
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
		size_t start = line.find_first_not_of(" \t");
		if (start == std::string::npos) continue;
		line = line.substr(start);
		if (line[0] == ';' || line[0] == '#') continue;
		if (line[0] == '[') {
			current = line.substr(1, line.find(']') - 1);
			continue;
		}
		const size_t eq = line.find('=');
		if (eq == std::string::npos || current != section) continue;
		std::string k = line.substr(0, eq), v = line.substr(eq + 1);
		while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
		start = v.find_first_not_of(" \t");
		v = start == std::string::npos ? "" : v.substr(start);
		if (k == key) return v;
	}
	return "";
}

void printTail(const std::filesystem::path& path, const char* title, int maxLines) {
	std::ifstream in(path);
	if (!in) return;
	std::vector<std::string> lines;
	std::string line;
	while (std::getline(in, line)) lines.push_back(line);
	std::printf("------ %s (last %d lines) ------\n", title, maxLines);
	for (size_t i = lines.size() > static_cast<size_t>(maxLines) ? lines.size() - maxLines : 0; i < lines.size(); ++i)
		std::printf("  %s\n", lines[i].c_str());
	std::printf("------\n");
}

// ------------------------------------------------------------------ one run

int runSimulation(const Options& opt) {
	const bool scenario = !opt.scenario.empty();
	const bool physical = opt.scenario == "physical";
	const bool yawScenario = opt.scenario == "yaw";
	const bool senderScenario = opt.scenario == "sender" || yawScenario;
	const bool seatBase = opt.scenario == "seatbase";
	const bool probeScenario = opt.scenario == "probe";
	std::printf("OVRMC rig simulator (fake vrserver + rig + motion software)%s%s\n", scenario ? ", scenario: " : "", opt.scenario.c_str());

	// ---- never next to a real SteamVR / driver, and only one instance
	if (processRunning(L"vrserver.exe")) {
		std::printf("[REFUSED] vrserver.exe is running: close SteamVR before using the simulator.\n");
		return kRefused;
	}
	if (HANDLE probe = OpenFileMappingW(FILE_MAP_READ, FALSE, kControlMappingName)) {
		CloseHandle(probe);
		std::printf("[REFUSED] the control channel %ls already exists: a driver instance (SteamVR or another test) is running.\n", kControlMappingName);
		return kRefused;
	}
	const HANDLE single = CreateMutexW(nullptr, FALSE, L"Local\\OVRMC_RigSim_Single");
	if (!single || GetLastError() == ERROR_ALREADY_EXISTS) {
		std::printf("[REFUSED] another ovrmc_rig_sim instance is running.\n");
		return kRefused;
	}

	// ---- the rig and its ground truth
	RigConfig config;
	config.type = opt.type;
	config.invertRoll = opt.invertRoll;
	if (seatBase || opt.seatBase) {
		config.telemetryRef = {0.0, -0.50, 0.20}; // telemetry describes the movement of a point 50 cm below, 20 cm behind the pivot
	}
	if (opt.scenario == "external" || probeScenario) {
		config.gain = {1, 1, 1, 1, -1.0, 0.85}; // telemetry reports roll inverted and pitch 18 % too large
	} else if (senderScenario) {
		config.invertRoll = true; // the profile maps lateral g to roll the "wrong" way round
		if (yawScenario) {
			config.yawDegPerDeg = 0.8; // the rig has a yaw / traction-loss axis driven by the car's slip angle
			config.gain[3] = 1.1;      // ... and really turns 10 % further than the motion software reports
		}
	}
	World world(config);
	world.telemetryType = config.type;
	g_haveTracker = opt.tracker || physical;
	world.submitTracker.store(g_haveTracker);
	double truthForward, truthDown, truthRight, refForward, refDown, refRight;
	world.rig.truthOffsets(truthForward, truthDown, truthRight);
	world.rig.referenceOffsets(refForward, refDown, refRight);
	if (seatBase || opt.seatBase)
		info("telemetry is referenced to a point %.2f cm forward, %.2f cm down, %.2f cm right of the neutral headset (coupled translations)",
		     refForward, refDown, refRight);
	info("ground truth: pivot %.2f cm forward, %.2f cm down, %.2f cm right of the neutral headset; gains roll %.2f pitch %.2f; "
	     "actuator delay %.0f ms + lag %.0f ms; head wobble %.1f mm / %.1f deg peak per axis",
	     truthForward, truthDown, truthRight, config.gain[4], config.gain[5], config.delay * 1000, config.tau * 1000, config.wobblePosMm,
	     config.wobbleRotDeg);

	// ---- telemetry memory-mapped file (ours only: never touch one that real motion software owns)
	const wchar_t* mappingName = config.type == TrackerType::FlyPt ? L"Local\\motionRigPose"
	                             : (config.type == TrackerType::Yaw ? L"Local\\YawVRGEFile" : L"Local\\SimRacingStudioMotionRigPose");
	const HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 64, mappingName);
	if (!mapping || GetLastError() == ERROR_ALREADY_EXISTS) {
		if (mapping) CloseHandle(mapping);
		std::printf("[REFUSED] the telemetry mapping %ls already exists (real motion software is publishing it); use another --type.\n", mappingName);
		return kRefused;
	}
	world.telemetryView = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 0);
	if (!world.telemetryView) {
		std::printf("[FAIL] cannot map %ls\n", mappingName);
		return 1;
	}
	std::memset(world.telemetryView, 0, 64);

	// ---- motion software input: the wizard's game telemetry
	UdpTelemetryListener listener;
	const uint16_t udpPort = senderScenario ? kE2ePort : opt.udpPort;
	if (udpPort) {
		if (!listener.start(udpPort, [&world](const MotionCommand& c) { world.rig.command(c); })) {
			std::printf("[REFUSED] UDP port %u is in use.\n", udpPort);
			return kRefused;
		}
		info("motion software listens for DiRT Rally 2.0 / SRS API telemetry on 127.0.0.1:%u (profile: roll %s%.0f deg/g, pitch %.0f deg/g)", udpPort,
		     config.invertRoll ? "-" : "", config.rollDegPerG, config.pitchDegPerG);
	}

	// ---- private configuration directory
	wchar_t tempBase[MAX_PATH];
	GetTempPathW(MAX_PATH, tempBase);
	const std::filesystem::path workDir = std::filesystem::path(tempBase) /
		(L"ovrmc_rig_sim_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()));
	const std::filesystem::path configDir = workDir / L"config";
	std::error_code ec;
	std::filesystem::create_directories(configDir, ec);
	// Scenarios start from "wizard not completed" so that the final state proves the wizard set it; the driver's own
	// first-run launch is avoided there by loading a private copy of the DLL (no wizard folder next to it).
	const bool completedAtStart = !scenario && !opt.launchWizard;
	{
		std::ofstream ini(configDir / L"OpenVR-MotionCompensation.ini");
		// The driver starts its in-headset companion on every start: only wanted with --launch-wizard.
		ini << "[startup]\naudio_feedback = 0\nwizard_completed = " << (completedAtStart ? 1 : 0) << "\ndashboard_companion = "
		    << (opt.launchWizard ? 1 : 0) << "\n\n";
		// The driver's keyboard shortcuts are global: somebody typing on this machine must not be able to
		// nudge the simulated driver (this did disturb test runs).
		ini << "[shortcuts]\n";
		for (uint32_t a = 1; a < static_cast<uint32_t>(Action::Count); ++a)
			if (const char* name = actionName(static_cast<Action>(a))) ini << name << " = NONE\n";
		ini << "\n";
		if (opt.filtersOff) ini << "[translation_filter]\nstrength = 0\n\n[rotation_filter]\nstrength = 0\n\n";
		if (opt.stabilizer > 0) ini << "[input_stabilizer]\nenabled = 1\nstrength = " << opt.stabilizer << "\n\n";
		ini << "[tracker]\ntype = physical\n";
	}
	SetEnvironmentVariableW(L"OVRMC_CONFIG_DIR", configDir.c_str());
	info("config dir: %ls (filters: %s; vibration filter: %s)", configDir.c_str(), opt.filtersOff ? "off" : "driver defaults",
	     opt.stabilizer < 0 ? "wizard default (on, 0.5)" : (opt.stabilizer == 0 ? "off" : "preset"));

	std::filesystem::path dllPath = std::filesystem::path(opt.driver);
	if (scenario) {
		const std::filesystem::path copyDir = workDir / L"driver" / L"bin" / L"win64";
		std::filesystem::create_directories(copyDir, ec);
		const std::filesystem::path copy = copyDir / dllPath.filename();
		std::filesystem::copy_file(dllPath, copy, std::filesystem::copy_options::overwrite_existing, ec);
		if (ec) {
			std::printf("[FAIL] cannot copy the driver DLL: %s\n", ec.message().c_str());
			return 1;
		}
		dllPath = copy;
	}

	// ---- load the driver like vrserver does
	const HMODULE dll = LoadLibraryW(dllPath.c_str());
	check(dll != nullptr, "driver DLL loads: %ls (error %lu)", dllPath.c_str(), dll ? 0ul : GetLastError());
	if (!dll) return 1;
	using FactoryFn = void* (*)(const char*, int*);
	const FactoryFn factory = reinterpret_cast<FactoryFn>(reinterpret_cast<void*>(GetProcAddress(dll, "HmdDriverFactory")));
	int returnCode = 0;
	vr::IServerTrackedDeviceProvider* provider =
		factory ? static_cast<vr::IServerTrackedDeviceProvider*>(factory(vr::IServerTrackedDeviceProvider_Version, &returnCode)) : nullptr;
	const vr::EVRInitError initError = provider ? provider->Init(g_contextPtr) : vr::VRInitError_Init_InterfaceNotFound;
	check(provider && initError == vr::VRInitError_None, "driver initialised with the fake vrserver context (%d)", static_cast<int>(initError));
	if (!provider || initError != vr::VRInitError_None) return 1;

	std::thread worldThread([&world] { world.run(); });
	auto pump = [&](double seconds) {
		const double end = nowSec() + seconds;
		do {
			provider->RunFrame();
			Sleep(4);
		} while (nowSec() < end);
	};

	Client client;
	Status st{};
	auto waitStatus = [&](uint32_t set, double timeout) {
		const double end = nowSec() + timeout;
		for (;;) {
			if ((client.connected() || client.connect()) && client.status(st) && (st.flags & set) == set) return true;
			if (nowSec() >= end) return false;
			pump(0.02);
		}
	};
	const bool up = waitStatus(kStatusEnabled | kStatusHooked | kStatusHmdSeen, 8.0);
	check(up, "driver is up: enabled, hooked, headset seen (flags 0x%X, \"%s\")", st.flags, st.message);

	int result = 0;
	if (!scenario) {
		// ---- interactive: keep the world running
		if (opt.selfTest) world.rig.setSelfTest(true);
		SetConsoleCtrlHandler(onConsole, TRUE);
		info("running%s. Start the wizard with:  ovrmc-wizard --desktop --force%s", opt.duration > 0 ? "" : " until Ctrl+C",
		     udpPort ? "   (use --sender-port for the built-in sender)" : "");
		const double end = opt.duration > 0 ? nowSec() + opt.duration : 1e300;
		double lastPrint = 0;
		while (!g_interrupted.load() && nowSec() < end) {
			pump(0.1);
			if (nowSec() - lastPrint > 5.0 && client.status(st)) {
				lastPrint = nowSec();
				std::lock_guard lock(world.mutex);
				info("rig roll %+.2f pitch %+.2f deg | driver flags 0x%X autocal state %u | \"%s\"", world.telemetry[4], world.telemetry[5],
				     st.flags, st.autocal.state, st.message);
			}
		}
	} else {
		// ---- end-to-end scenario: run the wizard in --auto mode against this world
		if (opt.scenario == "external" || seatBase || probeScenario) world.rig.setSelfTest(true);
		const std::filesystem::path reportPath = workDir / L"wizard_report.txt";
		std::wstring commandLine = L"\"" + std::filesystem::path(opt.wizard).wstring() + L"\" --desktop --auto --report \"" + reportPath.wstring() + L"\"";
		if (!opt.showWizard) commandLine += L" --hidden";
		if (physical) commandLine += L" --source physical";
		else commandLine += L" --source srs";
		if (senderScenario) commandLine += L" --motion dirt --sender-port " + std::to_wstring(kE2ePort);
		else commandLine += L" --motion external";
		if (probeScenario) commandLine += L" --probe SIM-CTRL";
		if (opt.stabilizer == 0) commandLine += L" --filter off";
		info("starting: %ls", commandLine.c_str());

		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		const bool started = !opt.wizard.empty() &&
			CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process);
		check(started, "wizard process started (error %lu)", started ? 0ul : GetLastError());
		DWORD exitCode = 999;
		double recordedSeconds = 0;
		double headMin = 1e9, headMax = 0; // the driver's figure for the user's own head movement while recording, mm
		int headReadings = 0;
		double headMaxAt = 0, headMaxRange[3]{}; // when the largest figure was read: recorded seconds, telemetry range yaw / roll / pitch
		if (started) {
			const double startTime = nowSec(), deadline = startTime + 300.0;
			uint32_t lastState = 0;
			bool wasVerifying = false, selfTestStarted = !physical;
			for (;;) {
				pump(0.02);
				if (WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0) break;
				if (nowSec() > deadline) {
					std::printf("[FAIL] wizard did not finish within 300 s; terminating it\n");
					++g_failures;
					TerminateProcess(process.hProcess, 998);
					WaitForSingleObject(process.hProcess, 5000);
					break;
				}
				if (!client.status(st)) continue;
				if (physical && !selfTestStarted && (st.flags & kStatusActive)) {
					selfTestStarted = true;
					world.rig.setSelfTest(true); // the rig starts moving once the wizard has calibrated at rest
					std::lock_guard lock(world.mutex);
					world.measure = true;
				}
				if (st.autocal.state != lastState) {
					info("t=%5.1f s  autocal state %u -> %u  (\"%s\")", nowSec() - startTime, lastState, st.autocal.state, st.message);
					lastState = st.autocal.state;
				}
				if (st.autocal.state == static_cast<uint32_t>(AutocalState::Capturing)) {
					recordedSeconds = st.autocal.duration;
					// (the first estimates after a start are still learning the rig: judge the figure once it has 8 s of data)
					if (st.autocal.headMotion > 0 && st.autocal.duration > 8.0) {
						const double mm = (st.autocal.headMotion - 1) / 10.0;
						headMin = std::fmin(headMin, mm);
						if (mm > headMax) {
							headMax = mm;
							headMaxAt = st.autocal.duration;
							for (int d = 0; d < 3; ++d) headMaxRange[d] = st.autocal.range[3 + d];
						}
						++headReadings;
					}
				}
				const bool verifying = st.autocal.state == static_cast<uint32_t>(AutocalState::Verifying);
				if (verifying != wasVerifying) {
					std::lock_guard lock(world.mutex);
					if (verifying) world.wobble = RunningStats{}; // a fresh window for every verification run
					world.verifyWindow = verifying;
					wasVerifying = verifying;
				}
			}
			GetExitCodeProcess(process.hProcess, &exitCode);
			CloseHandle(process.hThread);
			CloseHandle(process.hProcess);
			info("wizard exited with code %lu after %.1f s", exitCode, nowSec() - startTime);
		}
		check(exitCode == 0, "wizard exit code is 0 (%lu)", exitCode);

		const std::string reportText = readFile(reportPath);
		info("report: %s", reportText.empty() ? "(none)" : reportText.substr(0, reportText.find('\n')).c_str());
		auto report = parseReport(reportText.substr(0, reportText.find('\n')));
		check(report["ok"] == "1", "wizard reports ok=1 (error: \"%s\")", report["error"].c_str());

		if (!physical) {
			const std::vector<double> offsets = numbers(report["corOffset"]), gains = numbers(report["gains"]);
			const bool haveOffsets = offsets.size() == 3;
			const double errF = haveOffsets ? offsets[0] - truthForward : 999, errD = haveOffsets ? offsets[1] - truthDown : 999,
			             errR = haveOffsets ? offsets[2] - truthRight : 999;
			info("recording used for the solve: %.1f s", recordedSeconds);
			info("largest head-movement figure: %.1f mm, %.1f s into the recording (telemetry range then: yaw %.1f roll %.1f pitch %.1f deg)", headMax, headMaxAt,
			     headMaxRange[0], headMaxRange[1], headMaxRange[2]);
			// The simulated person wobbles about 1 mm per axis; a controller on the rig does not move at all.
			check(headReadings > 20 && headMax < (probeScenario ? 0.5 : 3.0) && (probeScenario || headMin > 0.1),
			      "while recording the driver measured the %s own movement on the rig: %.1f to %.1f mm RMS (%d readings; simulated: %s)",
			      probeScenario ? "controller's" : "user's", headMin, headMax, headReadings, probeScenario ? "none" : "about 1 mm per axis");
			{
				const std::string log = readFile(configDir / L"driver.log");
				const size_t at = log.find("Automatic calibration attempt 1 (measured with the ");
				const std::string logLine = at == std::string::npos ? "" : log.substr(at, log.find('\n', at) - at);
				check(logLine.find(probeScenario ? "probe device on the rig): solved |" : "headset): solved |") != std::string::npos &&
				      logLine.find("explained") != std::string::npos && logLine.find("samples in") != std::string::npos,
				      "driver.log has one line about the attempt: \"%s\"", logLine.c_str());
			}
			// World-space error of the physical pivot: independent of where the head happened to be.
			const std::vector<double> pivotWorld = numbers(report["pivotWorld"]);
			const double worldError = pivotWorld.size() == 3 ? length(Vec3{pivotWorld[0], pivotWorld[1], pivotWorld[2]} - config.cor.p) * 100.0 : 999.0;
			check(worldError < 3.0, "physical pivot in the tracking universe: %.2f cm from the simulated pivot", worldError);
			if (!seatBase && !probeScenario)
				check(haveOffsets && std::fabs(errF) < 3.0 && std::fabs(errD) < 3.0 && std::fabs(errR) < 3.0,
				      "solved reference point (COR) within 3 cm of the true pivot: error forward %+.2f, down %+.2f, right %+.2f cm (solved %.2f / %.2f / %.2f, truth %.2f / %.2f / %.2f)",
				      errF, errD, errR, haveOffsets ? offsets[0] : 0.0, haveOffsets ? offsets[1] : 0.0, haveOffsets ? offsets[2] : 0.0, truthForward,
				      truthDown, truthRight);
			// physical pivot as computed by the driver
			const std::vector<double> pivot = numbers(report["pivot"]);
			const bool havePivot = pivot.size() == 3 && report["pivotValid"] == "1";
			const double pivF = havePivot ? pivot[0] - truthForward : 999, pivD = havePivot ? pivot[1] - truthDown : 999,
			             pivR = havePivot ? pivot[2] - truthRight : 999;
			// (With a controller as the probe the driver expresses the pivot relative to the headset where it is at that
			// moment - tilted with the rig, wobbling - so this headset-relative comparison is loose there; see the world error.)
			check(havePivot && std::fabs(pivF) < (probeScenario ? 5.0 : 3.0) && std::fabs(pivD) < (probeScenario ? 5.0 : 3.0) && std::fabs(pivR) < 3.0,
			      "PHYSICAL PIVOT within 3 cm of the ground truth: error forward %+.2f, down %+.2f, right %+.2f cm (reported %.2f / %.2f / %.2f)", pivF,
			      pivD, pivR, havePivot ? pivot[0] : 0.0, havePivot ? pivot[1] : 0.0, havePivot ? pivot[2] : 0.0);
			if (seatBase) {
				const double refErrF = haveOffsets ? offsets[0] - refForward : 999, refErrD = haveOffsets ? offsets[1] - refDown : 999,
				             refErrR = haveOffsets ? offsets[2] - refRight : 999;
				check(haveOffsets && (std::fabs(errF) > 10.0 || std::fabs(errD) > 10.0),
				      "coupled translations: the reference point (offsets %.2f / %.2f / %.2f) is NOT the pivot (differs by %+.1f / %+.1f / %+.1f cm) "
				      "while the physical pivot above is still found",
				      haveOffsets ? offsets[0] : 0.0, haveOffsets ? offsets[1] : 0.0, haveOffsets ? offsets[2] : 0.0, errF, errD, errR);
				info("reference point vs the simulated seat-base point: error forward %+.2f, down %+.2f, right %+.2f cm", refErrF, refErrD, refErrR);
			}
			if (probeScenario) {
				const double probeRms = std::atof(report["verifyProbeRmsMm"].c_str());
				check(report["probe"] == "1" && worldError < 1.0,
				      "probe (controller on the rig) solve: pivot within 1 cm in the tracking universe (%.2f cm; no head wobble in the recording)", worldError);
				// ~0.9-1.1 mm with the driver's default smoothing filters, 0.03 mm with `--filters off`.
				check(probeRms > 0 && probeRms < (opt.filtersOff ? 0.3 : 1.5),
				      "probe verification: rig motion left over on the compensated controller %.3f mm RMS (max %s mm); headset figure %s mm "
				      "contains the head wobble",
				      probeRms, report["verifyProbeMaxMm"].c_str(), report["verifyRmsMm"].c_str());
			}
			const double verifyRms = std::atof(report["verifyRmsMm"].c_str());
			double floorFirst, floorMean, floorRot;
			{
				std::lock_guard lock(world.mutex);
				floorFirst = world.wobble.rmsFromFirstMm();
				floorMean = world.wobble.rmsAboutMeanMm();
				floorRot = world.wobble.rmsRotFromFirstDeg();
			}
			// With coupled translations the driver's default smoothing filters (translation and rotation filtered
			// separately, strength 0.5) leave ~3.5 mm; with `--filters off` the same scenario measures ~1.2 mm (the
			// wobble floor). The limit here is the wizard's "good" verdict; the measured value is printed.
			const double verifyLimit = seatBase && !opt.filtersOff ? 5.0 : 3.0;
			check(report["verified"] == "1" && verifyRms > 0 && verifyRms < verifyLimit,
			      "verification residual %.2f mm RMS (max %s mm, %s deg RMS). Floor from the simulated head wobble in the same window: "
			      "%.2f mm RMS measured the driver's way (from the first sample), %.2f mm about the mean, %.3f deg",
			      verifyRms, report["verifyMaxMm"].c_str(), report["verifyRmsDeg"].c_str(), floorFirst, floorMean, floorRot);
			info("solved gains (sway, surge, heave, yaw, roll, pitch): %s; truth roll %.2f, pitch %.2f", report["gains"].c_str(), config.gain[4],
			     config.gain[5]);
			if (gains.size() == 6)
				check(std::fabs(gains[4] - config.gain[4]) < 0.1 && std::fabs(gains[5] - config.gain[5]) < 0.1,
				      "solved roll / pitch gains match the rig (%.3f / %.3f vs %.2f / %.2f)", gains[4], gains[5], config.gain[4], config.gain[5]);
			info("solved latency %s ms; simulated actuator delay %.0f ms + first-order lag %.0f ms; predicted movement %s -> %s mm RMS; refinements %s",
			     report["latencyMs"].c_str(), config.delay * 1000, config.tau * 1000, report["rmsBeforeMm"].c_str(), report["rmsAfterMm"].c_str(),
			     report["refinements"].c_str());
		}

		// ---- state the wizard left behind
		pump(0.3);
		client.status(st);
		check((st.flags & kStatusWizardCompleted) && (st.flags & kStatusActive) && (st.flags & kStatusCalibrated),
		      "driver state after the wizard: wizard completed, calibrated, active (flags 0x%X, \"%s\")", st.flags, st.message);
		const std::string ini = readFile(configDir / L"OpenVR-MotionCompensation.ini");
		check(iniValue(ini, "startup", "wizard_completed") == "1" && iniValue(ini, "tracker", "type") == (physical ? "physical" : "srs"),
		      "saved ini: [startup] wizard_completed = %s (was 0), [tracker] type = %s", iniValue(ini, "startup", "wizard_completed").c_str(),
		      iniValue(ini, "tracker", "type").c_str());
		if (physical) {
			check(iniValue(ini, "tracker", "serial") == kTrackerSerial, "saved ini: [tracker] serial = %s", iniValue(ini, "tracker", "serial").c_str());
			const double verifyRms = std::atof(report["verifyRmsMm"].c_str());
			double floorFirst;
			{
				std::lock_guard lock(world.mutex);
				floorFirst = world.wobble.rmsFromFirstMm();
			}
			if (verifyRms >= 5.0) printTail(configDir / L"driver.log", "driver.log", 30);
			check(report["verified"] == "1" && verifyRms > 0.1 && verifyRms < 5.0,
			      "physical tracker: the driver's verification measured a real residual: %.2f mm RMS (max %s mm, %s deg RMS; verdict \"%s\"; "
			      "wobble floor in the same window %.2f mm)",
			      verifyRms, report["verifyMaxMm"].c_str(), report["verifyRmsDeg"].c_str(), report["verdict"].c_str(), floorFirst);
		}

		if (senderScenario) {
			// ---- the sender must have brought the rig back to neutral
			pump(1.0);
			double roll, pitch, actualRoll, actualPitch, peakRoll, peakPitch, peakYaw;
			{
				std::lock_guard lock(world.mutex);
				roll = world.telemetry[4];
				pitch = world.telemetry[5];
				actualRoll = world.actual[4];
				actualPitch = world.actual[5];
				peakRoll = world.peakTelemetry[0];
				peakPitch = world.peakTelemetry[1];
				peakYaw = world.peakTelemetry[2];
			}
			check(listener.packets() > 1000 && peakRoll > 3.0 && peakPitch > 3.0 && peakRoll < 8.0 && peakPitch < 8.0,
			      "the wizard's sender moved the rig: %llu DiRT packets received, peak roll %.2f deg, pitch %.2f deg (target 5)",
			      static_cast<unsigned long long>(listener.packets()), peakRoll, peakPitch);
			if (yawScenario) {
				const std::vector<double> gains = numbers(report["gains"]);
				check(peakYaw > 3.0 && peakYaw < 8.0, "rig with a yaw axis: the sender moved it in yaw too, peak %.2f deg (target 5)", peakYaw);
				check(gains.size() == 6 && std::fabs(gains[3] - config.gain[3]) < 0.1,
				      "rig with a yaw axis: the yaw gain was solved (%.3f, the rig really turns %.2f times what is reported)",
				      gains.size() == 6 ? gains[3] : 0.0, config.gain[3]);
			} else {
				check(peakYaw < 0.01, "rig without a yaw axis: it never turned (peak yaw %.3f deg)", peakYaw);
			}
			check(std::fabs(roll) < 0.05 && std::fabs(pitch) < 0.05 && std::fabs(actualRoll) < 0.05 && std::fabs(actualPitch) < 0.05,
			      "rig is back at neutral after the sender stopped: commanded roll %.3f / pitch %.3f deg, platform %.3f / %.3f deg", roll, pitch,
			      actualRoll, actualPitch);
			const uint64_t before = listener.packets();
			pump(0.5);
			check(listener.packets() == before, "no more telemetry packets after the wizard exited");
		}

		// ---- independent check on the vrserver side: how still is the headset pose the host receives while the rig moves?
		{
			world.rig.setSelfTest(true);
			pump(physical ? 0.0 : 1.0);
			if (!physical) {
				std::lock_guard lock(world.mutex);
				world.host = world.raw = RunningStats{};
				world.measure = true;
			}
			world.rig.resetWobbleStats();
			pump(physical ? 8.0 : 12.0);
			RunningStats host, raw;
			double range[2];
			{
				std::lock_guard lock(world.mutex);
				world.measure = false;
				host = world.host;
				raw = world.raw;
				range[0] = world.rigRange[0];
				range[1] = world.rigRange[1];
			}
			info("host side (what vrserver receives), %llu compensated poses while the rig moved roll %.1f / pitch %.1f deg peak-to-peak:",
			     static_cast<unsigned long long>(host.n), range[0], range[1]);
			info("  compensated headset: %.2f mm RMS about its mean, %.2f mm RMS / %.2f mm max from the first sample, %.3f deg RMS",
			     host.rmsAboutMeanMm(), host.rmsFromFirstMm(), host.maxFromFirstMm(), host.rmsRotFromFirstDeg());
			info("  uncompensated headset: %.2f mm RMS about its mean, %.2f mm max from the first sample, %.3f deg RMS", raw.rmsAboutMeanMm(),
			     raw.maxFromFirstMm(), raw.rmsRotFromFirstDeg());
			check(host.n > 1500 && (range[0] > 2.0 || range[1] > 2.0) && host.rmsAboutMeanMm() < 3.0 && raw.rmsAboutMeanMm() > 5.0 * host.rmsAboutMeanMm(),
			      "host side: compensated headset pose stays put while the rig moves (%.2f mm RMS vs %.2f mm uncompensated)", host.rmsAboutMeanMm(),
			      raw.rmsAboutMeanMm());
		}
		result = g_failures ? 1 : 0;
	}

	// ---- shut down like vrserver
	provider->Cleanup();
	world.stop.store(true);
	worldThread.join();
	client.disconnect();
	listener.stop();
	if (g_failures) printTail(configDir / L"driver.log", "driver.log", 60);
	FreeLibrary(dll);
	UnmapViewOfFile(world.telemetryView);
	CloseHandle(mapping);
	SetEnvironmentVariableW(L"OVRMC_CONFIG_DIR", nullptr);
	std::filesystem::remove_all(workDir, ec);
	CloseHandle(single);
	if (scenario) std::printf("scenario %s: %d check(s) passed, %d failed\n", opt.scenario.c_str(), g_passes, g_failures);
	return result;
}

// Runs every scenario in a fresh process (a fresh driver instance each time).
int runAll(const Options& opt, const char* self) {
	if (opt.wizard.empty() || !std::filesystem::exists(opt.wizard)) {
		std::printf("[FAIL] wizard executable not found: \"%s\" (pass --wizard <path>)\n", opt.wizard.c_str());
		return 1;
	}
	int failed = 0;
	for (const char* name : {"external", "sender", "yaw", "physical", "seatbase", "probe"}) {
		std::printf("\n================ scenario: %s ================\n", name);
		std::fflush(stdout);
		std::string commandLine = std::string("\"") + self + "\" --scenario " + name + " --wizard \"" + opt.wizard + "\" --driver \"" + opt.driver + "\"";
		if (opt.filtersOff) commandLine += " --filters off";
		if (opt.stabilizer == 0) commandLine += " --vibration-filter off";
		else if (opt.stabilizer > 0) commandLine += " --vibration-filter " + std::to_string(opt.stabilizer);
		if (opt.showWizard) commandLine += " --show-wizard";
		STARTUPINFOA startup{};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		if (!CreateProcessA(nullptr, commandLine.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process)) {
			std::printf("[FAIL] cannot start scenario %s (error %lu)\n", name, GetLastError());
			return 1;
		}
		WaitForSingleObject(process.hProcess, INFINITE);
		DWORD code = 1;
		GetExitCodeProcess(process.hProcess, &code);
		CloseHandle(process.hThread);
		CloseHandle(process.hProcess);
		if (code == kRefused) return kRefused;
		if (code != 0) ++failed;
		Sleep(500); // let the kernel objects of the previous driver instance go away
	}
	std::printf("\nRESULT: %s\n", failed ? "end-to-end scenarios FAILED" : "all end-to-end scenarios passed");
	return failed ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
	setvbuf(stdout, nullptr, _IONBF, 0);
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	g_secondsPerTick = 1.0 / static_cast<double>(frequency.QuadPart);

	Options opt;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		auto value = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
		if (arg == "--e2e") opt.e2e = true;
		else if (arg == "--scenario") opt.scenario = value();
		else if (arg == "--type") {
			const std::string type = value();
			opt.type = type == "flypt" ? TrackerType::FlyPt : (type == "yaw" ? TrackerType::Yaw : TrackerType::Srs);
		} else if (arg == "--self-test-motion") opt.selfTest = true;
		else if (arg == "--udp-port") opt.udpPort = static_cast<uint16_t>(std::atoi(value().c_str()));
		else if (arg == "--invert-roll") opt.invertRoll = true;
		else if (arg == "--tracker") opt.tracker = true;
		else if (arg == "--seat-base") opt.seatBase = true;
		else if (arg == "--launch-wizard") opt.launchWizard = true;
		else if (arg == "--filters") opt.filtersOff = value() == "off";
		else if (arg == "--vibration-filter") {
			const std::string v = value();
			opt.stabilizer = v == "off" ? 0.0 : std::atof(v.c_str());
		}
		else if (arg == "--show-wizard") opt.showWizard = true;
		else if (arg == "--duration") opt.duration = std::atof(value().c_str());
		else if (arg == "--driver") opt.driver = value();
		else if (arg == "--wizard") opt.wizard = value();
		else {
			std::printf("unknown argument: %s\n", arg.c_str());
			return 2;
		}
	}
	if (opt.e2e) {
		if (processRunning(L"vrserver.exe")) {
			std::printf("[REFUSED] vrserver.exe is running: close SteamVR before running the end-to-end test.\n");
			return kRefused;
		}
		return runAll(opt, argv[0]);
	}
	return runSimulation(opt);
}
