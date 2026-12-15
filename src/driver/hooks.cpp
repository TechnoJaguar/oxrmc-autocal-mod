#include "hooks.h"

#include <atomic>
#include <cstring>
#include <mutex>

#include <windows.h>
#include <MinHook.h>

#include "../shared/log.h"

namespace ovrmc {
namespace {

// vtable slot of TrackedDevicePoseUpdated; identical in IVRServerDriverHost_004, _005 and _006.
constexpr int kPoseUpdatedSlot = 1;
const char* const kKnownHostVersions[] = {"IVRServerDriverHost_004", "IVRServerDriverHost_005", "IVRServerDriverHost_006"};

using PoseUpdatedFn = void (*)(void* self, uint32_t id, const vr::DriverPose_t& pose, uint32_t size);
using GetGenericInterfaceFn = void* (*)(vr::IVRDriverContext* self, const char* version, vr::EVRInitError* error);

// Different interface versions can be served by different functions, each needing its own
// trampoline. A handful of slots covers every SteamVR build seen so far.
constexpr int kMaxSlots = 6;
struct Slot {
	void* target = nullptr;
	std::atomic<PoseUpdatedFn> original{nullptr};
};
Slot g_slots[kMaxSlots];
int g_slotCount = 0; // guarded by g_mutex
std::mutex g_mutex;

std::atomic<PoseHandler> g_handler{nullptr};
std::atomic<int> g_inFlight{0};
std::atomic<bool> g_initialized{false};
// One host interface version may be implemented by forwarding to another (also hooked) one.
// The pose must be corrected exactly once, by the outermost detour.
thread_local int t_depth = 0;

void* g_contextTarget = nullptr;
std::atomic<GetGenericInterfaceFn> g_contextOriginal{nullptr};

struct InFlight {
	InFlight() { g_inFlight.fetch_add(1, std::memory_order_acquire); }
	~InFlight() { g_inFlight.fetch_sub(1, std::memory_order_release); }
};

template <int N>
void poseUpdatedDetour(void* self, uint32_t id, const vr::DriverPose_t& pose, uint32_t size) {
	InFlight guard;
	const PoseUpdatedFn original = g_slots[N].original.load(std::memory_order_acquire);
	const PoseHandler handler = g_handler.load(std::memory_order_acquire);
	struct Depth {
		Depth() { ++t_depth; }
		~Depth() { --t_depth; }
	} depth;
	if (t_depth == 1 && handler && size == sizeof(vr::DriverPose_t) && id < vr::k_unMaxTrackedDeviceCount) {
		vr::DriverPose_t modified;
		if (handler(id, pose, modified)) {
			original(self, id, modified, size);
			return;
		}
	}
	original(self, id, pose, size);
}

const PoseUpdatedFn kDetours[kMaxSlots] = {poseUpdatedDetour<0>, poseUpdatedDetour<1>, poseUpdatedDetour<2>,
                                           poseUpdatedDetour<3>, poseUpdatedDetour<4>, poseUpdatedDetour<5>};

bool isKnownHostVersion(const char* version) {
	for (const char* known : kKnownHostVersions)
		if (std::strcmp(known, version) == 0) return true;
	return false;
}

void hookHost(void* iface, const char* version) {
	if (!iface) return;
	std::lock_guard lock(g_mutex);
	if (!g_initialized.load()) return;
	void* target = (*static_cast<void***>(iface))[kPoseUpdatedSlot];
	for (int i = 0; i < g_slotCount; ++i)
		if (g_slots[i].target == target) return; // already hooked
	if (g_slotCount >= kMaxSlots) {
		LOG_ERROR("No free hook slot for %s", version);
		return;
	}
	Slot& slot = g_slots[g_slotCount];
	void* original = nullptr;
	MH_STATUS status = MH_CreateHook(target, reinterpret_cast<void*>(kDetours[g_slotCount]), &original);
	if (status != MH_OK) {
		LOG_ERROR("MH_CreateHook failed for %s::TrackedDevicePoseUpdated: %s", version, MH_StatusToString(status));
		return;
	}
	// Publish the trampoline before the hook goes live so the detour never sees a null original.
	slot.original.store(reinterpret_cast<PoseUpdatedFn>(original), std::memory_order_release);
	slot.target = target;
	status = MH_EnableHook(target);
	if (status != MH_OK) {
		LOG_ERROR("MH_EnableHook failed for %s::TrackedDevicePoseUpdated: %s", version, MH_StatusToString(status));
		MH_RemoveHook(target);
		slot.target = nullptr;
		return;
	}
	++g_slotCount;
	LOG_INFO("Hooked %s::TrackedDevicePoseUpdated at %p (slot %d)", version, target, g_slotCount - 1);
}

// Sees every interface request of every driver loaded after us, so hosts handed out later
// (or under a version we did not request ourselves) are hooked as well.
void* getGenericInterfaceDetour(vr::IVRDriverContext* self, const char* version, vr::EVRInitError* error) {
	InFlight guard;
	void* iface = g_contextOriginal.load(std::memory_order_acquire)(self, version, error);
	if (iface && version) {
		if (isKnownHostVersion(version)) {
			hookHost(iface, version);
		} else if (std::strncmp(version, "IVRServerDriverHost_", 20) == 0) {
			static std::atomic<bool> warned{false};
			if (!warned.exchange(true))
				LOG_WARN("Unknown host interface %s requested by a driver; its poses are NOT intercepted. "
				         "This SteamVR version needs an updated OpenVR-MotionCompensation.", version);
		}
	}
	return iface;
}

} // namespace

bool installHooks(vr::IVRDriverContext* context, PoseHandler handler) {
	if (!context || !handler) return false;
	{
		std::lock_guard lock(g_mutex);
		if (g_initialized.load()) return false;
		const MH_STATUS status = MH_Initialize();
		if (status != MH_OK) {
			LOG_ERROR("MH_Initialize failed: %s", MH_StatusToString(status));
			return false;
		}
		g_handler.store(handler);
		g_initialized.store(true);

		g_contextTarget = (*reinterpret_cast<void***>(context))[0];
		void* original = nullptr;
		MH_STATUS s = MH_CreateHook(g_contextTarget, reinterpret_cast<void*>(&getGenericInterfaceDetour), &original);
		if (s == MH_OK) {
			g_contextOriginal.store(reinterpret_cast<GetGenericInterfaceFn>(original), std::memory_order_release);
			s = MH_EnableHook(g_contextTarget);
		}
		if (s != MH_OK) {
			LOG_WARN("Could not hook IVRDriverContext::GetGenericInterface (%s); only host interfaces known now are covered",
			         MH_StatusToString(s));
			g_contextTarget = nullptr;
		}
	}
	// Hook every host version this SteamVR build provides right away.
	for (const char* version : kKnownHostVersions) {
		vr::EVRInitError error = vr::VRInitError_None;
		void* iface = context->GetGenericInterface(version, &error); // goes through our detour when installed
		if (iface) hookHost(iface, version);                         // no-op if the detour already did it
		else LOG_INFO("%s not provided by this SteamVR version", version);
	}
	if (hookedHostCount() == 0) {
		LOG_ERROR("No IVRServerDriverHost interface could be hooked; motion compensation is unavailable");
		return false;
	}
	return true;
}

bool removeHooks() {
	// Stop late hookHost() calls first; they hold an in-flight count while waiting for g_mutex.
	if (!g_initialized.exchange(false)) return true;
	{
		std::lock_guard lock(g_mutex);
		g_handler.store(nullptr);
		MH_DisableHook(MH_ALL_HOOKS);
	}
	// Wait without the lock: a late hookHost() call counts as in flight while it waits for g_mutex, and
	// could never finish if we kept holding it.
	Sleep(20); // lets threads that entered a detour just before the unpatch reach the in-flight count
	// MinHook moves threads out of the patched prologue, but a thread may still be inside one of
	// our detour bodies. Give it time to leave before the DLL can be unloaded.
	for (int i = 0; i < 200 && g_inFlight.load(std::memory_order_acquire) > 0; ++i) Sleep(1);
	if (g_inFlight.load() > 0) {
		LOG_WARN("Detour still in flight at shutdown; leaving MinHook initialised");
		return false; // keep trampolines alive rather than risk a crash
	}
	std::lock_guard lock(g_mutex);
	MH_Uninitialize();
	g_slotCount = 0;
	for (auto& slot : g_slots) slot.target = nullptr;
	g_contextTarget = nullptr;
	return true;
}

int hookedHostCount() {
	std::lock_guard lock(g_mutex);
	return g_slotCount;
}

} // namespace ovrmc
