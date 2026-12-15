// OXRMC AutoCal: motion compensation as an OpenXR API layer.
//
// The SteamVR driver (src/driver) corrects poses inside vrserver. Runtimes other than SteamVR have
// no such place, so this layer sits between the game and the OpenXR runtime instead and hosts the
// SAME service: engine, telemetry readers, automatic calibration, shortcuts, audio cues, recorder
// and the control channel the wizard, the desktop app and ovrmc-ctl talk to.
//
//   xrLocateSpace / xrLocateViews : the headset pose handed to the game is corrected
//   xrEndFrame                    : the correction is taken out of the submitted poses again, so the
//                                   runtime reprojects with the poses the headset really had
//   service thread                : samples the raw headset pose (calibration needs it) and does
//                                   everything the driver's service thread does
//
// One session is served. Everything else (other instances, other sessions) passes through untouched.
// Nothing here may throw into the game or keep it from starting: on any failure the layer is passive.
#define XR_USE_PLATFORM_WIN32
#include <windows.h>
#include <unknwn.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include <atomic>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "../driver/service.h"
#include "../runtime/runtime_internal.h"
#include "../shared/log.h"
#include "xr_math.h"

#ifndef OXRMC_LAYER_NAME
#define OXRMC_LAYER_NAME "XR_APILAYER_NOVENDOR_oxrmc_autocal"
#endif

namespace ovrmc::xr {
namespace {

constexpr char kLayerName[] = OXRMC_LAYER_NAME;
#ifdef OVRMC_APP_VERSION
constexpr char kVersion[] = OVRMC_APP_VERSION;
#else
constexpr char kVersion[] = "dev";
#endif
constexpr char kTimeExtension[] = XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME;

enum class SpaceKind : uint8_t {
	Other,   // not ours to judge (hand joints, anchors, ...): never touched
	View,    // moves with the headset
	World,   // fixed in the room: LOCAL, STAGE, LOCAL_FLOOR, UNBOUNDED
	Action,  // a controller or tracker
	Raw,     // a world space whose user wants uncompensated poses (the wizard's markers)
};

struct Next {
	PFN_xrGetInstanceProcAddr getInstanceProcAddr = nullptr;
	PFN_xrDestroyInstance destroyInstance = nullptr;
	PFN_xrGetInstanceProperties getInstanceProperties = nullptr;
	PFN_xrGetSystemProperties getSystemProperties = nullptr;
	PFN_xrCreateSession createSession = nullptr;
	PFN_xrDestroySession destroySession = nullptr;
	PFN_xrBeginSession beginSession = nullptr;
	PFN_xrEndSession endSession = nullptr;
	PFN_xrEnumerateReferenceSpaces enumerateReferenceSpaces = nullptr;
	PFN_xrGetReferenceSpaceBoundsRect getReferenceSpaceBoundsRect = nullptr;
	PFN_xrCreateReferenceSpace createReferenceSpace = nullptr;
	PFN_xrCreateActionSpace createActionSpace = nullptr;
	PFN_xrDestroySpace destroySpace = nullptr;
	PFN_xrLocateSpace locateSpace = nullptr;
	PFN_xrLocateViews locateViews = nullptr;
	PFN_xrWaitFrame waitFrame = nullptr;
	PFN_xrEndFrame endFrame = nullptr;
	PFN_xrPollEvent pollEvent = nullptr;
	PFN_xrConvertWin32PerformanceCounterToTimeKHR qpcToTime = nullptr;
	PFN_xrConvertTimeToWin32PerformanceCounterKHR timeToQpc = nullptr;
};

// The correction for one display time. Everything that happens for the same time (xrLocateSpace of
// the view space, xrLocateViews, xrEndFrame) uses the same entry, so what is taken out at xrEndFrame
// is exactly what was put in.
struct FrameEntry {
	XrTime time = 0;
	bool valid = false; // false: nothing was (or is to be) compensated at this time
	Correction c;
};

struct State {
	// ---- instance ----
	std::mutex instanceMutex;
	XrInstance instance = XR_NULL_HANDLE;
	Next next;
	bool timeExtension = false;
	std::string runtimeName;
	std::string roomSetup; // see roomSetupOf(); written before the service starts
	std::string appName;
	std::unordered_map<XrInstance, PFN_xrGetInstanceProcAddr> otherInstances; // passed through, no hooks
	double secondsPerTick = 0;

	// ---- session ----
	std::atomic<XrSession> session{XR_NULL_HANDLE};
	XrSpace viewSpace = XR_NULL_HANDLE;   // ours, straight from the runtime
	XrSpace baseSpace = XR_NULL_HANDLE;   // ours: the engine's tracking space "L"
	XrReferenceSpaceType baseType = XR_REFERENCE_SPACE_TYPE_LOCAL;
	std::mutex sampleMutex;               // service thread sampling vs. session teardown
	bool sampling = false;                // guarded by sampleMutex
	std::atomic<bool> running{false};     // between xrBeginSession and xrEndSession
	std::unique_ptr<Service> service;
	std::atomic<Service*> live{nullptr};  // what the hooks use

	// ---- spaces ----
	std::mutex spaceMutex;
	std::unordered_map<XrSpace, SpaceKind> spaces;
	struct BaseEntry {
		Pose baseFromLayer;
		double stamp = -1;
	};
	std::unordered_map<XrSpace, BaseEntry> baseCache;

	// ---- frames ----
	std::mutex frameMutex;
	FrameEntry ring[32];
	size_t ringNext = 0;
	FrameEntry lastViews; // what the latest xrLocateViews in a world space used

	// ---- time, for runtimes without the conversion extension ----
	std::atomic<double> waitSeconds{0};
	std::atomic<XrTime> waitPredicted{0};
	std::atomic<XrDuration> waitPeriod{0};
};

State g;

double secondsNow() {
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return static_cast<double>(t.QuadPart) * g.secondsPerTick;
}

// XrTime -> seconds on the QueryPerformanceCounter clock the engine uses.
double toSeconds(XrTime time) {
	if (g.timeExtension && g.next.timeToQpc) {
		LARGE_INTEGER qpc;
		if (XR_SUCCEEDED(g.next.timeToQpc(g.instance, time, &qpc))) return static_cast<double>(qpc.QuadPart) * g.secondsPerTick;
	}
	// Estimate from the latest xrWaitFrame: its predicted display time lies about one period after its return.
	const XrTime predicted = g.waitPredicted.load(std::memory_order_relaxed);
	if (predicted == 0) return secondsNow();
	const double period = static_cast<double>(g.waitPeriod.load(std::memory_order_relaxed)) * 1e-9;
	return g.waitSeconds.load(std::memory_order_relaxed) + period + static_cast<double>(time - predicted) * 1e-9;
}

bool timeNow(XrTime& out, double& seconds) {
	LARGE_INTEGER qpc;
	QueryPerformanceCounter(&qpc);
	seconds = static_cast<double>(qpc.QuadPart) * g.secondsPerTick;
	if (g.timeExtension && g.next.qpcToTime && XR_SUCCEEDED(g.next.qpcToTime(g.instance, &qpc, &out)) && out > 0) return true;
	const XrTime predicted = g.waitPredicted.load(std::memory_order_relaxed);
	if (predicted == 0) return false;
	const double period = static_cast<double>(g.waitPeriod.load(std::memory_order_relaxed)) * 1e-9;
	out = predicted + static_cast<XrTime>((seconds - g.waitSeconds.load(std::memory_order_relaxed) - period) * 1e9);
	return out > 0;
}

SpaceKind kindOf(XrSpace space) {
	std::lock_guard lock(g.spaceMutex);
	const auto it = g.spaces.find(space);
	return it == g.spaces.end() ? SpaceKind::Other : it->second;
}

SpaceKind kindOfReference(XrReferenceSpaceType type) {
	switch (static_cast<int>(type)) {
	case XR_REFERENCE_SPACE_TYPE_VIEW:
	case 1000121000: // XR_REFERENCE_SPACE_TYPE_COMBINED_EYE_VARJO
		return SpaceKind::View;
	case XR_REFERENCE_SPACE_TYPE_LOCAL:
	case XR_REFERENCE_SPACE_TYPE_STAGE:
	case 1000038000: // XR_REFERENCE_SPACE_TYPE_UNBOUNDED_MSFT
	case 1000426000: // XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR(_EXT)
		return SpaceKind::World;
	default:
		return SpaceKind::Other;
	}
}

constexpr XrSpaceLocationFlags kPoseValid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;

// Pose of the layer's tracking space in an application's world space. Reference spaces only move
// against each other when the user re-centres, so the result is reused for a short while.
bool baseFromLayer(XrSpace base, XrTime time, Pose& out) {
	const double now = secondsNow();
	{
		std::lock_guard lock(g.spaceMutex);
		const auto it = g.baseCache.find(base);
		if (it != g.baseCache.end() && it->second.stamp >= 0 && now - it->second.stamp < 0.1) {
			out = it->second.baseFromLayer;
			return true;
		}
	}
	XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
	if (XR_FAILED(g.next.locateSpace(g.baseSpace, base, time, &location))) return false;
	if ((location.locationFlags & kPoseValid) != kPoseValid || !usable(location.pose)) return false;
	out = toPose(location.pose);
	std::lock_guard lock(g.spaceMutex);
	g.baseCache[base] = {out, now};
	return true;
}

// The correction for a display time; computed on first use, then shared (see FrameEntry).
FrameEntry frameEntry(XrTime time, bool* cached = nullptr) {
	FrameEntry entry;
	entry.time = time;
	Service* service = g.live.load(std::memory_order_acquire);
	std::lock_guard lock(g.frameMutex);
	for (const FrameEntry& e : g.ring)
		if (e.time == time && time != 0) {
			if (cached) *cached = true;
			return e;
		}
	if (cached) *cached = false;
	if (service) {
		// The raw headset pose at that time, for the pose modifier.
		Pose hmd;
		bool haveHmd = false;
		XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
		if (XR_SUCCEEDED(g.next.locateSpace(g.viewSpace, g.baseSpace, time, &location)) &&
		    (location.locationFlags & kPoseValid) == kPoseValid && usable(location.pose)) {
			hmd = toPose(location.pose);
			haveHmd = true;
		}
		// Without a headset pose there is nothing to hand out a correction for.
		entry.valid = haveHmd && service->xrCorrection(toSeconds(time), &hmd, entry.c);
	}
	g.ring[g.ringNext] = entry;
	g.ringNext = (g.ringNext + 1) % std::size(g.ring);
	return entry;
}

// ---------------------------------------------------------------- service hosting

// The SteamVR driver and this layer share the control channel, which makes the tools work with
// both - and lets each see the other. If the driver (or the layer in another program) is serving
// already, this one stays out of the way: a pose must never be compensated twice.
bool otherBackendAlive() {
	HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, kControlMappingName);
	if (!mapping) return false;
	bool alive = false;
	if (const auto* block = static_cast<const ControlBlock*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(ControlBlock)))) {
		MEMORY_BASIC_INFORMATION info{};
		if (VirtualQuery(block, &info, sizeof(info)) && info.RegionSize >= sizeof(ControlBlock) && block->magic == kProtocolMagic &&
		    block->driverPid != 0 && block->driverPid != GetCurrentProcessId()) {
			if (HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, block->driverPid)) {
				const bool processRuns = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
				CloseHandle(process);
				if (processRuns) {
					// A recycled process id would fool the check above; a live server keeps publishing.
					const uint64_t before = block->status.statusCounter;
					Sleep(200);
					alive = block->status.statusCounter != before;
				}
			}
		}
		UnmapViewOfFile(block);
	}
	CloseHandle(mapping);
	return alive;
}

bool sampleHmd(Kinematics& out) {
	std::lock_guard lock(g.sampleMutex);
	if (!g.sampling || !g.running.load(std::memory_order_relaxed)) return false;
	XrTime time = 0;
	double seconds = 0;
	if (!timeNow(time, seconds)) return false;
	XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
	if (XR_FAILED(g.next.locateSpace(g.viewSpace, g.baseSpace, time, &location))) return false;
	if ((location.locationFlags & kPoseValid) != kPoseValid || !usable(location.pose)) return false;
	out = Kinematics{};
	out.pose = toPose(location.pose);
	out.time = seconds;
	return true;
}

// Text that changes when the user redoes room setup, so that a reference pose locked in the old room is not
// trusted blindly. Only STAGE is tied to the room: its play area size, and on SteamVR the room setup SteamVR
// itself stores (universe and standing origin). LOCAL moves with every re-centre and says nothing.
std::string roomSetupOf(XrSession session) {
	if (g.baseType != XR_REFERENCE_SPACE_TYPE_STAGE) return {};
	std::string text = "stage";
	XrExtent2Df bounds{};
	if (g.next.getReferenceSpaceBoundsRect &&
	    g.next.getReferenceSpaceBoundsRect(session, XR_REFERENCE_SPACE_TYPE_STAGE, &bounds) == XR_SUCCESS && bounds.width > 0 &&
	    bounds.height > 0)
		text += ":" + std::to_string(static_cast<int>(bounds.width * 100.0f + 0.5f)) + "x" +
		        std::to_string(static_cast<int>(bounds.height * 100.0f + 0.5f));
	if (g.runtimeName.find("SteamVR") != std::string::npos) {
		const std::string steam = roomSetupFingerprint(0);
		if (!steam.empty()) text += "|" + steam;
	}
	return text == "stage" ? std::string() : text;
}

void startService(XrSession session, XrSystemId systemId) {
	// Our own spaces, created below the layer: what they report is never compensated.
	XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	info.poseInReferenceSpace.orientation.w = 1.0f;
	info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
	if (XR_FAILED(g.next.createReferenceSpace(session, &info, &g.viewSpace))) {
		LOG_WARN("Could not create the view space; staying passive");
		g.viewSpace = XR_NULL_HANDLE;
		return;
	}
	// STAGE keeps its origin when the user re-centres; LOCAL is the fallback every runtime has.
	g.baseType = XR_REFERENCE_SPACE_TYPE_LOCAL;
	XrReferenceSpaceType types[32];
	uint32_t count = 0;
	if (g.next.enumerateReferenceSpaces && XR_SUCCEEDED(g.next.enumerateReferenceSpaces(session, 32, &count, types)))
		for (uint32_t i = 0; i < count && i < 32; ++i)
			if (types[i] == XR_REFERENCE_SPACE_TYPE_STAGE) g.baseType = XR_REFERENCE_SPACE_TYPE_STAGE;
	info.referenceSpaceType = g.baseType;
	if (XR_FAILED(g.next.createReferenceSpace(session, &info, &g.baseSpace))) {
		info.referenceSpaceType = g.baseType = XR_REFERENCE_SPACE_TYPE_LOCAL;
		if (XR_FAILED(g.next.createReferenceSpace(session, &info, &g.baseSpace))) {
			LOG_WARN("Could not create a tracking space; staying passive");
			g.next.destroySpace(g.viewSpace);
			g.viewSpace = g.baseSpace = XR_NULL_HANDLE;
			return;
		}
	}

	std::string systemName = "OpenXR headset";
	if (g.next.getSystemProperties) {
		XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
		if (XR_SUCCEEDED(g.next.getSystemProperties(g.instance, systemId, &properties)) && properties.systemName[0])
			systemName.assign(properties.systemName, strnlen(properties.systemName, sizeof(properties.systemName)));
	}
	LOG_INFO("Session in \"%s\": headset \"%s\", tracking space %s, time conversion %s", g.appName.c_str(), systemName.c_str(),
	         g.baseType == XR_REFERENCE_SPACE_TYPE_STAGE ? "STAGE" : "LOCAL", g.timeExtension ? "exact" : "estimated");
	if (!g.timeExtension)
		LOG_WARN("The runtime lacks %s: times are estimated, which costs calibration accuracy", kTimeExtension);

	if (otherBackendAlive()) {
		LOG_WARN("Another OVRMC backend is already serving (the SteamVR driver, or this layer in another program). "
		         "This program is not compensated by the layer.");
		return;
	}

	g.roomSetup = roomSetupOf(session);
	LOG_INFO("Room setup: %s", g.roomSetup.empty() ? "(not known to this runtime)" : g.roomSetup.c_str());
	auto service = std::make_unique<Service>();
	Service::XrBackend backend;
	backend.sampleHmd = &sampleHmd;
	backend.roomSetup = [] { return g.roomSetup; };
	service->setXrBackend(std::move(backend));
	const bool enabled = service->loadSettings();
	service->addDevice(0, 1 /* vr::TrackedDeviceClass_HMD */, systemName);
	if (!enabled) LOG_INFO("Disabled in the configuration ([startup] enabled=0): poses pass through");
	{
		std::lock_guard lock(g.sampleMutex);
		g.sampling = true;
	}
	service->start(enabled);
	g.service = std::move(service);
	g.live.store(g.service.get(), std::memory_order_release);
}

void stopService() {
	g.live.store(nullptr, std::memory_order_release);
	{
		std::lock_guard lock(g.sampleMutex);
		g.sampling = false;
	}
	if (g.service) {
		g.service->stop(); // stops compensating, joins the service thread
		detail::shutdownSound();
		g.service.reset();
	}
	if (g.viewSpace != XR_NULL_HANDLE) g.next.destroySpace(g.viewSpace);
	if (g.baseSpace != XR_NULL_HANDLE) g.next.destroySpace(g.baseSpace);
	g.viewSpace = g.baseSpace = XR_NULL_HANDLE;
	{
		std::lock_guard lock(g.spaceMutex);
		g.spaces.clear();
		g.baseCache.clear();
	}
	{
		std::lock_guard lock(g.frameMutex);
		for (FrameEntry& e : g.ring) e = FrameEntry{};
		g.lastViews = FrameEntry{};
	}
	g.running.store(false);
	g.waitPredicted.store(0);
}

// Guards for the hooks: C++ exceptions end here, and a session that is not ours is left alone.
#define OXRMC_GUARD_BEGIN try {
#define OXRMC_GUARD_END(fallback)                                    \
	}                                                                \
	catch (const std::exception& e) {                                \
		LOG_ERROR("%s: %s", __func__, e.what());                     \
		return fallback;                                             \
	}                                                                \
	catch (...) {                                                    \
		LOG_ERROR("%s: unknown exception", __func__);                \
		return fallback;                                             \
	}

// ---------------------------------------------------------------- hooks: session

XrResult XRAPI_CALL hookCreateSession(XrInstance instance, const XrSessionCreateInfo* createInfo, XrSession* session) {
	const XrResult result = g.next.createSession(instance, createInfo, session);
	if (XR_FAILED(result) || !session || !createInfo) return result;
	OXRMC_GUARD_BEGIN
	std::lock_guard lock(g.instanceMutex);
	if (instance == g.instance && g.session.load() == XR_NULL_HANDLE) {
		startService(*session, createInfo->systemId);
		g.session.store(*session);
	}
	OXRMC_GUARD_END(result)
	return result;
}

XrResult XRAPI_CALL hookDestroySession(XrSession session) {
	try {
		std::lock_guard lock(g.instanceMutex);
		if (session == g.session.load()) {
			LOG_INFO("Session ends");
			stopService();
			g.session.store(XR_NULL_HANDLE);
		}
	} catch (...) {
	}
	return g.next.destroySession(session);
}

XrResult XRAPI_CALL hookBeginSession(XrSession session, const XrSessionBeginInfo* beginInfo) {
	const XrResult result = g.next.beginSession(session, beginInfo);
	if (XR_SUCCEEDED(result) && session == g.session.load()) g.running.store(true);
	return result;
}

XrResult XRAPI_CALL hookEndSession(XrSession session) {
	if (session == g.session.load()) {
		std::lock_guard lock(g.sampleMutex); // no sample may be in flight when the session stops
		g.running.store(false);
	}
	return g.next.endSession(session);
}

XrResult XRAPI_CALL hookPollEvent(XrInstance instance, XrEventDataBuffer* eventData) {
	const XrResult result = g.next.pollEvent(instance, eventData);
	if (result != XR_SUCCESS || !eventData) return result;
	OXRMC_GUARD_BEGIN
	if (eventData->type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
		const auto* change = reinterpret_cast<const XrEventDataReferenceSpaceChangePending*>(eventData);
		if (change->session == g.session.load()) {
			{
				std::lock_guard lock(g.spaceMutex);
				g.baseCache.clear();
			}
			if (change->referenceSpaceType == g.baseType) {
				LOG_INFO("The runtime moves the origin of our tracking space (re-centre)");
				if (Service* service = g.live.load(std::memory_order_acquire))
					service->xrOriginChanged(change->poseValid == XR_TRUE && usable(change->poseInPreviousSpace),
					                         toPose(change->poseInPreviousSpace));
			}
		}
	}
	OXRMC_GUARD_END(result)
	return result;
}

// ---------------------------------------------------------------- hooks: spaces

XrResult XRAPI_CALL hookCreateReferenceSpace(XrSession session, const XrReferenceSpaceCreateInfo* createInfo, XrSpace* space) {
	const XrResult result = g.next.createReferenceSpace(session, createInfo, space);
	if (XR_FAILED(result) || !space || !createInfo || session != g.session.load()) return result;
	OXRMC_GUARD_BEGIN
	std::lock_guard lock(g.spaceMutex);
	g.spaces[*space] = kindOfReference(createInfo->referenceSpaceType);
	OXRMC_GUARD_END(result)
	return result;
}

XrResult XRAPI_CALL hookCreateActionSpace(XrSession session, const XrActionSpaceCreateInfo* createInfo, XrSpace* space) {
	const XrResult result = g.next.createActionSpace(session, createInfo, space);
	if (XR_FAILED(result) || !space || session != g.session.load()) return result;
	OXRMC_GUARD_BEGIN
	std::lock_guard lock(g.spaceMutex);
	g.spaces[*space] = SpaceKind::Action;
	OXRMC_GUARD_END(result)
	return result;
}

XrResult XRAPI_CALL hookDestroySpace(XrSpace space) {
	try {
		std::lock_guard lock(g.spaceMutex);
		g.spaces.erase(space);
		g.baseCache.erase(space);
	} catch (...) {
	}
	return g.next.destroySpace(space);
}

// ---------------------------------------------------------------- hooks: poses

XrResult XRAPI_CALL hookLocateSpace(XrSpace space, XrSpace baseSpace, XrTime time, XrSpaceLocation* location) {
	const XrResult result = g.next.locateSpace(space, baseSpace, time, location);
	if (XR_FAILED(result) || !location) return result;
	Service* service = g.live.load(std::memory_order_acquire);
	if (!service) return result;
	OXRMC_GUARD_BEGIN
	if (!(location->locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) || !usable(location->pose)) return result;
	const SpaceKind kind = kindOf(space), baseKind = kindOf(baseSpace);
	const bool controllers = service->xrCompensateControllers();
	const auto isDevice = [controllers](SpaceKind k) { return k == SpaceKind::View || (k == SpaceKind::Action && controllers); };

	const bool forward = isDevice(kind) && baseKind == SpaceKind::World;
	const bool backward = kind == SpaceKind::World && isDevice(baseKind);
	if (!forward && !backward) return result;
	const SpaceKind device = forward ? kind : baseKind;
	const XrSpace world = forward ? baseSpace : space;

	Correction c;
	if (device == SpaceKind::View) {
		const FrameEntry entry = frameEntry(time);
		if (!entry.valid) return result;
		c = entry.c;
	} else if (!service->xrCorrection(toSeconds(time), nullptr, c)) {
		return result;
	}
	Pose fromLayer;
	if (!baseFromLayer(world, time, fromLayer)) return result;
	const Pose delta = deltaInBase(fromLayer, c.delta);

	if (backward) {
		location->pose = compensateInverse(delta, location->pose);
		return result;
	}
	const Pose raw = toPose(location->pose);
	location->pose = compensate(delta, location->pose);
	for (auto* chain = static_cast<XrBaseOutStructure*>(location->next); chain; chain = chain->next) {
		if (chain->type != XR_TYPE_SPACE_VELOCITY) continue;
		auto* velocity = reinterpret_cast<XrSpaceVelocity*>(chain);
		compensateVelocity(fromLayer, c, raw, service->xrZeroVelocities(),
		                   (velocity->velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) ? &velocity->linearVelocity : nullptr,
		                   (velocity->velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT) ? &velocity->angularVelocity : nullptr);
		break;
	}
	OXRMC_GUARD_END(result)
	return result;
}

XrResult XRAPI_CALL hookLocateViews(XrSession session, const XrViewLocateInfo* viewLocateInfo, XrViewState* viewState,
                                    uint32_t viewCapacityInput, uint32_t* viewCountOutput, XrView* views) {
	const XrResult result = g.next.locateViews(session, viewLocateInfo, viewState, viewCapacityInput, viewCountOutput, views);
	if (XR_FAILED(result) || !viewLocateInfo || !viewState || !views || !viewCountOutput || viewCapacityInput == 0) return result;
	if (session != g.session.load() || !g.live.load(std::memory_order_acquire)) return result;
	OXRMC_GUARD_BEGIN
	if (kindOf(viewLocateInfo->space) != SpaceKind::World) return result;
	FrameEntry used;
	used.time = viewLocateInfo->displayTime;
	const uint32_t count = *viewCountOutput < viewCapacityInput ? *viewCountOutput : viewCapacityInput;
	if (viewState->viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) {
		const FrameEntry entry = frameEntry(viewLocateInfo->displayTime);
		Pose fromLayer;
		if (entry.valid && baseFromLayer(viewLocateInfo->space, viewLocateInfo->displayTime, fromLayer)) {
			const Pose delta = deltaInBase(fromLayer, entry.c.delta);
			for (uint32_t i = 0; i < count; ++i)
				if (usable(views[i].pose)) views[i].pose = compensate(delta, views[i].pose);
			used = entry;
		}
	}
	std::lock_guard lock(g.frameMutex);
	g.lastViews = used;
	OXRMC_GUARD_END(result)
	return result;
}

XrResult XRAPI_CALL hookWaitFrame(XrSession session, const XrFrameWaitInfo* frameWaitInfo, XrFrameState* frameState) {
	const XrResult result = g.next.waitFrame(session, frameWaitInfo, frameState);
	if (XR_SUCCEEDED(result) && frameState && session == g.session.load()) {
		g.waitSeconds.store(secondsNow(), std::memory_order_relaxed);
		g.waitPeriod.store(frameState->predictedDisplayPeriod, std::memory_order_relaxed);
		g.waitPredicted.store(frameState->predictedDisplayTime, std::memory_order_relaxed);
	}
	return result;
}

// Storage for the layers we rewrite; lives until the next xrEndFrame of the thread.
struct FrameCopies {
	std::vector<const XrCompositionLayerBaseHeader*> layers;
	std::deque<XrCompositionLayerProjection> projections;
	std::deque<std::vector<XrCompositionLayerProjectionView>> views;
	std::deque<XrCompositionLayerQuad> quads;
	std::deque<XrCompositionLayerCylinderKHR> cylinders;
	std::deque<XrCompositionLayerEquirectKHR> equirects;
	std::deque<XrCompositionLayerEquirect2KHR> equirects2;
	std::deque<XrCompositionLayerCubeKHR> cubes;
	void clear() {
		layers.clear();
		projections.clear();
		views.clear();
		quads.clear();
		cylinders.clear();
		equirects.clear();
		equirects2.clear();
		cubes.clear();
	}
};

XrResult XRAPI_CALL hookEndFrame(XrSession session, const XrFrameEndInfo* frameEndInfo) {
	if (!frameEndInfo || frameEndInfo->layerCount == 0 || !frameEndInfo->layers || session != g.session.load() ||
	    !g.live.load(std::memory_order_acquire))
		return g.next.endFrame(session, frameEndInfo);
	thread_local FrameCopies copies;
	bool changed = false;
	XrFrameEndInfo info = *frameEndInfo;
	try {
		copies.clear();
		const XrTime time = frameEndInfo->displayTime;

		// What the game rendered with: the entry of this display time, else what its latest xrLocateViews
		// used (some engines locate for a slightly different time than they submit for).
		bool cached = false;
		FrameEntry frame = frameEntry(time, &cached);
		FrameEntry viewsEntry = frame;
		if (!cached) {
			std::lock_guard lock(g.frameMutex);
			const XrTime gap = g.lastViews.time > time ? g.lastViews.time - time : time - g.lastViews.time;
			if (g.lastViews.time != 0 && gap < 100'000'000) viewsEntry = g.lastViews;
		}

		const auto deltaFor = [time](XrSpace space, const FrameEntry& entry, Pose& delta) {
			if (!entry.valid || kindOf(space) != SpaceKind::World) return false;
			Pose fromLayer;
			if (!baseFromLayer(space, time, fromLayer)) return false;
			delta = deltaInBase(fromLayer, entry.c.delta);
			return true;
		};

		copies.layers.reserve(frameEndInfo->layerCount);
		for (uint32_t i = 0; i < frameEndInfo->layerCount; ++i) {
			const XrCompositionLayerBaseHeader* layer = frameEndInfo->layers[i];
			copies.layers.push_back(layer);
			if (!layer) continue;
			Pose delta;
			switch (static_cast<int>(layer->type)) {
			case XR_TYPE_COMPOSITION_LAYER_PROJECTION: {
				const auto* in = reinterpret_cast<const XrCompositionLayerProjection*>(layer);
				if (!in->views || in->viewCount == 0 || !deltaFor(in->space, viewsEntry, delta)) break;
				auto& views = copies.views.emplace_back(in->views, in->views + in->viewCount);
				for (auto& view : views)
					if (usable(view.pose)) view.pose = restore(delta, view.pose);
				auto& out = copies.projections.emplace_back(*in);
				out.views = views.data();
				copies.layers.back() = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&out);
				changed = true;
				break;
			}
			case XR_TYPE_COMPOSITION_LAYER_QUAD: {
				const auto* in = reinterpret_cast<const XrCompositionLayerQuad*>(layer);
				if (!usable(in->pose) || !deltaFor(in->space, frame, delta)) break;
				auto& out = copies.quads.emplace_back(*in);
				out.pose = restore(delta, in->pose);
				copies.layers.back() = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&out);
				changed = true;
				break;
			}
			case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: {
				const auto* in = reinterpret_cast<const XrCompositionLayerCylinderKHR*>(layer);
				if (!usable(in->pose) || !deltaFor(in->space, frame, delta)) break;
				auto& out = copies.cylinders.emplace_back(*in);
				out.pose = restore(delta, in->pose);
				copies.layers.back() = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&out);
				changed = true;
				break;
			}
			case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR: {
				const auto* in = reinterpret_cast<const XrCompositionLayerEquirectKHR*>(layer);
				if (!usable(in->pose) || !deltaFor(in->space, frame, delta)) break;
				auto& out = copies.equirects.emplace_back(*in);
				out.pose = restore(delta, in->pose);
				copies.layers.back() = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&out);
				changed = true;
				break;
			}
			case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: {
				const auto* in = reinterpret_cast<const XrCompositionLayerEquirect2KHR*>(layer);
				if (!usable(in->pose) || !deltaFor(in->space, frame, delta)) break;
				auto& out = copies.equirects2.emplace_back(*in);
				out.pose = restore(delta, in->pose);
				copies.layers.back() = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&out);
				changed = true;
				break;
			}
			case XR_TYPE_COMPOSITION_LAYER_CUBE_KHR: {
				const auto* in = reinterpret_cast<const XrCompositionLayerCubeKHR*>(layer);
				if (!deltaFor(in->space, frame, delta)) break;
				auto& out = copies.cubes.emplace_back(*in);
				XrPosef pose{in->orientation, {0, 0, 0}};
				if (!usable(pose)) {
					copies.cubes.pop_back();
					break;
				}
				out.orientation = restore(Pose{{}, delta.q}, pose).orientation;
				copies.layers.back() = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&out);
				changed = true;
				break;
			}
			default:
				break; // layers without a pose, or of a kind we do not know: as submitted
			}
		}
		info.layers = copies.layers.data();
	} catch (...) {
		changed = false; // never lose a frame over this
	}
	return g.next.endFrame(session, changed ? &info : frameEndInfo);
}

// ---------------------------------------------------------------- instance

struct HookEntry {
	const char* name;
	PFN_xrVoidFunction hook;
	PFN_xrVoidFunction* next;
	bool required;
};

#define OXRMC_HOOK(name, member, required)                                                             \
	{"xr" #name, reinterpret_cast<PFN_xrVoidFunction>(&hook##name), reinterpret_cast<PFN_xrVoidFunction*>(&g.next.member), required}
#define OXRMC_NEXT(name, member, required) {"xr" #name, nullptr, reinterpret_cast<PFN_xrVoidFunction*>(&g.next.member), required}

XrResult XRAPI_CALL hookDestroyInstance(XrInstance instance);

const HookEntry kHooks[] = {
	OXRMC_HOOK(DestroyInstance, destroyInstance, true),
	OXRMC_HOOK(CreateSession, createSession, true),
	OXRMC_HOOK(DestroySession, destroySession, true),
	OXRMC_HOOK(BeginSession, beginSession, true),
	OXRMC_HOOK(EndSession, endSession, true),
	OXRMC_HOOK(PollEvent, pollEvent, true),
	OXRMC_HOOK(CreateReferenceSpace, createReferenceSpace, true),
	OXRMC_HOOK(CreateActionSpace, createActionSpace, true),
	OXRMC_HOOK(DestroySpace, destroySpace, true),
	OXRMC_HOOK(LocateSpace, locateSpace, true),
	OXRMC_HOOK(LocateViews, locateViews, true),
	OXRMC_HOOK(WaitFrame, waitFrame, true),
	OXRMC_HOOK(EndFrame, endFrame, true),
	OXRMC_NEXT(GetInstanceProperties, getInstanceProperties, false),
	OXRMC_NEXT(GetSystemProperties, getSystemProperties, false),
	OXRMC_NEXT(EnumerateReferenceSpaces, enumerateReferenceSpaces, false),
	OXRMC_NEXT(GetReferenceSpaceBoundsRect, getReferenceSpaceBoundsRect, false),
	OXRMC_NEXT(ConvertWin32PerformanceCounterToTimeKHR, qpcToTime, false),
	OXRMC_NEXT(ConvertTimeToWin32PerformanceCounterKHR, timeToQpc, false),
};

XrResult XRAPI_CALL hookDestroyInstance(XrInstance instance) {
	PFN_xrDestroyInstance destroy = g.next.destroyInstance;
	try {
		std::lock_guard lock(g.instanceMutex);
		if (instance == g.instance) {
			if (g.session.load() != XR_NULL_HANDLE) {
				stopService();
				g.session.store(XR_NULL_HANDLE);
			}
			LOG_INFO("Instance destroyed");
			logClose();
			g.instance = XR_NULL_HANDLE;
		}
	} catch (...) {
	}
	return destroy(instance);
}

XrResult XRAPI_CALL layerGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
	if (!name || !function) return XR_ERROR_VALIDATION_FAILURE;
	PFN_xrGetInstanceProcAddr next = nullptr;
	bool ours = false;
	{
		std::lock_guard lock(g.instanceMutex);
		if (instance == g.instance && instance != XR_NULL_HANDLE) {
			next = g.next.getInstanceProcAddr;
			ours = true;
		} else {
			const auto it = g.otherInstances.find(instance);
			if (it != g.otherInstances.end()) next = it->second;
		}
	}
	if (!next) return XR_ERROR_HANDLE_INVALID;
	const XrResult result = next(instance, name, function);
	if (XR_FAILED(result) || !ours) return result;
	if (std::strcmp(name, "xrGetInstanceProcAddr") == 0) {
		*function = reinterpret_cast<PFN_xrVoidFunction>(&layerGetInstanceProcAddr);
		return result;
	}
	for (const HookEntry& hook : kHooks)
		if (hook.hook && std::strcmp(name, hook.name) == 0) {
			*function = hook.hook;
			break;
		}
	return result;
}

std::string executableName() {
	wchar_t path[MAX_PATH * 2] = L"";
	GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path) - 1));
	const wchar_t* file = wcsrchr(path, L'\\');
	file = file ? file + 1 : path;
	char narrow[MAX_PATH * 2] = "";
	WideCharToMultiByte(CP_UTF8, 0, file, -1, narrow, sizeof(narrow) - 1, nullptr, nullptr);
	return narrow;
}

XrResult XRAPI_CALL layerCreateApiLayerInstance(const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo* layerInfo, XrInstance* instance) {
	if (!info || !instance || !layerInfo || layerInfo->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO ||
	    !layerInfo->nextInfo || layerInfo->nextInfo->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO ||
	    !layerInfo->nextInfo->nextCreateApiLayerInstance || !layerInfo->nextInfo->nextGetInstanceProcAddr)
		return XR_ERROR_INITIALIZATION_FAILED;

	XrApiLayerCreateInfo chain = *layerInfo;
	chain.nextInfo = layerInfo->nextInfo->next;
	const PFN_xrCreateApiLayerInstance nextCreate = layerInfo->nextInfo->nextCreateApiLayerInstance;
	const PFN_xrGetInstanceProcAddr nextProcAddr = layerInfo->nextInfo->nextGetInstanceProcAddr;

	// Ask for the time conversion as well: calibration wants the headset pose at a known moment.
	bool timeExtension = false;
	XrResult result = XR_ERROR_RUNTIME_FAILURE;
	bool created = false;
	try {
		std::vector<const char*> extensions(info->enabledExtensionNames, info->enabledExtensionNames + info->enabledExtensionCount);
		bool requested = false;
		for (const char* e : extensions)
			if (e && std::strcmp(e, kTimeExtension) == 0) requested = true;
		if (requested) {
			timeExtension = true;
		} else {
			extensions.push_back(kTimeExtension);
			XrInstanceCreateInfo modified = *info;
			modified.enabledExtensionNames = extensions.data();
			modified.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
			result = nextCreate(&modified, &chain, instance);
			created = XR_SUCCEEDED(result);
			timeExtension = created;
		}
	} catch (...) {
	}
	if (!created) {
		result = nextCreate(info, &chain, instance);
		if (XR_FAILED(result)) return result;
	}

	try {
		std::lock_guard lock(g.instanceMutex);
		if (g.instance != XR_NULL_HANDLE) {
			// A second instance at the same time: served by the runtime directly.
			g.otherInstances[*instance] = nextProcAddr;
			return result;
		}
		LARGE_INTEGER frequency;
		QueryPerformanceFrequency(&frequency);
		g.secondsPerTick = 1.0 / static_cast<double>(frequency.QuadPart);

		Next next;
		next.getInstanceProcAddr = nextProcAddr;
		g.next = next;
		bool complete = true;
		for (const HookEntry& hook : kHooks) {
			PFN_xrVoidFunction function = nullptr;
			if (XR_FAILED(nextProcAddr(*instance, hook.name, &function))) function = nullptr;
			*hook.next = function;
			if (!function && hook.required) complete = false;
		}
		if (!complete) {
			g.otherInstances[*instance] = nextProcAddr; // incomplete runtime: stay out of it
			return result;
		}
		g.instance = *instance;
		g.timeExtension = timeExtension && g.next.qpcToTime && g.next.timeToQpc;
		g.appName = executableName();
		g.runtimeName = "unknown runtime";
		if (g.next.getInstanceProperties) {
			XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
			if (XR_SUCCEEDED(g.next.getInstanceProperties(*instance, &properties)))
				g.runtimeName.assign(properties.runtimeName, strnlen(properties.runtimeName, sizeof(properties.runtimeName)));
		}
		setConfigNames(kXrConfigDirName, kXrConfigFileName);
		logOpen((configDirectory() / L"layer.log").wstring());
		LOG_INFO("OXRMC AutoCal layer %s in %s (application \"%s\"), runtime \"%s\"", kVersion, g.appName.c_str(), info->applicationInfo.applicationName, g.runtimeName.c_str());
	} catch (...) {
	}
	return result;
}

} // namespace
} // namespace ovrmc::xr

extern "C" {

// Entry point named in the layer's manifest; called by the OpenXR loader.
__declspec(dllexport) XrResult XRAPI_CALL xrNegotiateLoaderApiLayerInterface(const XrNegotiateLoaderInfo* loaderInfo, const char* layerName,
                                                                               XrNegotiateApiLayerRequest* apiLayerRequest) {
	if (!loaderInfo || !apiLayerRequest || loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
	    loaderInfo->structVersion != XR_LOADER_INFO_STRUCT_VERSION || loaderInfo->structSize != sizeof(XrNegotiateLoaderInfo) ||
	    apiLayerRequest->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
	    apiLayerRequest->structVersion != XR_API_LAYER_INFO_STRUCT_VERSION ||
	    apiLayerRequest->structSize != sizeof(XrNegotiateApiLayerRequest))
		return XR_ERROR_INITIALIZATION_FAILED;
	if (layerName && std::strcmp(layerName, ovrmc::xr::kLayerName) != 0) return XR_ERROR_INITIALIZATION_FAILED;
	if (loaderInfo->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION ||
	    loaderInfo->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION || loaderInfo->minApiVersion > XR_CURRENT_API_VERSION ||
	    loaderInfo->maxApiVersion < XR_CURRENT_API_VERSION)
		return XR_ERROR_INITIALIZATION_FAILED;
	apiLayerRequest->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
	apiLayerRequest->layerApiVersion = XR_CURRENT_API_VERSION;
	apiLayerRequest->getInstanceProcAddr = &ovrmc::xr::layerGetInstanceProcAddr;
	apiLayerRequest->createApiLayerInstance = &ovrmc::xr::layerCreateApiLayerInstance;
	return XR_SUCCESS;
}

// For a program that knows about the layer (the setup wizard): poses located in, and layers submitted
// in, this reference space are left exactly as the runtime has them. Returns 1 on success.
__declspec(dllexport) int OxrmcAutocal_SetSpaceRaw(XrSpace space) {
	try {
		std::lock_guard lock(ovrmc::xr::g.spaceMutex);
		const auto it = ovrmc::xr::g.spaces.find(space);
		if (it == ovrmc::xr::g.spaces.end()) return 0;
		it->second = ovrmc::xr::SpaceKind::Raw;
		return 1;
	} catch (...) {
		return 0;
	}
}

} // extern "C"
