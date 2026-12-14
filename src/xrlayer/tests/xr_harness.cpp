// End-to-end test of the OpenXR layer DLL without a headset: this executable plays the OpenXR
// loader, the runtime, the game, the rig and the motion software.
//
//   - loads the built layer and negotiates with it like the loader does
//   - hands it a fake runtime whose headset rides on a simulated rig:
//         head(t) = Cor * Rig(telemetry(t)) * Mount
//   - publishes the telemetry the way SimHub / FlyPT Mover do ("Local\motionRigPose")
//   - drives the layer over its real control channel (ovrmc::Client): automatic calibration, apply
//   - checks what the "game" is told (xrLocateSpace, xrLocateViews) and what the "runtime" receives
//     (xrEndFrame)
//
// Real time throughout: the fake runtime's XrTime is QueryPerformanceCounter in nanoseconds.
#define XR_USE_PLATFORM_WIN32
#include <windows.h>
#include <unknwn.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../client/ovrmc_client.h"
#include "../../core/virtual_tracker.h"
#include "../xr_math.h"

using namespace ovrmc;
using namespace ovrmc::xr;

namespace {

int g_failures = 0, g_passes = 0;
void check(bool ok, const char* fmt, ...) {
	char text[512];
	va_list args;
	va_start(args, fmt);
	vsnprintf(text, sizeof(text), fmt, args);
	va_end(args);
	std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", text);
	std::fflush(stdout);
	if (ok) ++g_passes;
	else ++g_failures;
}
void info(const char* fmt, ...) {
	char text[1024];
	va_list args;
	va_start(args, fmt);
	vsnprintf(text, sizeof(text), fmt, args);
	va_end(args);
	std::printf("       %s\n", text);
	std::fflush(stdout);
}

double g_secondsPerTick = 0;
double nowSec() {
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return static_cast<double>(t.QuadPart) * g_secondsPerTick;
}
XrTime toXr(double seconds) { return static_cast<XrTime>(seconds * 1e9); }
double fromXr(XrTime t) { return static_cast<double>(t) * 1e-9; }

Pose make(double x, double y, double z, double yaw, double pitch, double roll) {
	return {{x, y, z}, fromEuler({pitch * kDegToRad, yaw * kDegToRad, roll * kDegToRad})};
}

// ------------------------------------------------------------------ the rig

const Pose kCor = make(0.20, 0.35, -0.10, 20, 0, 0);       // rig pivot in STAGE
const Pose kMount = make(0.05, 0.85, -0.15, 0, 0, 0);      // head relative to the pivot
const Pose kStageFromLocal = make(1.0, 0.0, 0.5, 30, 0, 0); // LOCAL sits elsewhere in the room
std::atomic<bool> g_rigMoves{true};
TrackerType g_type = TrackerType::FlyPt; // whichever 6-DOF source no real motion software is publishing right now
const char* g_typeName = "flypt";
double g_t0 = 0;

Dof telemetryAt(double seconds) {
	Dof d{};
	if (!g_rigMoves.load()) return d;
	const double t = seconds - g_t0;
	d[kPitch] = 4.0 * std::sin(2 * kPi * 0.50 * t);
	d[kRoll] = 3.0 * std::sin(2 * kPi * 0.37 * t + 1.0);
	d[kYaw] = 2.0 * std::sin(2 * kPi * 0.23 * t + 2.0);
	d[kHeave] = 15.0 * std::sin(2 * kPi * 0.80 * t);
	d[kSurge] = 10.0 * std::sin(2 * kPi * 0.61 * t + 0.5);
	d[kSway] = 8.0 * std::sin(2 * kPi * 0.43 * t + 1.5);
	return d;
}
Pose headAt(double seconds) {
	return compose(compose(kCor, VirtualTracker::rigPose(g_type, telemetryAt(seconds), 0.0)), kMount);
}

// The motion software: publishes the telemetry at about 2 kHz.
struct Telemetry {
	HANDLE mapping = nullptr;
	double* view = nullptr;
	std::thread thread;
	std::atomic<bool> run{false};
	bool start() {
		struct Candidate {
			TrackerType type;
			const char* name;
		};
		const Candidate candidates[] = {{TrackerType::FlyPt, "flypt"}, {TrackerType::Srs, "srs"}, {TrackerType::RotoVr, "rotovr"}};
		for (const Candidate& c : candidates) {
			SetLastError(0);
			mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 6 * sizeof(double), VirtualTracker::mappingName(c.type));
			if (mapping && GetLastError() != ERROR_ALREADY_EXISTS) {
				g_type = c.type;
				g_typeName = c.name;
				break;
			}
			if (mapping) CloseHandle(mapping); // real motion software owns this one
			mapping = nullptr;
		}
		if (!mapping) return false;
		view = static_cast<double*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 6 * sizeof(double)));
		if (!view) return false;
		run = true;
		thread = std::thread([this] {
			while (run.load()) {
				const Dof d = telemetryAt(nowSec());
				for (size_t i = 0; i < kDofCount; ++i) view[i] = d[i];
				const double until = nowSec() + 0.0005;
				while (nowSec() < until) YieldProcessor();
			}
		});
		return true;
	}
	void stop() {
		run = false;
		if (thread.joinable()) thread.join();
		if (view) UnmapViewOfFile(view);
		if (mapping) CloseHandle(mapping);
		view = nullptr;
		mapping = nullptr;
	}
};

// ------------------------------------------------------------------ the fake runtime

enum class FakeKind { View, Local, Stage, Action };
struct FakeSpace {
	FakeKind kind;
	Pose offset; // poseInReferenceSpace
};
std::mutex g_fakeMutex;
std::map<uint64_t, FakeSpace> g_fakeSpaces;
uint64_t g_nextHandle = 0x5000;
const XrInstance kInstance = reinterpret_cast<XrInstance>(static_cast<uintptr_t>(0x1001));
const XrSession kSession = reinterpret_cast<XrSession>(static_cast<uintptr_t>(0x2001));
std::vector<std::string> g_enabledExtensions;
bool g_refuseTimeExtension = false;
std::atomic<int> g_runtimeLocates{0};

// What the "runtime" received with the latest xrEndFrame.
struct Submitted {
	bool got = false;
	XrTime displayTime = 0;
	const XrFrameEndInfo* pointer = nullptr;
	std::vector<XrPosef> projection; // view poses of the first projection layer
	XrSpace projectionSpace = XR_NULL_HANDLE;
	std::vector<XrPosef> quads;
	XrEventDataReferenceSpaceChangePending pendingEvent{};
	bool haveEvent = false;
} g_submitted;

uint64_t handleOf(XrSpace s) { return reinterpret_cast<uint64_t>(s); }

// Pose of a fake space in STAGE at a time.
bool stagePose(XrSpace space, double seconds, Pose& out) {
	std::lock_guard lock(g_fakeMutex);
	const auto it = g_fakeSpaces.find(handleOf(space));
	if (it == g_fakeSpaces.end()) return false;
	switch (it->second.kind) {
	case FakeKind::View: out = compose(headAt(seconds), it->second.offset); break;
	case FakeKind::Local: out = compose(kStageFromLocal, it->second.offset); break;
	case FakeKind::Stage: out = it->second.offset; break;
	case FakeKind::Action: out = compose(compose(headAt(seconds), make(0.2, -0.3, -0.3, 0, 0, 0)), it->second.offset); break; // a hand on the wheel
	}
	return true;
}

bool located(XrSpace space, XrSpace base, double seconds, Pose& out) {
	Pose s, b;
	if (!stagePose(space, seconds, s) || !stagePose(base, seconds, b)) return false;
	out = compose(inverse(b), s);
	out.q = normalize(out.q);
	return true;
}

XrResult XRAPI_CALL fakeLocateSpace(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* location) {
	++g_runtimeLocates;
	Pose pose;
	if (!located(space, base, fromXr(time), pose)) return XR_ERROR_HANDLE_INVALID;
	location->pose = fromPose(pose);
	location->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
	                          XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
	for (auto* chain = static_cast<XrBaseOutStructure*>(location->next); chain; chain = chain->next) {
		if (chain->type != XR_TYPE_SPACE_VELOCITY) continue;
		auto* v = reinterpret_cast<XrSpaceVelocity*>(chain);
		const double h = 0.001;
		Pose a, b;
		located(space, base, fromXr(time) - h, a);
		located(space, base, fromXr(time) + h, b);
		const Vec3 lin = (b.p - a.p) * (1.0 / (2 * h));
		const Vec3 ang = logRot(b.q * conj(a.q)) * (1.0 / (2 * h));
		v->linearVelocity = {static_cast<float>(lin.x), static_cast<float>(lin.y), static_cast<float>(lin.z)};
		v->angularVelocity = {static_cast<float>(ang.x), static_cast<float>(ang.y), static_cast<float>(ang.z)};
		v->velocityFlags = XR_SPACE_VELOCITY_LINEAR_VALID_BIT | XR_SPACE_VELOCITY_ANGULAR_VALID_BIT;
	}
	return XR_SUCCESS;
}

const Pose kEye[2] = {make(-0.032, 0, 0, 0, 0, 0), make(0.032, 0, 0, 0, 0, 0)};

bool rawEye(int eye, XrSpace space, double seconds, Pose& out) {
	Pose b;
	if (!stagePose(space, seconds, b)) return false;
	out = compose(inverse(b), compose(headAt(seconds), kEye[eye]));
	out.q = normalize(out.q);
	return true;
}

XrResult XRAPI_CALL fakeLocateViews(XrSession, const XrViewLocateInfo* locateInfo, XrViewState* state, uint32_t capacity, uint32_t* count,
                                    XrView* views) {
	*count = 2;
	if (capacity == 0) return XR_SUCCESS;
	for (int i = 0; i < 2 && i < static_cast<int>(capacity); ++i) {
		Pose eye;
		if (!rawEye(i, locateInfo->space, fromXr(locateInfo->displayTime), eye)) return XR_ERROR_HANDLE_INVALID;
		views[i].pose = fromPose(eye);
		views[i].fov = {-0.8f, 0.8f, 0.8f, -0.8f};
	}
	state->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
	return XR_SUCCESS;
}

XrResult XRAPI_CALL fakeEndFrame(XrSession, const XrFrameEndInfo* frame) {
	Submitted& s = g_submitted;
	s.got = true;
	s.pointer = frame;
	s.displayTime = frame->displayTime;
	s.projection.clear();
	s.quads.clear();
	for (uint32_t i = 0; i < frame->layerCount; ++i) {
		const XrCompositionLayerBaseHeader* layer = frame->layers[i];
		if (layer->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION && s.projection.empty()) {
			const auto* p = reinterpret_cast<const XrCompositionLayerProjection*>(layer);
			s.projectionSpace = p->space;
			for (uint32_t v = 0; v < p->viewCount; ++v) s.projection.push_back(p->views[v].pose);
		} else if (layer->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
			s.quads.push_back(reinterpret_cast<const XrCompositionLayerQuad*>(layer)->pose);
		}
	}
	return XR_SUCCESS;
}

XrResult XRAPI_CALL fakeCreateReferenceSpace(XrSession, const XrReferenceSpaceCreateInfo* createInfo, XrSpace* space) {
	FakeSpace s;
	switch (createInfo->referenceSpaceType) {
	case XR_REFERENCE_SPACE_TYPE_VIEW: s.kind = FakeKind::View; break;
	case XR_REFERENCE_SPACE_TYPE_LOCAL: s.kind = FakeKind::Local; break;
	case XR_REFERENCE_SPACE_TYPE_STAGE: s.kind = FakeKind::Stage; break;
	default: return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
	}
	s.offset = toPose(createInfo->poseInReferenceSpace);
	std::lock_guard lock(g_fakeMutex);
	const uint64_t handle = ++g_nextHandle;
	g_fakeSpaces[handle] = s;
	*space = reinterpret_cast<XrSpace>(handle);
	return XR_SUCCESS;
}
XrResult XRAPI_CALL fakeCreateActionSpace(XrSession, const XrActionSpaceCreateInfo* createInfo, XrSpace* space) {
	std::lock_guard lock(g_fakeMutex);
	const uint64_t handle = ++g_nextHandle;
	g_fakeSpaces[handle] = {FakeKind::Action, toPose(createInfo->poseInActionSpace)};
	*space = reinterpret_cast<XrSpace>(handle);
	return XR_SUCCESS;
}
XrResult XRAPI_CALL fakeDestroySpace(XrSpace space) {
	std::lock_guard lock(g_fakeMutex);
	return g_fakeSpaces.erase(handleOf(space)) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID;
}
XrResult XRAPI_CALL fakeEnumerateReferenceSpaces(XrSession, uint32_t capacity, uint32_t* count, XrReferenceSpaceType* types) {
	*count = 3;
	if (capacity >= 3) {
		types[0] = XR_REFERENCE_SPACE_TYPE_VIEW;
		types[1] = XR_REFERENCE_SPACE_TYPE_LOCAL;
		types[2] = XR_REFERENCE_SPACE_TYPE_STAGE;
	}
	return XR_SUCCESS;
}
XrResult XRAPI_CALL fakeDestroyInstance(XrInstance) { return XR_SUCCESS; }
XrResult XRAPI_CALL fakeGetInstanceProperties(XrInstance, XrInstanceProperties* p) {
	strcpy_s(p->runtimeName, "Fake Runtime");
	p->runtimeVersion = XR_MAKE_VERSION(1, 2, 3);
	return XR_SUCCESS;
}
XrResult XRAPI_CALL fakeGetSystemProperties(XrInstance, XrSystemId, XrSystemProperties* p) {
	strcpy_s(p->systemName, "Fake Headset");
	return XR_SUCCESS;
}
XrResult XRAPI_CALL fakeCreateSession(XrInstance, const XrSessionCreateInfo*, XrSession* session) {
	*session = kSession;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL fakeDestroySession(XrSession) { return XR_SUCCESS; }
XrResult XRAPI_CALL fakeBeginSession(XrSession, const XrSessionBeginInfo*) { return XR_SUCCESS; }
XrResult XRAPI_CALL fakeEndSession(XrSession) { return XR_SUCCESS; }
XrResult XRAPI_CALL fakePollEvent(XrInstance, XrEventDataBuffer* buffer) {
	if (!g_submitted.haveEvent) return XR_EVENT_UNAVAILABLE;
	g_submitted.haveEvent = false;
	std::memcpy(buffer, &g_submitted.pendingEvent, sizeof(g_submitted.pendingEvent));
	return XR_SUCCESS;
}
XrResult XRAPI_CALL fakeWaitFrame(XrSession, const XrFrameWaitInfo*, XrFrameState* state) {
	state->predictedDisplayPeriod = 11'111'111;
	state->predictedDisplayTime = toXr(nowSec() + 0.020);
	state->shouldRender = XR_TRUE;
	return XR_SUCCESS;
}
XrResult XRAPI_CALL fakeQpcToTime(XrInstance, const LARGE_INTEGER* qpc, XrTime* time) {
	*time = toXr(static_cast<double>(qpc->QuadPart) * g_secondsPerTick);
	return XR_SUCCESS;
}
XrResult XRAPI_CALL fakeTimeToQpc(XrInstance, XrTime time, LARGE_INTEGER* qpc) {
	qpc->QuadPart = static_cast<LONGLONG>(fromXr(time) / g_secondsPerTick);
	return XR_SUCCESS;
}

XrResult XRAPI_CALL fakeGetInstanceProcAddr(XrInstance, const char* name, PFN_xrVoidFunction* function) {
	struct Entry {
		const char* name;
		PFN_xrVoidFunction fn;
	};
#define FAKE(n) {"xr" #n, reinterpret_cast<PFN_xrVoidFunction>(&fake##n)}
	static const Entry table[] = {
		FAKE(GetInstanceProcAddr), FAKE(DestroyInstance), FAKE(GetInstanceProperties), FAKE(GetSystemProperties),
		FAKE(CreateSession), FAKE(DestroySession), FAKE(BeginSession), FAKE(EndSession), FAKE(PollEvent),
		FAKE(EnumerateReferenceSpaces), FAKE(CreateReferenceSpace), FAKE(CreateActionSpace), FAKE(DestroySpace),
		FAKE(LocateSpace), FAKE(LocateViews), FAKE(WaitFrame), FAKE(EndFrame),
	};
#undef FAKE
	for (const Entry& e : table)
		if (std::strcmp(name, e.name) == 0) {
			*function = e.fn;
			return XR_SUCCESS;
		}
	bool timeExtension = false;
	for (const std::string& e : g_enabledExtensions)
		if (e == XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME) timeExtension = true;
	if (timeExtension && std::strcmp(name, "xrConvertWin32PerformanceCounterToTimeKHR") == 0) {
		*function = reinterpret_cast<PFN_xrVoidFunction>(&fakeQpcToTime);
		return XR_SUCCESS;
	}
	if (timeExtension && std::strcmp(name, "xrConvertTimeToWin32PerformanceCounterKHR") == 0) {
		*function = reinterpret_cast<PFN_xrVoidFunction>(&fakeTimeToQpc);
		return XR_SUCCESS;
	}
	*function = nullptr;
	return XR_ERROR_FUNCTION_UNSUPPORTED;
}

XrResult XRAPI_CALL fakeCreateApiLayerInstance(const XrInstanceCreateInfo* createInfo, const XrApiLayerCreateInfo*, XrInstance* instance) {
	g_enabledExtensions.clear();
	for (uint32_t i = 0; i < createInfo->enabledExtensionCount; ++i) {
		if (g_refuseTimeExtension && std::strcmp(createInfo->enabledExtensionNames[i], XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME) == 0)
			return XR_ERROR_EXTENSION_NOT_PRESENT;
		g_enabledExtensions.emplace_back(createInfo->enabledExtensionNames[i]);
	}
	*instance = kInstance;
	return XR_SUCCESS;
}

// ------------------------------------------------------------------ the "game" side

struct Api {
	PFN_xrGetInstanceProcAddr getInstanceProcAddr = nullptr;
	PFN_xrCreateApiLayerInstance createApiLayerInstance = nullptr;
	PFN_xrDestroyInstance destroyInstance = nullptr;
	PFN_xrCreateSession createSession = nullptr;
	PFN_xrDestroySession destroySession = nullptr;
	PFN_xrBeginSession beginSession = nullptr;
	PFN_xrEndSession endSession = nullptr;
	PFN_xrPollEvent pollEvent = nullptr;
	PFN_xrCreateReferenceSpace createReferenceSpace = nullptr;
	PFN_xrCreateActionSpace createActionSpace = nullptr;
	PFN_xrDestroySpace destroySpace = nullptr;
	PFN_xrLocateSpace locateSpace = nullptr;
	PFN_xrLocateViews locateViews = nullptr;
	PFN_xrWaitFrame waitFrame = nullptr;
	PFN_xrEndFrame endFrame = nullptr;
	int (*setSpaceRaw)(XrSpace) = nullptr;
} api;

bool createInstance() {
	XrApiLayerNextInfo nextInfo{};
	nextInfo.structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO;
	nextInfo.structVersion = XR_API_LAYER_NEXT_INFO_STRUCT_VERSION;
	nextInfo.structSize = sizeof(nextInfo);
	strcpy_s(nextInfo.layerName, OXRMC_LAYER_NAME);
	nextInfo.nextGetInstanceProcAddr = &fakeGetInstanceProcAddr;
	nextInfo.nextCreateApiLayerInstance = &fakeCreateApiLayerInstance;
	nextInfo.next = nullptr;
	XrApiLayerCreateInfo layerInfo{};
	layerInfo.structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO;
	layerInfo.structVersion = XR_API_LAYER_CREATE_INFO_STRUCT_VERSION;
	layerInfo.structSize = sizeof(layerInfo);
	layerInfo.nextInfo = &nextInfo;
	XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
	strcpy_s(createInfo.applicationInfo.applicationName, "Harness Game");
	createInfo.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
	const char* extensions[] = {"XR_KHR_D3D11_enable"};
	createInfo.enabledExtensionNames = extensions;
	createInfo.enabledExtensionCount = 1;
	XrInstance instance = XR_NULL_HANDLE;
	if (XR_FAILED(api.createApiLayerInstance(&createInfo, &layerInfo, &instance)) || instance != kInstance) return false;
#define GET(n, member)                                                                                          \
	if (XR_FAILED(api.getInstanceProcAddr(kInstance, "xr" #n, reinterpret_cast<PFN_xrVoidFunction*>(&api.member)))) return false;
	GET(DestroyInstance, destroyInstance)
	GET(CreateSession, createSession)
	GET(DestroySession, destroySession)
	GET(BeginSession, beginSession)
	GET(EndSession, endSession)
	GET(PollEvent, pollEvent)
	GET(CreateReferenceSpace, createReferenceSpace)
	GET(CreateActionSpace, createActionSpace)
	GET(DestroySpace, destroySpace)
	GET(LocateSpace, locateSpace)
	GET(LocateViews, locateViews)
	GET(WaitFrame, waitFrame)
	GET(EndFrame, endFrame)
#undef GET
	return true;
}

XrSpace makeSpace(XrReferenceSpaceType type, const Pose& offset = Pose{}) {
	XrReferenceSpaceCreateInfo createInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	createInfo.referenceSpaceType = type;
	createInfo.poseInReferenceSpace = fromPose(offset);
	XrSpace space = XR_NULL_HANDLE;
	api.createReferenceSpace(kSession, &createInfo, &space);
	return space;
}

bool waitFor(Client& client, double seconds, const std::function<bool(const Status&)>& predicate, Status* last = nullptr) {
	const double end = nowSec() + seconds;
	Status s{};
	while (nowSec() < end) {
		if (client.status(s) && predicate(s)) {
			if (last) *last = s;
			return true;
		}
		Sleep(20);
	}
	if (last) *last = s;
	return false;
}

struct Stats {
	std::vector<Pose> poses;
	void add(const Pose& p) { poses.push_back(p); }
	// RMS distance from the mean position (metres) and RMS angle from the first orientation (degrees).
	double rmsPos() const {
		Vec3 mean;
		for (const Pose& p : poses) mean += p.p;
		mean = mean * (1.0 / static_cast<double>(poses.size()));
		double sum = 0;
		for (const Pose& p : poses) sum += dot(p.p - mean, p.p - mean);
		return std::sqrt(sum / static_cast<double>(poses.size()));
	}
	double rmsRotDeg() const {
		double sum = 0;
		for (const Pose& p : poses) {
			const double a = length(logRot(p.q * conj(poses.front().q)));
			sum += a * a;
		}
		return std::sqrt(sum / static_cast<double>(poses.size())) * kRadToDeg;
	}
};

double poseDistance(const Pose& a, const Pose& b) { return length(a.p - b.p) + length(logRot(a.q * conj(b.q))); }

} // namespace

int main() {
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	g_secondsPerTick = 1.0 / static_cast<double>(frequency.QuadPart);
	g_t0 = nowSec();
	setvbuf(stdout, nullptr, _IONBF, 0);

	// Never touch the user's settings.
	wchar_t temp[MAX_PATH];
	GetTempPathW(MAX_PATH, temp);
	const std::filesystem::path configDir = std::filesystem::path(temp) / (L"oxrmc_harness_" + std::to_wstring(GetCurrentProcessId()));
	std::error_code ec;
	std::filesystem::remove_all(configDir, ec);
	std::filesystem::create_directories(configDir, ec);
	SetEnvironmentVariableW(L"OVRMC_CONFIG_DIR", configDir.c_str());

	{
		Client probe;
		if (probe.connect(nullptr) && probe.driverAlive(1500)) {
			std::printf("SKIP: an OVRMC backend is running (SteamVR with the driver, or a game with the layer)\n");
			return 77;
		}
	}
	Telemetry telemetry;
	if (!telemetry.start()) {
		std::printf("SKIP: every telemetry mapping exists already (motion software is running)\n");
		return 77;
	}

	HMODULE module = LoadLibraryA(OXRMC_LAYER_DLL);
	check(module != nullptr, "layer DLL loads (%s)", OXRMC_LAYER_DLL);
	if (!module) return 1;
	const auto negotiate = reinterpret_cast<XrResult(XRAPI_CALL*)(const XrNegotiateLoaderInfo*, const char*, XrNegotiateApiLayerRequest*)>(
		GetProcAddress(module, "xrNegotiateLoaderApiLayerInterface"));
	api.setSpaceRaw = reinterpret_cast<int (*)(XrSpace)>(GetProcAddress(module, "OxrmcAutocal_SetSpaceRaw"));
	check(negotiate && api.setSpaceRaw, "layer exports its entry points");
	if (!negotiate || !api.setSpaceRaw) return 1;

	// ---------------------------------------------------------------- A. negotiation
	XrNegotiateLoaderInfo loaderInfo{};
	loaderInfo.structType = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO;
	loaderInfo.structVersion = XR_LOADER_INFO_STRUCT_VERSION;
	loaderInfo.structSize = sizeof(loaderInfo);
	loaderInfo.minInterfaceVersion = 1;
	loaderInfo.maxInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
	loaderInfo.minApiVersion = XR_MAKE_VERSION(1, 0, 0);
	loaderInfo.maxApiVersion = XR_MAKE_VERSION(1, 0x3ff, 0xfff);
	XrNegotiateApiLayerRequest request{};
	request.structType = XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST;
	request.structVersion = XR_API_LAYER_INFO_STRUCT_VERSION;
	request.structSize = sizeof(request);
	check(XR_FAILED(negotiate(&loaderInfo, "XR_APILAYER_someone_else", &request)), "A. negotiation refuses another layer's name");
	check(XR_SUCCEEDED(negotiate(&loaderInfo, OXRMC_LAYER_NAME, &request)) && request.getInstanceProcAddr && request.createApiLayerInstance,
	      "A. negotiation succeeds");
	api.getInstanceProcAddr = request.getInstanceProcAddr;
	api.createApiLayerInstance = request.createApiLayerInstance;

	// ---------------------------------------------------------------- B. instance without the time extension
	g_refuseTimeExtension = true;
	check(createInstance(), "B. instance is created although the runtime refuses the time extension");
	check(g_enabledExtensions.size() == 1 && g_enabledExtensions[0] == "XR_KHR_D3D11_enable", "B. the game's own extensions are kept");
	api.destroyInstance(kInstance);
	g_refuseTimeExtension = false;

	// ---------------------------------------------------------------- C. instance, session, spaces
	check(createInstance(), "C. instance is created");
	check(g_enabledExtensions.size() == 2, "C. the time conversion extension was requested in addition");
	XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
	sessionInfo.systemId = 1;
	XrSession session = XR_NULL_HANDLE;
	check(XR_SUCCEEDED(api.createSession(kInstance, &sessionInfo, &session)) && session == kSession, "C. session is created");
	XrSessionBeginInfo beginInfo{XR_TYPE_SESSION_BEGIN_INFO};
	api.beginSession(kSession, &beginInfo);
	const XrSpace view = makeSpace(XR_REFERENCE_SPACE_TYPE_VIEW);
	const XrSpace local = makeSpace(XR_REFERENCE_SPACE_TYPE_LOCAL);
	const XrSpace stage = makeSpace(XR_REFERENCE_SPACE_TYPE_STAGE);
	const XrSpace stageRaw = makeSpace(XR_REFERENCE_SPACE_TYPE_STAGE);
	XrActionSpaceCreateInfo actionInfo{XR_TYPE_ACTION_SPACE_CREATE_INFO};
	actionInfo.poseInActionSpace.orientation.w = 1;
	XrSpace hand = XR_NULL_HANDLE;
	api.createActionSpace(kSession, &actionInfo, &hand);
	check(api.setSpaceRaw(stageRaw) == 1 && api.setSpaceRaw(reinterpret_cast<XrSpace>(static_cast<uintptr_t>(0x99))) == 0,
	      "C. a space can be marked raw; unknown handles are refused");

	// ---------------------------------------------------------------- D. control channel
	Client client;
	bool connected = false;
	for (int i = 0; i < 100 && !connected; ++i) {
		connected = client.connect(nullptr);
		if (!connected) Sleep(50);
	}
	check(connected, "D. the control channel is up");
	Status st{};
	check(waitFor(client, 5, [](const Status& s) { return (s.flags & kStatusHooked) && (s.flags & kStatusHmdSeen); }, &st),
	      "D. status: hooked, headset seen (flags 0x%X)", st.flags);
	check((st.flags & kStatusOpenXr) != 0, "D. status carries the OpenXR flag");
	check(st.trackerType == static_cast<uint32_t>(TrackerType::FlyPt), "D. first run defaults to a motion-software source (type %u)", st.trackerType);
	check(st.devices[0].present && std::strcmp(st.devices[0].serial, "Fake Headset") == 0 && st.devices[0].role == 2,
	      "D. the headset is listed as a compensated device (\"%s\")", st.devices[0].serial);
	check(std::filesystem::exists(configDir / L"OXRMC-AutoCal.ini"), "D. settings live in the layer's own ini file");
	client.setValue("tracker.type", g_typeName);
	check(waitFor(client, 5, [](const Status& s) { return (s.flags & kStatusTrackerConnected) != 0 && s.trackerType == static_cast<uint32_t>(g_type); }, &st),
	      "D. telemetry is being read (source: %s)", g_typeName);

	// ---------------------------------------------------------------- E. inactive: nothing is touched
	{
		bool same = true;
		for (int i = 0; i < 50; ++i) {
			const XrTime t = toXr(nowSec() + 0.02);
			XrSpaceLocation hooked{XR_TYPE_SPACE_LOCATION}, raw{XR_TYPE_SPACE_LOCATION};
			api.locateSpace(view, stage, t, &hooked);
			fakeLocateSpace(view, stage, t, &raw);
			if (std::memcmp(&hooked.pose, &raw.pose, sizeof(XrPosef)) != 0) same = false;
		}
		check(same, "E. inactive: xrLocateSpace returns the runtime's pose bit for bit");
		XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
		quad.space = stage;
		quad.pose = fromPose(make(0, 1, -1, 0, 0, 0));
		const XrCompositionLayerBaseHeader* layers[] = {reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad)};
		XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
		end.displayTime = toXr(nowSec() + 0.02);
		end.layerCount = 1;
		end.layers = layers;
		api.endFrame(kSession, &end);
		check(g_submitted.pointer == &end, "E. inactive: xrEndFrame passes the game's frame through untouched");
	}

	// ---------------------------------------------------------------- F. automatic calibration
	check(client.sendAutocal(AutocalCommand::Start), "F. autocal start sent");
	check(waitFor(client, 5, [](const Status& s) { return s.autocal.state == static_cast<uint32_t>(AutocalState::Capturing); }),
	      "F. recording");
	const bool ready = waitFor(client, 60, [](const Status& s) { return (s.autocal.flags & kAutocalReady) != 0 && s.autocal.duration > 12; }, &st);
	check(ready, "F. enough movement recorded (%.1f s, %u samples, head travel %.0f mm)", st.autocal.duration, st.autocal.samples,
	      st.autocal.hmdTravel * 1000);
	client.sendAutocal(AutocalCommand::Solve);
	const bool solved = waitFor(client, 20, [](const Status& s) {
		return s.autocal.state == static_cast<uint32_t>(AutocalState::Solved) || s.autocal.state == static_cast<uint32_t>(AutocalState::Failed);
	}, &st);
	check(solved && st.autocal.state == static_cast<uint32_t>(AutocalState::Solved), "F. solved (state %u, failure %u)", st.autocal.state,
	      st.autocal.failure);
	{
		const AutocalStatus& a = st.autocal;
		const Vec3 cor{a.cor.p[0], a.cor.p[1], a.cor.p[2]};
		info("solved pivot (%.3f, %.3f, %.3f) m, truth (%.3f, %.3f, %.3f); latency %.1f ms; movement %.1f mm -> %.1f mm", cor.x, cor.y, cor.z,
		     kCor.p.x, kCor.p.y, kCor.p.z, a.latencyMs, a.rmsBeforeMm, a.rmsAfterMm);
		check(length(cor - kCor.p) < 0.01, "F. the pivot is found within 1 cm (off by %.1f mm)", length(cor - kCor.p) * 1000);
		check(std::fabs(a.latencyMs) < 8, "F. latency near zero (%.1f ms)", a.latencyMs);
		check(a.rmsAfterMm < 1.5 && a.rmsBeforeMm > 10, "F. predicted residual %.2f mm against %.1f mm uncompensated", a.rmsAfterMm, a.rmsBeforeMm);
	}
	client.sendAutocal(AutocalCommand::Apply, false);
	check(waitFor(client, 5, [](const Status& s) { return (s.flags & kStatusActive) != 0; }, &st), "F. applied and active");

	// ---------------------------------------------------------------- G. active
	{
		Stats raw, comp, compLocal, rawSpace, handComp, quadInHead;
		double worstInverse = 0, worstRestore = 0, worstViewConsistency = 0;
		double sumRawSpeed = 0, sumCompSpeed = 0, sumRawTurn = 0, sumCompTurn = 0;
		bool viewQuadUntouched = true, handUntouched = true;
		int frames = 0;
		const double end = nowSec() + 4.0;
		while (nowSec() < end) {
			XrFrameState frameState{XR_TYPE_FRAME_STATE};
			api.waitFrame(kSession, nullptr, &frameState);
			const XrTime t = frameState.predictedDisplayTime;

			XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY}, rawVelocity{XR_TYPE_SPACE_VELOCITY};
			XrSpaceLocation hooked{XR_TYPE_SPACE_LOCATION, &velocity}, rawLocation{XR_TYPE_SPACE_LOCATION, &rawVelocity};
			api.locateSpace(view, stage, t, &hooked);
			fakeLocateSpace(view, stage, t, &rawLocation);
			raw.add(toPose(rawLocation.pose));
			comp.add(toPose(hooked.pose));
			const auto mag = [](const XrVector3f& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); };
			sumRawSpeed += mag(rawVelocity.linearVelocity) * mag(rawVelocity.linearVelocity);
			sumCompSpeed += mag(velocity.linearVelocity) * mag(velocity.linearVelocity);
			sumRawTurn += mag(rawVelocity.angularVelocity) * mag(rawVelocity.angularVelocity);
			sumCompTurn += mag(velocity.angularVelocity) * mag(velocity.angularVelocity);

			// the inverse query
			XrSpaceLocation inverseLocation{XR_TYPE_SPACE_LOCATION};
			api.locateSpace(stage, view, t, &inverseLocation);
			worstInverse = std::max(worstInverse, poseDistance(toPose(inverseLocation.pose), inverse(toPose(hooked.pose))));

			// a raw space stays raw
			XrSpaceLocation rawSpaceLocation{XR_TYPE_SPACE_LOCATION};
			api.locateSpace(view, stageRaw, t, &rawSpaceLocation);
			rawSpace.add(toPose(rawSpaceLocation.pose));

			// controllers are not compensated by default
			XrSpaceLocation handLocation{XR_TYPE_SPACE_LOCATION}, handRaw{XR_TYPE_SPACE_LOCATION};
			api.locateSpace(hand, stage, t, &handLocation);
			fakeLocateSpace(hand, stage, t, &handRaw);
			if (std::memcmp(&handLocation.pose, &handRaw.pose, sizeof(XrPosef)) != 0) handUntouched = false;

			// the game renders: views in LOCAL
			XrViewLocateInfo locateInfo{XR_TYPE_VIEW_LOCATE_INFO};
			locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
			locateInfo.displayTime = t;
			locateInfo.space = local;
			XrViewState viewState{XR_TYPE_VIEW_STATE};
			XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
			uint32_t count = 0;
			api.locateViews(kSession, &locateInfo, &viewState, 2, &count, views);
			compLocal.add(toPose(views[0].pose));
			// the left eye must sit where the compensated head puts it
			XrSpaceLocation headLocal{XR_TYPE_SPACE_LOCATION};
			api.locateSpace(view, local, t, &headLocal);
			worstViewConsistency = std::max(worstViewConsistency, poseDistance(toPose(views[0].pose), compose(toPose(headLocal.pose), kEye[0])));

			// ... and submits: projection in LOCAL, a world-fixed quad in STAGE, a head-locked quad in VIEW
			XrCompositionLayerProjectionView projectionViews[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
			                                                       {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
			for (int i = 0; i < 2; ++i) {
				projectionViews[i].pose = views[i].pose;
				projectionViews[i].fov = views[i].fov;
			}
			XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
			projection.space = local;
			projection.viewCount = 2;
			projection.views = projectionViews;
			XrCompositionLayerQuad worldQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
			worldQuad.space = stage;
			worldQuad.pose = fromPose(compose(comp.poses.front(), make(0, 0, -1, 0, 0, 0))); // 1 m ahead of the (compensated) head
			XrCompositionLayerQuad viewQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
			viewQuad.space = view;
			viewQuad.pose = fromPose(make(0, 0, -0.5, 0, 0, 0));
			const XrCompositionLayerBaseHeader* layers[] = {reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection),
			                                                reinterpret_cast<const XrCompositionLayerBaseHeader*>(&worldQuad),
			                                                reinterpret_cast<const XrCompositionLayerBaseHeader*>(&viewQuad)};
			XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
			endInfo.displayTime = t;
			endInfo.layerCount = 3;
			endInfo.layers = layers;
			g_submitted.got = false;
			api.endFrame(kSession, &endInfo);
			if (g_submitted.got && g_submitted.projection.size() == 2 && g_submitted.quads.size() == 2) {
				for (int i = 0; i < 2; ++i) {
					Pose eye;
					rawEye(i, local, fromXr(t), eye);
					worstRestore = std::max(worstRestore, poseDistance(toPose(g_submitted.projection[i]), eye));
				}
				// The world quad, as the runtime gets it, seen from the real head: fixed (it rides with the rig).
				quadInHead.add(compose(inverse(toPose(rawLocation.pose)), toPose(g_submitted.quads[0])));
				if (std::memcmp(&g_submitted.quads[1], &viewQuad.pose, sizeof(XrPosef)) != 0) viewQuadUntouched = false;
			}
			++frames;
			Sleep(8);
		}
		const double n = frames;
		info("%d frames; head movement raw %.1f mm / %.2f deg RMS, compensated %.2f mm / %.3f deg RMS", frames, raw.rmsPos() * 1000,
		     raw.rmsRotDeg(), comp.rmsPos() * 1000, comp.rmsRotDeg());
		check(raw.rmsPos() > 0.015, "G. the raw head really moves (%.1f mm RMS)", raw.rmsPos() * 1000);
		check(comp.rmsPos() < 0.002 && comp.rmsRotDeg() < 0.15, "G. xrLocateSpace: compensated head stands still (%.2f mm, %.3f deg RMS)",
		      comp.rmsPos() * 1000, comp.rmsRotDeg());
		check(compLocal.rmsPos() < 0.002, "G. xrLocateViews in another space: compensated eye stands still (%.2f mm RMS)", compLocal.rmsPos() * 1000);
		check(worstViewConsistency < 1e-4, "G. xrLocateViews and xrLocateSpace agree (worst %.2g)", worstViewConsistency);
		check(worstInverse < 1e-4, "G. the inverse query is consistent (worst %.2g)", worstInverse);
		check(worstRestore < 1e-4, "G. xrEndFrame: the runtime gets the real eye poses back (worst %.2g)", worstRestore);
		check(quadInHead.poses.size() > 100 && quadInHead.rmsPos() < 0.004, "G. a world-fixed quad rides with the rig (%.2f mm RMS in the head)",
		      quadInHead.rmsPos() * 1000);
		check(viewQuadUntouched, "G. a head-locked quad is left alone");
		check(std::fabs(rawSpace.rmsPos() - raw.rmsPos()) < 1e-6, "G. a space marked raw is not compensated");
		check(handUntouched, "G. controllers are left alone by default");
		check(std::sqrt(sumCompSpeed / n) < 0.25 * std::sqrt(sumRawSpeed / n) && std::sqrt(sumCompTurn / n) < 0.25 * std::sqrt(sumRawTurn / n),
		      "G. velocities: %.3f -> %.3f m/s, %.3f -> %.3f rad/s RMS", std::sqrt(sumRawSpeed / n), std::sqrt(sumCompSpeed / n),
		      std::sqrt(sumRawTurn / n), std::sqrt(sumCompTurn / n));

		// controllers on request
		client.setValue("startup.compensate_controllers", "1");
		Sleep(300);
		Stats handRawStats;
		const double until = nowSec() + 1.5;
		while (nowSec() < until) {
			const XrTime t = toXr(nowSec() + 0.02);
			XrSpaceLocation handLocation{XR_TYPE_SPACE_LOCATION}, handRaw{XR_TYPE_SPACE_LOCATION};
			api.locateSpace(hand, stage, t, &handLocation);
			fakeLocateSpace(hand, stage, t, &handRaw);
			handComp.add(toPose(handLocation.pose));
			handRawStats.add(toPose(handRaw.pose));
			Sleep(8);
		}
		check(handComp.rmsPos() < 0.002 && handRawStats.rmsPos() > 0.01, "G. with compensate_controllers a hand on the rig stands still (%.2f mm, raw %.1f mm)",
		      handComp.rmsPos() * 1000, handRawStats.rmsPos() * 1000);
	}

	// ---------------------------------------------------------------- H. verification, switching off
	client.sendAutocal(AutocalCommand::VerifyStart);
	Sleep(3000);
	client.sendAutocal(AutocalCommand::VerifyStop);
	check(waitFor(client, 3, [](const Status& s) { return s.autocal.state == static_cast<uint32_t>(AutocalState::Verified); }, &st),
	      "H. verification ran");
	check(st.autocal.verifyRmsMm < 2.0 && st.autocal.verifySeconds > 2, "H. verified residual %.2f mm RMS, %.2f mm max over %.1f s",
	      st.autocal.verifyRmsMm, st.autocal.verifyMaxMm, st.autocal.verifySeconds);

	client.setActive(false);
	check(waitFor(client, 3, [](const Status& s) { return !(s.flags & kStatusActive); }), "H. deactivated");
	{
		Sleep(100);
		const XrTime t = toXr(nowSec() + 0.02);
		XrSpaceLocation hooked{XR_TYPE_SPACE_LOCATION}, raw{XR_TYPE_SPACE_LOCATION};
		api.locateSpace(view, stage, t, &hooked);
		fakeLocateSpace(view, stage, t, &raw);
		check(std::memcmp(&hooked.pose, &raw.pose, sizeof(XrPosef)) == 0, "H. deactivated: poses pass through again");
	}

	// ---------------------------------------------------------------- I. settings survived, saved calibration
	{
		std::string ini;
		if (FILE* f = _wfopen((configDir / L"OXRMC-AutoCal.ini").c_str(), L"rb")) {
			char buffer[4096];
			size_t got;
			while ((got = fread(buffer, 1, sizeof(buffer), f)) > 0) ini.append(buffer, got);
			fclose(f);
		}
		check(ini.find("offset_down") != std::string::npos, "I. the calibration was saved to the ini");
	}

	// ---------------------------------------------------------------- J. teardown and a second session
	api.endSession(kSession);
	api.destroySpace(view);
	check(XR_SUCCEEDED(api.destroySession(kSession)), "J. session destroyed");
	Sleep(300);
	{
		bool quiet = false;
		for (int i = 0; i < 40 && !quiet; ++i) {
			Sleep(100);
			quiet = !client.driverAlive(500);
		}
		check(quiet, "J. the control channel went quiet with the session");
	}
	{
		std::lock_guard lock(g_fakeMutex);
		g_fakeSpaces.erase(handleOf(local));
		g_fakeSpaces.erase(handleOf(stage));
		g_fakeSpaces.erase(handleOf(stageRaw));
		g_fakeSpaces.erase(handleOf(hand));
		check(g_fakeSpaces.empty(), "J. the layer destroyed its own spaces (%zu left)", g_fakeSpaces.size());
	}
	check(XR_SUCCEEDED(api.createSession(kInstance, &sessionInfo, &session)), "J. a second session starts");
	api.beginSession(kSession, &beginInfo);
	check(waitFor(client, 5, [](const Status& s) { return (s.flags & kStatusHooked) != 0 && (s.flags & kStatusCalibrated) == 0; }, &st) ||
	          client.connect(nullptr),
	      "J. the service is back");
	api.destroySession(kSession);
	check(XR_SUCCEEDED(api.destroyInstance(kInstance)), "J. instance destroyed");

	client.disconnect();
	telemetry.stop();
	FreeLibrary(module);
	SetEnvironmentVariableW(L"OVRMC_CONFIG_DIR", nullptr);
	std::filesystem::remove_all(configDir, ec);
	std::printf("%d passed, %d failed\n", g_passes, g_failures);
	return g_failures ? 1 : 0;
}
