// SteamVR driver entry point. The driver exposes no devices of its own; it hooks the pose
// submission path of all other drivers and rewrites the poses of compensated devices.
#include <cstring>

#include <windows.h>
#include <openvr_driver.h>

#include <atomic>
#include <memory>

#include "../runtime/runtime_internal.h"
#include "../shared/log.h"
#include "hooks.h"
#include "service.h"

namespace ovrmc {
namespace {

std::atomic<Service*> g_service{nullptr};

bool poseHandler(uint32_t id, const vr::DriverPose_t& in, vr::DriverPose_t& out) {
	Service* service = g_service.load(std::memory_order_acquire);
	return service ? service->onPose(id, in, out) : false;
}

class ServerDriver final : public vr::IServerTrackedDeviceProvider {
public:
	vr::EVRInitError Init(vr::IVRDriverContext* context) override {
		VR_INIT_SERVER_DRIVER_CONTEXT(context);
		if (service_) return vr::VRInitError_None; // already initialised
		try {
			logOpen((configDirectory() / L"driver.log").wstring());
			LOG_INFO("OpenVR-MotionCompensation redux driver starting (OVRMC AutoCal %s)", OVRMC_APP_VERSION);
			service_ = std::make_unique<Service>();
			const bool enabled = service_->loadSettings();
			g_service.store(service_.get(), std::memory_order_release);
			bool hooked = false;
			if (enabled) hooked = installHooks(context, &poseHandler);
			else LOG_INFO("Disabled in the configuration ([startup] enabled=0): no hooks installed");
			service_->start(hooked);
		} catch (const std::exception& e) {
			// Never take vrserver down: stay loaded but passive.
			LOG_ERROR("Initialisation failed: %s", e.what());
		} catch (...) {
			LOG_ERROR("Initialisation failed: unknown exception");
		}
		return vr::VRInitError_None;
	}

	void Cleanup() override {
		try {
			LOG_INFO("Shutting down");
			if (service_) service_->stop(); // stops compensating first
			const bool clean = removeHooks();
			detail::shutdownSound(); // joins the audio worker before the DLL can unload
			g_service.store(nullptr, std::memory_order_release);
			// If a detour call is still in flight it may be using the service: leak it rather than free it.
			if (clean) service_.reset();
			else (void)service_.release();
			logClose();
		} catch (...) {
		}
		VR_CLEANUP_SERVER_DRIVER_CONTEXT();
	}

	const char* const* GetInterfaceVersions() override { return vr::k_InterfaceVersions; }

	void RunFrame() override {
		try {
			if (service_) service_->registerDevices();
		} catch (...) { // never let an exception escape into vrserver
		}
	}

	bool ShouldBlockStandbyMode() override { return false; }
	void EnterStandby() override {}
	void LeaveStandby() override {}

private:
	std::unique_ptr<Service> service_;
};

ServerDriver g_serverDriver;

} // namespace
} // namespace ovrmc

extern "C" __declspec(dllexport) void* HmdDriverFactory(const char* interfaceName, int* returnCode) {
	if (std::strcmp(interfaceName, vr::IServerTrackedDeviceProvider_Version) == 0)
		return static_cast<vr::IServerTrackedDeviceProvider*>(&ovrmc::g_serverDriver);
	if (returnCode) *returnCode = vr::VRInitError_Init_InterfaceNotFound;
	return nullptr;
}
