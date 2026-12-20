// Glue between the pose hook, the compensation engine and the runtime services.
//
// Threads:
//   pose hook threads  -> onPose()            lock-free except for the engine's one short lock
//   vrserver main      -> registerDevices()   (from RunFrame) reads device properties
//   service thread     -> run()               1 kHz: virtual tracker sampling, shortcuts, client
//                                             commands, watchdog, auto-activate, status, recorder
// Settings are owned by the service thread; the hook reads only atomics derived from them.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <openvr_driver.h>

#include <deque>

#include "../core/autocal.h"
#include "../core/compensator.h"
#include "../core/virtual_tracker.h"
#include "../runtime/runtime.h"

namespace ovrmc {

class Service {
public:
	Service();
	~Service();

	// Loads the configuration. Returns the master-enable flag.
	bool loadSettings();
	void start(bool hooked);
	void stop();

	// Pose hook entry point.
	bool onPose(uint32_t id, const vr::DriverPose_t& in, vr::DriverPose_t& out);
	// Called from IServerTrackedDeviceProvider::RunFrame.
	void registerDevices();

	// ---- OpenXR API layer (src/xrlayer): the same service hosted inside the game process. ----
	// There is no vrserver there: the layer announces its devices itself, asks for corrections by time
	// instead of submitting DriverPose_t, and lets the service thread sample the raw headset pose.
	struct XrBackend {
		// Raw (uncompensated) headset pose valid now, in the layer's tracking space. False if unavailable.
		std::function<bool(Kinematics&)> sampleHmd;
		// What the room setup looks like to this runtime (text that changes when it is redone); empty if unknown.
		std::function<std::string()> roomSetup;
	};
	// Call before loadSettings() / start(). Switches the SteamVR-only parts (wizard launch, marker device) off.
	void setXrBackend(XrBackend backend);
	// Replaces registerDevices(): the device with this id exists, with this OpenVR device class and name.
	void addDevice(uint32_t id, int32_t deviceClass, const std::string& serial);
	// Correction valid at 	ime (seconds, QueryPerformanceCounter clock). hmdWorld: the raw headset pose at
	// that time, for the pose modifier; nullptr for other devices. False while nothing is to be compensated.
	bool xrCorrection(double time, const Pose* hmdWorld, Correction& out);
	bool xrCompensateControllers() const { return xrControllers_.load(std::memory_order_relaxed); }
	bool xrZeroVelocities() const { return zeroVelocities_.load(std::memory_order_relaxed); }
	// The runtime moved the origin of the tracking space (recentre). newInOld: pose of the new origin in the
	// old space, if the runtime told us.
	void xrOriginChanged(bool poseValid, const Pose& newInOld);

private:
	bool xrMode_ = false;
	XrBackend xr_;
	std::atomic<bool> xrControllers_{false};
	std::atomic<bool> xrOriginDirty_{false};
	std::mutex xrOriginMutex_;
	bool xrOriginPoseValid_ = false;
	Pose xrOriginPose_;
	double xrLastSample_ = 0;
	void tickXr(double now);

	struct Device {
		bool known = false;
		int32_t deviceClass = 0;
		std::string serial;
	};

	void run();
	void applySettings();           // push settings_ into engine, hotkeys, atomics, roles
	void updateRoles();
	void handleAction(Action action, bool fast);
	void handleCommand(const Command& command);
	void handleAutocal(AutocalCommand command, bool lockReference);
	void tickAutocal(double now);
	void tickWizardLaunch(double now);
	bool calibrate();
	void setActive(bool active, const char* reason);
	void adjustStrength(double& value, bool increase, bool fast, const char* name);
	void nudgeOffset(const Vec3& localMetres, double yawDeg);
	void tickAutoActivate(double now);
	void tickWatchdog(double now);
	void publishStatus(double now);
	void say(Sound sound, const char* fmt, ...);  // message + log + audio cue
	void note(const char* fmt, ...);              // message + log

	Compensator engine_;
	Settings settings_;              // service thread only (and loadSettings before start)
	Hotkeys hotkeys_;
	Recorder recorder_;
	ControlServer control_;
	std::unique_ptr<VirtualTracker> virtualTracker_;
	Dof lastDof_{};
	bool virtualConnected_ = false;
	double virtualCheck_ = 0;
	std::string autoSerial_;
	Dof rawDof_{};                   // telemetry as read, before gain and latency correction
	std::deque<std::pair<double, Dof>> delayLine_; // telemetry waiting out a positive latency

	// automatic calibration (service thread only)
	Autocal autocal_;
	AutocalState autocalState_ = AutocalState::Idle;
	AutocalResult autocalResult_;
	double autocalLastSample_ = 0;
	std::vector<AutocalSample> autocalRecording_; // copy of the recording, for the pivot estimate and the csv dump
	Vec3 autocalPivotWorld_;
	Vec3 autocalPivot_;                           // cm: forward, down, right (x, y, z)
	bool autocalPivotValid_ = false;
	void finishAutocalRecording(bool saveRecording);
	double autocalLastLive_ = 0;
	bool autocalLiveValid_ = false;
	bool hmdReference(Pose& out) const;           // headset pose the offsets / pivot are expressed against
	bool autocalUsedProbe_ = false;
	int autocalAttempt_ = 0;                      // solves since the driver started (for the log and the wizard)
	double autocalHeadMotion_ = -1;               // metres RMS over the last 2 s, see updateAutocalHeadMotion(); < 0 = not measured
	double autocalLastHeadMotion_ = 0;
	double autocalAxisSince_[3] = {-1, -1, -1};   // yaw, roll, pitch: when the running estimate first held kAxisLearnDeg of the axis; < 0 = not yet
	static constexpr double kAxisLearnDeg = 3.0;     // peak-to-peak telemetry the estimate needs of an axis to know its gain
	static constexpr double kAxisLearnSeconds = 2.0; // ... and for how long, so that the judged two seconds are all known ones
	void updateAutocalHeadMotion();
	bool wizardLaunched_ = false;
	struct Verify {
		double start = 0, seconds = 0;
		bool haveRef = false;
		Pose ref;
		int n = 0;
		double sumPos2 = 0, maxPos = 0, sumRot2 = 0, maxRot = 0;
		Dof rigMin{}, rigMax{};
		bool haveProbeRef = false;
		Pose probeRef;
		int probeN = 0;
		double probeSumPos2 = 0, probeMaxPos = 0;
	} verify_;         // reference picked automatically when no serial is configured

	std::thread thread_;
	std::atomic<bool> running_{false};
	bool hooked_ = false;
	double startTime_ = 0;

	// device table
	std::mutex deviceMutex_;
	Device devices_[vr::k_unMaxTrackedDeviceCount];
	std::atomic<bool> devicesDirty_{false};
	std::atomic<uint64_t> seenMask_{0};   // ids that have submitted a pose
	std::atomic<uint64_t> knownMask_{0};  // ids whose properties have been read
	std::atomic<uint8_t> roles_[vr::k_unMaxTrackedDeviceCount];
	std::atomic<uint32_t> hmdId_{vr::k_unTrackedDeviceIndexInvalid};
	std::atomic<double> hmdFirstSeen_{0};
	// probe device for the automatic calibration (written by pose hook threads, read by the service thread)
	std::atomic<uint32_t> probeId_{vr::k_unTrackedDeviceIndexInvalid};
	// marker device (a virtual tracked device with an axis model, e.g. MotionPoseVirtualController)
	std::atomic<uint32_t> markerId_{vr::k_unTrackedDeviceIndexInvalid};
	std::atomic<bool> markerValid_{false};
	std::atomic<bool> markerHidden_{false};
	std::mutex markerMutex_;
	Pose markerPose_;
	void tickMarker();
	mutable std::mutex probeMutex_;
	Pose probePose_;
	double probeTime_ = 0;

	// hook-visible settings
	std::atomic<bool> enabled_{false};
	std::atomic<bool> physical_{true};
	std::atomic<bool> zeroVelocities_{false};
	std::atomic<bool> modifier_{false};

	// hook statistics
	std::atomic<uint32_t> statCalls_{0};
	std::atomic<uint64_t> statTicks_{0};
	std::atomic<uint64_t> statMaxTicks_{0};

	// service-thread state
	uint32_t refId_ = vr::k_unTrackedDeviceIndexInvalid;
	bool autoActivateDone_ = false;
	// Room setup redone since the reference pose was locked (see runtime.h, roomSetupFingerprint).
	bool roomChecked_ = false, roomChanged_ = false;
	std::string roomNow_;
	std::string currentRoomSetup();
	void checkRoomSetup(double now);
	void stampRoomSetup();
	int autoActivateRetries_ = 0;
	double lastSlowTick_ = 0;
	int lastCountdown_ = -1;
	double lastStatus_ = 0;
	char message_[128] = "";
};

} // namespace ovrmc
