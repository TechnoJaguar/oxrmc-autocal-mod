#include "service.h"

#include <locale.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include <windows.h>

#include "../core/stabilizer.h"
#include "../shared/log.h"
#include "pose_math.h"

namespace ovrmc {
namespace {

double g_secondsPerTick = 0;

inline uint64_t ticksNow() {
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return static_cast<uint64_t>(t.QuadPart);
}
inline double secondsNow() { return static_cast<double>(ticksNow()) * g_secondsPerTick; }

void toStatus(const Pose& pose, PoseStatus& out) {
	out.p[0] = pose.p.x; out.p[1] = pose.p.y; out.p[2] = pose.p.z;
	out.q[0] = pose.q.w; out.q[1] = pose.q.x; out.q[2] = pose.q.y; out.q[3] = pose.q.z;
}

const char* trackerTypeName(TrackerType type) {
	switch (type) {
	case TrackerType::Physical: return "physical tracker";
	case TrackerType::Yaw: return "Yaw VR";
	case TrackerType::Srs: return "Sim Racing Studio";
	case TrackerType::FlyPt: return "SimHub / FlyPT Mover";
	case TrackerType::RotoVr: return "Roto VR";
	}
	return "unknown";
}

} // namespace

Service::Service() {
	LARGE_INTEGER f;
	QueryPerformanceFrequency(&f);
	g_secondsPerTick = 1.0 / static_cast<double>(f.QuadPart);
	for (auto& role : roles_) role.store(static_cast<uint8_t>(DeviceRole::None));
	settings_ = defaultSettings();
}

Service::~Service() { stop(); }

bool Service::loadSettings() {
	std::string error;
	settings_ = defaultSettings();
	if (xrMode_) {
		// No tracker on the rig and no dashboard here: start from a motion-software source.
		settings_.tracker.type = TrackerType::FlyPt;
		settings_.general.dashboardCompanion = false;
		settings_.general.driveMarker = false;
		std::error_code ec;
		const std::filesystem::path ini = configFilePath();
		if (!ini.empty() && !std::filesystem::exists(ini, ec)) saveConfig(settings_, &error);
	}
	if (!loadConfig(settings_, &error)) LOG_WARN("Could not load configuration (%s); using defaults", error.c_str());
	logSetVerbose(settings_.general.verboseLogging);
	return settings_.general.enabled;
}

void Service::start(bool hooked) {
	if (running_.exchange(true)) return;
	hooked_ = hooked;
	startTime_ = secondsNow();
	thread_ = std::thread([this] {
		try {
			run();
		} catch (const std::exception& e) {
			LOG_ERROR("Service thread stopped: %s", e.what());
		} catch (...) {
			LOG_ERROR("Service thread stopped: unknown exception");
		}
		enabled_.store(false); // without the service thread nothing may be compensated
		engine_.setActive(false);
	});
}

void Service::stop() {
	enabled_.store(false);
	if (!running_.exchange(false)) return;
	if (thread_.joinable()) thread_.join();
}

// ---------------------------------------------------------------- pose hook

bool Service::onPose(uint32_t id, const vr::DriverPose_t& in, vr::DriverPose_t& out) {
	const uint64_t bit = 1ull << id;
	if (!(seenMask_.load(std::memory_order_relaxed) & bit)) seenMask_.fetch_or(bit, std::memory_order_relaxed);
	if (!enabled_.load(std::memory_order_relaxed)) return false;
	if (id == markerId_.load(std::memory_order_relaxed) && markerHidden_.load(std::memory_order_relaxed)) {
		// Hidden: report no valid pose (and park it far away in case a client draws it regardless).
		out = in;
		out.vecPosition[0] = out.vecPosition[2] = 0;
		out.vecPosition[1] = -1000.0;
		out.poseIsValid = false;
		out.result = vr::TrackingResult_Running_OutOfRange;
		return true;
	}
	if (id == markerId_.load(std::memory_order_relaxed) && markerValid_.load(std::memory_order_relaxed)) {
		// Re-place the marker device at our reference pose (set by the service thread).
		Pose marker;
		{
			std::lock_guard lock(markerMutex_);
			marker = markerPose_;
		}
		out = in;
		out.qWorldFromDriverRotation = {1, 0, 0, 0};
		out.qRotation = fromQuat(marker.q);
		fromVec3(marker.p, out.vecPosition);
		for (int i = 0; i < 3; ++i) {
			out.vecWorldFromDriverTranslation[i] = 0;
			out.vecVelocity[i] = out.vecAcceleration[i] = 0;
			out.vecAngularVelocity[i] = out.vecAngularAcceleration[i] = 0;
		}
		out.poseTimeOffset = 0;
		out.result = vr::TrackingResult_Running_OK;
		out.poseIsValid = true;
		out.deviceIsConnected = true;
		return true;
	}
	const auto role = static_cast<DeviceRole>(roles_[id].load(std::memory_order_relaxed));
	const bool isProbe = id == probeId_.load(std::memory_order_relaxed);
	if (role == DeviceRole::None && !isProbe) return false;
	if (!in.poseIsValid || !in.deviceIsConnected || !isUsable(in)) return false;

	const uint64_t t0 = ticksNow();
	const Kinematics world = toKinematics(in, static_cast<double>(t0) * g_secondsPerTick);
	bool modified = false;
	if (isProbe) {
		std::lock_guard lock(probeMutex_);
		probePose_ = world.pose;
		probeTime_ = world.time;
		if (role == DeviceRole::None) return false;
	}

	if (role == DeviceRole::Reference) {
		if (in.result == vr::TrackingResult_Running_OK && physical_.load(std::memory_order_relaxed))
			engine_.updatePhysical(world);
	} else {
		const bool isHmd = id == hmdId_.load(std::memory_order_relaxed);
		if (isHmd) engine_.noteHmd(world);
		Correction correction;
		if (engine_.correction(world.time, correction)) {
			if (isHmd && modifier_.load(std::memory_order_relaxed)) engine_.modifyForHmd(correction, world.pose);
			out = in;
			applyCorrection(out, world, correction, zeroVelocities_.load(std::memory_order_relaxed));
			modified = true;
		}
	}

	if (role != DeviceRole::Compensated) return false; // statistics cover compensated devices only
	const uint64_t elapsed = ticksNow() - t0;
	statCalls_.fetch_add(1, std::memory_order_relaxed);
	statTicks_.fetch_add(elapsed, std::memory_order_relaxed);
	if (elapsed > statMaxTicks_.load(std::memory_order_relaxed)) statMaxTicks_.store(elapsed, std::memory_order_relaxed);
	return modified;
}

// ---------------------------------------------------------------- OpenXR layer backend

void Service::setXrBackend(XrBackend backend) {
	xr_ = std::move(backend);
	xrMode_ = true;
}

void Service::addDevice(uint32_t id, int32_t deviceClass, const std::string& serial) {
	if (id >= vr::k_unMaxTrackedDeviceCount) return;
	{
		std::lock_guard lock(deviceMutex_);
		devices_[id].known = true;
		devices_[id].deviceClass = deviceClass;
		devices_[id].serial = serial;
	}
	seenMask_.fetch_or(1ull << id, std::memory_order_relaxed);
	knownMask_.fetch_or(1ull << id, std::memory_order_relaxed);
	devicesDirty_.store(true);
}

bool Service::xrCorrection(double time, const Pose* hmdWorld, Correction& out) {
	if (!enabled_.load(std::memory_order_relaxed)) return false;
	const uint64_t t0 = ticksNow();
	if (!engine_.correction(time, out)) return false;
	if (hmdWorld) {
		if (modifier_.load(std::memory_order_relaxed)) engine_.modifyForHmd(out, *hmdWorld);
		const uint64_t elapsed = ticksNow() - t0;
		statCalls_.fetch_add(1, std::memory_order_relaxed);
		statTicks_.fetch_add(elapsed, std::memory_order_relaxed);
		if (elapsed > statMaxTicks_.load(std::memory_order_relaxed)) statMaxTicks_.store(elapsed, std::memory_order_relaxed);
	}
	return true;
}

void Service::xrOriginChanged(bool poseValid, const Pose& newInOld) {
	{
		std::lock_guard lock(xrOriginMutex_);
		xrOriginPoseValid_ = poseValid;
		xrOriginPose_ = newInOld;
	}
	xrOriginDirty_.store(true);
}

// Service thread: sample the raw headset pose (200 Hz while a calibration records or verifies, 50 Hz
// otherwise) and follow a moved tracking origin.
void Service::tickXr(double now) {
	const bool fast = autocalState_ == AutocalState::Capturing || autocalState_ == AutocalState::Verifying;
	if (xr_.sampleHmd && now - xrLastSample_ >= (fast ? 0.005 : 0.02)) {
		xrLastSample_ = now;
		Kinematics hmd;
		if (xr_.sampleHmd(hmd) && isFinite(hmd.pose.p) && isFinite(hmd.pose.q)) engine_.noteHmd(hmd);
	}
	if (!xrOriginDirty_.exchange(false)) return;
	bool poseValid;
	Pose newInOld;
	{
		std::lock_guard lock(xrOriginMutex_);
		poseValid = xrOriginPoseValid_;
		newInOld = xrOriginPose_;
	}
	TrackerSettings& t = settings_.tracker;
	if (t.loadRefPoseFromFile) {
		if (!poseValid) {
			note("The headset was re-centred: the locked reference pose may be off; re-centre compensation (CTRL+DEL)");
			return;
		}
		// Same physical place, expressed in the new space.
		t.savedRef = compose(inverse(newInOld), t.savedRef);
		t.savedRef.q = normalize(t.savedRef.q);
		engine_.configure(settings_);
		std::string error;
		saveConfig(settings_, &error);
	}
	if (!engine_.calibrated()) return;
	const bool wasActive = engine_.active();
	if (engine_.calibrate() == CalibrationResult::Ok) {
		if (wasActive) engine_.setActive(true);
		note("The headset was re-centred: reference pose updated");
	} else {
		engine_.setActive(false);
		note("The headset was re-centred: calibration lost, re-centre compensation (CTRL+DEL)");
	}
}

// ---------------------------------------------------------------- device table

void Service::registerDevices() {
	const uint64_t pending = seenMask_.load(std::memory_order_relaxed) & ~knownMask_.load(std::memory_order_relaxed);
	if (!pending) return;
	static double lastAttempt = 0; // main thread only
	const double now = secondsNow();
	if (now - lastAttempt < 0.25) return;
	lastAttempt = now;

	for (uint32_t id = 0; id < vr::k_unMaxTrackedDeviceCount; ++id) {
		if (!(pending & (1ull << id))) continue;
		// Ids that never get properties (bogus submissions) are given up on after ~30 s.
		static uint8_t attempts[vr::k_unMaxTrackedDeviceCount] = {};
		if (attempts[id] >= 120) {
			knownMask_.fetch_or(1ull << id, std::memory_order_relaxed);
			continue;
		}
		++attempts[id];
		const vr::PropertyContainerHandle_t container = vr::VRProperties()->TrackedDeviceToPropertyContainer(id);
		if (container == vr::k_ulInvalidPropertyContainer) continue;
		vr::ETrackedPropertyError error = vr::TrackedProp_Success;
		const int32_t deviceClass = vr::VRProperties()->GetInt32Property(container, vr::Prop_DeviceClass_Int32, &error);
		if (error != vr::TrackedProp_Success || deviceClass == vr::TrackedDeviceClass_Invalid) continue;
		const std::string serial = vr::VRProperties()->GetStringProperty(container, vr::Prop_SerialNumber_String, &error);
		if (error != vr::TrackedProp_Success || serial.empty()) continue; // not activated yet; retry later
		{
			std::lock_guard lock(deviceMutex_);
			devices_[id].known = true;
			devices_[id].deviceClass = deviceClass;
			devices_[id].serial = serial;
		}
		knownMask_.fetch_or(1ull << id, std::memory_order_relaxed);
		devicesDirty_.store(true);
		LOG_INFO("Device %u: class %d, serial %s", id, deviceClass, serial.c_str());
	}
}

void Service::updateRoles() {
	const bool physical = settings_.tracker.type == TrackerType::Physical;
	if (!physical || !settings_.tracker.serial.empty()) autoSerial_.clear();
	uint32_t ref = vr::k_unTrackedDeviceIndexInvalid;
	uint32_t hmd = vr::k_unTrackedDeviceIndexInvalid;
	{
		std::lock_guard lock(deviceMutex_);
		for (uint32_t id = 0; id < vr::k_unMaxTrackedDeviceCount; ++id) {
			const Device& d = devices_[id];
			if (!d.known) continue;
			if (hmd == vr::k_unTrackedDeviceIndexInvalid && d.deviceClass == vr::TrackedDeviceClass_HMD) hmd = id;
			if (!physical || ref != vr::k_unTrackedDeviceIndexInvalid) continue;
			if (settings_.tracker.serial.empty()) {
				// Automatic choice: stay with the tracker picked first, whatever registers later.
				if (d.deviceClass != vr::TrackedDeviceClass_GenericTracker) continue;
				if (d.serial.find("Virtual") != std::string::npos) continue; // not a real tracker on the rig
				if (autoSerial_.empty()) autoSerial_ = d.serial;
				if (autoSerial_ == d.serial) ref = id;
			} else if (_stricmp(settings_.tracker.serial.c_str(), d.serial.c_str()) == 0) {
				ref = id;
			}
		}
		for (uint32_t id = 0; id < vr::k_unMaxTrackedDeviceCount; ++id) {
			const Device& d = devices_[id];
			DeviceRole role = DeviceRole::None;
			if (d.known) {
				if (id == ref) role = DeviceRole::Reference;
				else if (d.deviceClass == vr::TrackedDeviceClass_HMD) role = DeviceRole::Compensated;
				else if (settings_.general.compensateControllers &&
				         (d.deviceClass == vr::TrackedDeviceClass_Controller || d.deviceClass == vr::TrackedDeviceClass_GenericTracker))
					role = DeviceRole::Compensated;
			}
			roles_[id].store(static_cast<uint8_t>(role), std::memory_order_relaxed);
		}
	}
	hmdId_.store(hmd, std::memory_order_relaxed);
	{
		uint32_t marker = vr::k_unTrackedDeviceIndexInvalid;
		if (settings_.general.driveMarker) {
			std::lock_guard lock(deviceMutex_);
			for (uint32_t id = 0; id < vr::k_unMaxTrackedDeviceCount; ++id)
				if (devices_[id].known && id != ref && devices_[id].serial.rfind("MotionPoseVirtualController", 0) == 0) marker = id;
		}
		if (marker != markerId_.load()) {
			markerValid_.store(false);
			markerId_.store(marker);
			if (marker != vr::k_unTrackedDeviceIndexInvalid) LOG_INFO("Marker device: %u (shown at the reference pose)", marker);
		}
	}
	if (hmd != vr::k_unTrackedDeviceIndexInvalid && hmdFirstSeen_.load() == 0) hmdFirstSeen_.store(secondsNow());

	if (ref != refId_) {
		// A different device feeds the reference now: the old calibration is meaningless.
		if (refId_ != vr::k_unTrackedDeviceIndexInvalid || engine_.calibrated()) {
			if (physical && engine_.calibrated()) {
				engine_.setActive(false);
				engine_.invalidateCalibration();
				note("Reference tracker changed; calibration discarded");
			}
		}
		refId_ = ref;
		if (physical && ref != vr::k_unTrackedDeviceIndexInvalid) LOG_INFO("Reference tracker is device %u", ref);
	}
}

// ---------------------------------------------------------------- settings / actions

void Service::applySettings() {
	engine_.configure(settings_);
	std::vector<std::string> errors;
	hotkeys_.configure(settings_, &errors);
	for (const auto& e : errors) LOG_WARN("Shortcut: %s", e.c_str());
	logSetVerbose(settings_.general.verboseLogging);
	physical_.store(settings_.tracker.type == TrackerType::Physical);
	xrControllers_.store(settings_.general.compensateControllers);
	zeroVelocities_.store(settings_.general.zeroVelocities);
	modifier_.store(settings_.modifier.enabled);
	markerHidden_.store(settings_.general.driveMarker && !settings_.general.showMarker);
	enabled_.store(settings_.general.enabled && hooked_);
	if (!settings_.general.enabled && engine_.active()) {
		engine_.setActive(false);
		note("Disabled in the configuration; motion compensation deactivated");
	}
	updateRoles();
}

void Service::say(Sound sound, const char* fmt, ...) {
	va_list args;
	va_start(args, fmt);
	vsnprintf(message_, sizeof(message_), fmt, args);
	va_end(args);
	LOG_INFO("%s", message_);
	if (settings_.general.audioFeedback) playSound(sound);
}

void Service::note(const char* fmt, ...) {
	va_list args;
	va_start(args, fmt);
	vsnprintf(message_, sizeof(message_), fmt, args);
	va_end(args);
	LOG_INFO("%s", message_);
}

bool Service::calibrate() {
	switch (engine_.calibrate()) {
	case CalibrationResult::Ok:
		say(Sound::Calibrated, "Calibrated (%s)", trackerTypeName(settings_.tracker.type));
		return true;
	case CalibrationResult::NoHmdPose:
		say(Sound::CalibrationFailed, "Calibration failed: no headset pose yet");
		break;
	case CalibrationResult::NoTrackerPose:
		say(Sound::CalibrationFailed, "Calibration failed: no data from the reference tracker%s",
		    refId_ == vr::k_unTrackedDeviceIndexInvalid && settings_.tracker.type == TrackerType::Physical
		        ? " (no reference device selected or found)" : "");
		break;
	case CalibrationResult::NoSavedPose:
		say(Sound::CalibrationFailed, "Calibration failed: locked reference pose is invalid");
		break;
	}
	return false;
}

void Service::setActive(bool active, const char* reason) {
	if (active == engine_.active()) return;
	if (active) {
		if (!engine_.calibrated() && !calibrate()) return;
		const double age = secondsNow() - engine_.lastReferenceTime();
		if (engine_.lastReferenceTime() == 0 || age > 1.0) {
			say(Sound::Error, "Cannot activate: no data from %s", trackerTypeName(settings_.tracker.type));
			return;
		}
		engine_.setActive(true);
		if (engine_.active()) say(Sound::Activated, "Motion compensation activated%s", reason);
		else say(Sound::Error, "Activation failed");
	} else {
		engine_.setActive(false);
		say(Sound::Deactivated, "Motion compensation deactivated%s", reason);
	}
}

void Service::adjustStrength(double& value, bool increase, bool fast, const char* name) {
	const double step = fast ? 0.25 : 0.05;
	const double before = value;
	value = std::round((value + (increase ? step : -step)) * 100.0) / 100.0;
	if (value > 1.0) value = 1.0;
	if (value < 0.0) value = 0.0;
	engine_.configure(settings_);
	const Sound sound = value == before ? (increase ? Sound::Max : Sound::Min) : (increase ? Sound::Plus : Sound::Minus);
	say(sound, "%s strength %.2f", name, value);
}

void Service::nudgeOffset(const Vec3& local, double yawDeg) {
	if (!engine_.calibrated()) {
		say(Sound::Error, "Calibrate before adjusting the reference pose");
		return;
	}
	engine_.adjustReference(local, yawDeg * kDegToRad);
	// Keep the configured COR offsets in step so that the next calibration lands on the same spot.
	TrackerSettings& t = settings_.tracker;
	const double a = t.offsetYaw * kDegToRad, c = std::cos(a), s = std::sin(a);
	const Vec3 rel{c * local.x + s * local.z, local.y, c * local.z - s * local.x};
	t.offsetForward -= rel.z * 100.0;
	t.offsetDown -= rel.y * 100.0;
	t.offsetRight += rel.x * 100.0;
	t.offsetYaw += yawDeg;
	if (t.loadRefPoseFromFile) t.savedRef = engine_.referencePose();
	engine_.configure(settings_);
	say(yawDeg > 0 || local.x + local.y - local.z > 0 ? Sound::Plus : Sound::Minus,
	    "Reference offset: forward %.1f cm, down %.1f cm, right %.1f cm, yaw %.1f deg", t.offsetForward, t.offsetDown,
	    t.offsetRight, t.offsetYaw);
}

void Service::handleAction(Action action, bool fast) {
	const double step = fast ? 0.10 : 0.01; // metres
	const double turn = fast ? 10.0 : 1.0;  // degrees
	std::string error;
	switch (action) {
	case Action::ToggleActive: setActive(!engine_.active(), ""); break;
	case Action::Calibrate: calibrate(); break;
	case Action::LockReferencePose:
		if (!engine_.calibrated()) {
			say(Sound::Error, "Calibrate before locking the reference pose");
			break;
		}
		settings_.tracker.savedRef = engine_.referencePose();
		settings_.tracker.loadRefPoseFromFile = true;
		stampRoomSetup();
		engine_.configure(settings_);
		if (saveConfig(settings_, &error)) say(Sound::Saved, "Reference pose locked and saved");
		else say(Sound::Error, "Reference pose locked but saving failed: %s", error.c_str());
		break;
	case Action::ReleaseReferencePose:
		settings_.tracker.loadRefPoseFromFile = false;
		engine_.configure(settings_);
		if (saveConfig(settings_, &error)) say(Sound::ToggleOff, "Reference pose released");
		else say(Sound::Error, "Reference pose released but saving failed: %s", error.c_str());
		break;
	case Action::TranslationFilterInc: adjustStrength(settings_.filter.translationStrength, true, fast, "Translation filter"); break;
	case Action::TranslationFilterDec: adjustStrength(settings_.filter.translationStrength, false, fast, "Translation filter"); break;
	case Action::RotationFilterInc: adjustStrength(settings_.filter.rotationStrength, true, fast, "Rotation filter"); break;
	case Action::RotationFilterDec: adjustStrength(settings_.filter.rotationStrength, false, fast, "Rotation filter"); break;
	case Action::ToggleStabilizer:
		settings_.stabilizer.enabled = !settings_.stabilizer.enabled;
		engine_.configure(settings_);
		say(settings_.stabilizer.enabled ? Sound::ToggleOn : Sound::ToggleOff, "Input stabilizer %s",
		    settings_.stabilizer.enabled ? "on" : "off");
		break;
	case Action::StabilizerInc: adjustStrength(settings_.stabilizer.strength, true, fast, "Stabilizer"); break;
	case Action::StabilizerDec: adjustStrength(settings_.stabilizer.strength, false, fast, "Stabilizer"); break;
	case Action::OffsetForward: nudgeOffset({0, 0, -step}, 0); break;
	case Action::OffsetBack: nudgeOffset({0, 0, step}, 0); break;
	case Action::OffsetUp: nudgeOffset({0, step, 0}, 0); break;
	case Action::OffsetDown: nudgeOffset({0, -step, 0}, 0); break;
	case Action::OffsetRight: nudgeOffset({step, 0, 0}, 0); break;
	case Action::OffsetLeft: nudgeOffset({-step, 0, 0}, 0); break;
	case Action::RotateRight: nudgeOffset({}, -turn); break;
	case Action::RotateLeft: nudgeOffset({}, turn); break;
	case Action::TogglePoseModifier:
		settings_.modifier.enabled = !settings_.modifier.enabled;
		applySettings();
		say(settings_.modifier.enabled ? Sound::ToggleOn : Sound::ToggleOff, "Pose modifier %s",
		    settings_.modifier.enabled ? "on" : "off");
		break;
	case Action::ToggleControllers:
		settings_.general.compensateControllers = !settings_.general.compensateControllers;
		applySettings();
		say(settings_.general.compensateControllers ? Sound::ToggleOn : Sound::ToggleOff, "Controller compensation %s",
		    settings_.general.compensateControllers ? "on" : "off");
		break;
	case Action::SaveConfig:
		if (saveConfig(settings_, &error)) say(Sound::Saved, "Configuration saved");
		else say(Sound::Error, "Saving the configuration failed: %s", error.c_str());
		break;
	case Action::ReloadConfig: {
		Settings loaded = defaultSettings();
		if (loadConfig(loaded, &error)) {
			settings_ = loaded;
			applySettings();
			say(Sound::Loaded, "Configuration reloaded");
		} else {
			say(Sound::Error, "Reloading the configuration failed: %s", error.c_str());
		}
		break;
	}
	case Action::ToggleVerboseLogging:
		settings_.general.verboseLogging = !settings_.general.verboseLogging;
		logSetVerbose(settings_.general.verboseLogging);
		say(settings_.general.verboseLogging ? Sound::ToggleOn : Sound::ToggleOff, "Verbose logging %s",
		    settings_.general.verboseLogging ? "on" : "off");
		break;
	case Action::ToggleRecording:
		if (recorder_.recording()) {
			recorder_.stop();
			say(Sound::RecordingStopped, "Recording stopped");
		} else if (recorder_.start(configDirectory(), &error)) {
			say(Sound::RecordingStarted, "Recording started");
		} else {
			say(Sound::Error, "Recording failed: %s", error.c_str());
		}
		break;
	case Action::LogTrackerPose: {
		const Pose t = engine_.trackerPose(), r = engine_.referencePose();
		const Euler te = toEuler(t.q), re = toEuler(r.q);
		note("Tracker pos (%.4f, %.4f, %.4f) m, pitch/yaw/roll (%.2f, %.2f, %.2f) deg; reference pos (%.4f, %.4f, %.4f)",
		     t.p.x, t.p.y, t.p.z, te.pitch * kRadToDeg, te.yaw * kRadToDeg, te.roll * kRadToDeg, r.p.x, r.p.y, r.p.z);
		LOG_INFO("Reference pitch/yaw/roll (%.2f, %.2f, %.2f) deg", re.pitch * kRadToDeg, re.yaw * kRadToDeg, re.roll * kRadToDeg);
		break;
	}
	default: break;
	}
}

void Service::handleCommand(const Command& command) {
	switch (static_cast<CommandType>(command.type)) {
	case CommandType::Action:
		if (command.action > 0 && command.action < static_cast<uint32_t>(Action::Count))
			handleAction(static_cast<Action>(command.action), (command.flags & 1u) != 0);
		break;
	case CommandType::SetActive: setActive(command.value != 0, " (remote)"); break;
	case CommandType::Autocal: handleAutocal(static_cast<AutocalCommand>(command.action), (command.flags & 1u) != 0); break;
	case CommandType::SetValue: {
		char text[sizeof(command.text) + 1];
		std::memcpy(text, command.text, sizeof(command.text));
		text[sizeof(command.text)] = 0;
		char* eq = std::strchr(text, '=');
		if (!eq) {
			note("Ignored malformed set command");
			break;
		}
		*eq = 0;
		if (std::strcmp(text, "autocal.device") == 0) {
			uint32_t found = vr::k_unTrackedDeviceIndexInvalid;
			if (eq[1]) {
				std::lock_guard lock(deviceMutex_);
				for (uint32_t id = 0; id < vr::k_unMaxTrackedDeviceCount; ++id)
					if (devices_[id].known && _stricmp(devices_[id].serial.c_str(), eq + 1) == 0) found = id;
			}
			{
				std::lock_guard lock(probeMutex_);
				probeTime_ = 0;
			}
			probeId_.store(found);
			if (found != vr::k_unTrackedDeviceIndexInvalid) note("Calibration probe: device %u (%s)", found, eq + 1);
			else note(eq[1] ? "Calibration probe not found; using the headset" : "Calibration probe cleared; using the headset");
			break;
		}
		if (setConfigValue(settings_, text, eq + 1)) {
			applySettings();
			note("Set %s = %s", text, eq + 1);
		} else {
			note("Rejected setting %s = %s", text, eq + 1);
		}
		break;
	}
	default: break;
	}
}

// ---------------------------------------------------------------- automatic calibration

void Service::handleAutocal(AutocalCommand command, bool lockReference) {
	switch (command) {
	case AutocalCommand::Start:
		if (settings_.tracker.type == TrackerType::Physical) {
			note("Automatic calibration is for motion-software telemetry; a physical tracker needs none");
			break;
		}
		if (engine_.active()) engine_.setActive(false); // the recording needs the raw headset pose only, but keep it simple
		autocal_.reset(settings_.tracker);
		autocalResult_ = AutocalResult{};
		autocalLastSample_ = 0;
		autocalRecording_.clear();
		autocalRecording_.reserve(8192);
		autocalPivotValid_ = false;
		autocalUsedProbe_ = probeId_.load() != vr::k_unTrackedDeviceIndexInvalid;
		autocalLiveValid_ = false;
		autocalLastLive_ = 0;
		autocalHeadMotion_ = -1;
		autocalLastHeadMotion_ = 0;
		for (double& since : autocalAxisSince_) since = -1;
		verify_ = Verify{};
		autocalState_ = AutocalState::Capturing;
		note(autocalUsedProbe_ ? "Automatic calibration: recording (probe device on the rig)" : "Automatic calibration: recording");
		break;
	case AutocalCommand::Cancel:
		autocalState_ = AutocalState::Idle;
		std::vector<AutocalSample>().swap(autocalRecording_); // up to 13 MB, not needed again
		note("Automatic calibration cancelled");
		break;
	case AutocalCommand::Solve:
		if (autocalState_ != AutocalState::Capturing) break;
		autocalResult_ = autocal_.solve();
		++autocalAttempt_;
		finishAutocalRecording(true);
		// One line per attempt with everything needed to judge it from a user's log file.
		LOG_INFO("Automatic calibration attempt %d (measured with the %s): %s", autocalAttempt_,
		         autocalUsedProbe_ ? "probe device on the rig" : "headset", autocalSummary(autocalResult_).c_str());
		if (autocalResult_.ok()) {
			autocalState_ = AutocalState::Solved;
			say(Sound::Calibrated, "Automatic calibration solved: headset movement %.1f mm -> %.1f mm",
			    autocalResult_.rmsBefore * 1000.0, autocalResult_.rmsAfter * 1000.0);
		} else {
			autocalState_ = AutocalState::Failed;
			say(Sound::CalibrationFailed, "Automatic calibration failed (attempt %d): %s", autocalAttempt_,
			    autocalFailureReason(autocalResult_).c_str());
		}
		break;
	case AutocalCommand::Apply: {
		if (autocalState_ != AutocalState::Solved && autocalState_ != AutocalState::Verified) break;
		const AutocalResult& r = autocalResult_;
		TrackerSettings& t = settings_.tracker;
		t.offsetForward = r.offsetForward;
		t.offsetDown = r.offsetDown;
		t.offsetRight = r.offsetRight;
		t.offsetYaw = r.offsetYaw;
		Pose head;
		if (autocalUsedProbe_ && hmdReference(head)) {
			// The solver's offsets are relative to the recorded device; re-express the COR against the headset.
			const Quat headYaw = yawOnly(head.q);
			const Vec3 local = rotate(conj(headYaw), r.cor.p - head.p);
			t.offsetForward = -local.z * 100.0;
			t.offsetDown = -local.y * 100.0;
			t.offsetRight = local.x * 100.0;
			double yaw = (toEuler(yawOnly(r.cor.q)).yaw - toEuler(headYaw).yaw) * kRadToDeg;
			while (yaw > 180.0) yaw -= 360.0;
			while (yaw <= -180.0) yaw += 360.0;
			t.offsetYaw = yaw;
		}
		for (size_t i = 0; i < kDofCount; ++i)
			if (r.solved[i]) t.gain[i] = r.gain[i];
		t.latency = r.latency;
		t.savedRef = r.cor;
		// Motion-software telemetry is already smooth; our own filters would only add lag that the solved
		// latency does not include (measured: ~3 mm residual with the default filters vs ~1 mm without).
		settings_.filter.translationStrength = 0.0;
		settings_.filter.rotationStrength = 0.0;
		// Calibrate onto the solved COR itself right now, whatever the user chose for later sessions.
		t.loadRefPoseFromFile = true;
		delayLine_.clear();
		engine_.setActive(false);
		engine_.configure(settings_);
		// The engine still holds a sample scaled with the old gains, and with a positive latency the next one is
		// only due after that delay: give it the current telemetry with the new gains before it is switched on.
		if (virtualTracker_ && virtualConnected_) {
			Dof dof = rawDof_;
			for (size_t i = 0; i < dof.size(); ++i) dof[i] *= t.gain[i];
			lastDof_ = dof;
			engine_.updateVirtual(dof, secondsNow());
		}
		const bool calibrated = engine_.calibrate() == CalibrationResult::Ok;
		t.loadRefPoseFromFile = lockReference;
		stampRoomSetup(); // the solved pose belongs to the room as it is now
		engine_.configure(settings_);
		std::string error;
		const bool saved = saveConfig(settings_, &error);
		if (!calibrated) {
			say(Sound::CalibrationFailed, "Automatic calibration could not be applied");
			break;
		}
		autocalState_ = AutocalState::Applied;
		std::vector<AutocalSample>().swap(autocalRecording_);
		verify_ = Verify{};
		setActive(true, " (automatic calibration applied)");
		if (!saved) note("Calibration applied but saving failed: %s", error.c_str());
		break;
	}
	case AutocalCommand::VerifyStart:
		if (!engine_.active()) {
			note("Activate motion compensation before verifying");
			break;
		}
		verify_ = Verify{};
		autocalState_ = AutocalState::Verifying;
		note("Verification: measuring residual movement");
		break;
	case AutocalCommand::VerifyStop:
		if (autocalState_ == AutocalState::Verifying) {
			autocalState_ = AutocalState::Verified;
			note("Verification: residual %.1f mm RMS, %.1f mm max", verify_.n ? std::sqrt(verify_.sumPos2 / verify_.n) * 1000.0 : 0.0,
			     verify_.maxPos * 1000.0);
		}
		break;
	default: break;
	}
}

bool Service::hmdReference(Pose& out) const { return engine_.hmdPose(out); }

// Where the marker device is shown: at the pose the rig telemetry describes under the current
// (or, while recording, the running) calibration, so it moves with the rig and settles as the solve converges.
void Service::tickMarker() {
	if (markerId_.load(std::memory_order_relaxed) == vr::k_unTrackedDeviceIndexInvalid) return;
	Pose pose;
	bool valid = false;
	const bool unapplied = (autocalState_ == AutocalState::Capturing && autocalLiveValid_) || autocalState_ == AutocalState::Solved;
	if (unapplied && settings_.tracker.type != TrackerType::Physical) {
		Dof dof = rawDof_;
		for (size_t k = 0; k < kDofCount; ++k) dof[k] *= autocalResult_.gain[k];
		pose = compose(autocalResult_.cor, VirtualTracker::rigPose(settings_.tracker.type, dof, settings_.tracker.constantPitch));
		valid = true;
	} else if (engine_.calibrated()) {
		pose = engine_.lastReferenceTime() != 0 ? engine_.trackerPose() : engine_.referencePose();
		valid = true;
	}
	if (valid) {
		std::lock_guard lock(markerMutex_);
		markerPose_ = pose;
	}
	markerValid_.store(valid, std::memory_order_relaxed);
}

// After a solve: save the recording for diagnosis and estimate the physical pivot.
void Service::finishAutocalRecording(bool saveRecording) {
	const std::vector<AutocalSample>& rec = autocalRecording_;
	autocalPivotValid_ = false;
	if (rec.empty()) return;

	// csv: time, 6 telemetry values, headset position and quaternion
	if (saveRecording) try {
		const std::filesystem::path dir = configDirectory() / L"autocal";
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		SYSTEMTIME st;
		GetLocalTime(&st);
		wchar_t name[64];
		swprintf_s(name, L"recording_%04d%02d%02d_%02d%02d%02d.csv", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
		if (FILE* f = _wfopen((dir / name).c_str(), L"w")) {
			// Always "." as the decimal separator, whatever locale another driver gave the host process.
			static const _locale_t kCLocale = _create_locale(LC_ALL, "C");
			_fprintf_l(f, "# tracker_type=%u constant_pitch=%.6f\n", kCLocale, static_cast<unsigned>(settings_.tracker.type), settings_.tracker.constantPitch);
			fprintf(f, "time,sway,surge,heave,yaw,roll,pitch,hmd_x,hmd_y,hmd_z,hmd_qw,hmd_qx,hmd_qy,hmd_qz\n");
			for (const AutocalSample& s : rec)
				_fprintf_l(f, "%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.9f,%.9f,%.9f,%.9f\n", kCLocale, s.time - rec.front().time, s.rig[0],
				        s.rig[1], s.rig[2], s.rig[3], s.rig[4], s.rig[5], s.hmd.p.x, s.hmd.p.y, s.hmd.p.z, s.hmd.q.w, s.hmd.q.x, s.hmd.q.y,
				        s.hmd.q.z);
			fclose(f);
			LOG_INFO("Automatic calibration: recording saved to autocal/%ls (%zu samples)", name, rec.size());
		}
	} catch (...) {
	}

	if (autocalResult_.ok() && autocalUsedProbe_) {
		// The solver's offsets are relative to the recorded device; re-express the COR against the headset.
		Pose head;
		if (hmdReference(head)) {
			AutocalResult& res = autocalResult_;
			const Quat headYaw = yawOnly(head.q);
			const Vec3 local = rotate(conj(headYaw), res.cor.p - head.p);
			res.offsetForward = -local.z * 100.0;
			res.offsetDown = -local.y * 100.0;
			res.offsetRight = local.x * 100.0;
			double yaw = (toEuler(yawOnly(res.cor.q)).yaw - toEuler(headYaw).yaw) * kRadToDeg;
			while (yaw > 180.0) yaw -= 360.0;
			while (yaw <= -180.0) yaw += 360.0;
			res.offsetYaw = yaw;
		}
	}
	const AutocalResult& r = autocalResult_;
	if (!r.ok()) return;
	// Physical pivot = the point x of the rig (COR frame) that the solved motion moves least:
	// minimise sum |(R_i - I) x + t_i|^2. The solved model reproduces the headset's motion, and a
	// rigid motion is fully fixed by its rotation plus one point's path, so this point is physical
	// whatever reference point the telemetry itself uses.
	double A[3][3] = {}, b[3] = {};
	const size_t step = rec.size() > 3000 ? rec.size() / 3000 : 1;
	const Vec3 basis[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	for (size_t i = 0; i < rec.size(); i += step) {
		Dof dof = rec[i].rig;
		for (size_t k = 0; k < kDofCount; ++k) dof[k] *= r.gain[k];
		const Pose rig = VirtualTracker::rigPose(settings_.tracker.type, dof, settings_.tracker.constantPitch);
		Vec3 col[3];
		for (int j = 0; j < 3; ++j) col[j] = rotate(rig.q, basis[j]) - basis[j]; // columns of (R - I)
		for (int j = 0; j < 3; ++j) {
			for (int k = 0; k < 3; ++k) A[j][k] += dot(col[j], col[k]);
			b[j] -= dot(col[j], rig.p);
		}
	}
	const double ridge = 1e-9 * (A[0][0] + A[1][1] + A[2][2]) + 1e-18;
	for (int j = 0; j < 3; ++j) A[j][j] += ridge;
	const double det = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
	                   A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
	if (!(std::fabs(det) > 0) || !r.corRightDetermined || !r.corUpDetermined || !r.corForwardDetermined) return;
	const auto det3 = [](const double m[3][3]) {
		return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
		       m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
	};
	double x[3];
	for (int c = 0; c < 3; ++c) { // Cramer's rule
		double m[3][3];
		for (int j = 0; j < 3; ++j)
			for (int k = 0; k < 3; ++k) m[j][k] = k == c ? b[j] : A[j][k];
		x[c] = det3(m) / det;
	}
	const Vec3 pivotWorld = transform(r.cor, Vec3{x[0], x[1], x[2]});
	Pose head = r.hmdNeutral;
	if (autocalUsedProbe_ && !hmdReference(head)) return;
	const Vec3 local = rotate(conj(yawOnly(head.q)), pivotWorld - head.p);
	if (!isFinite(local) || length(local) > 5.0) return;
	autocalPivot_ = {-local.z * 100.0, -local.y * 100.0, local.x * 100.0}; // forward, down, right
	autocalPivotWorld_ = pivotWorld;
	autocalPivotValid_ = true;
	LOG_INFO("Automatic calibration: telemetry reference point %.1f cm below / %.1f cm ahead / %.1f cm right of the headset; "
	         "physical pivot %.1f cm below / %.1f cm ahead / %.1f cm right",
	         r.offsetDown, r.offsetForward, r.offsetRight, autocalPivot_.y, autocalPivot_.x, autocalPivot_.z);
}

// While recording with a running estimate: how much the recorded device (the headset, or the probe on the
// rig) moved over the last two seconds in a way the rig's movement does not explain. With the estimate T(t)
// of where the rig is, T(t)^-1 * device(t) is the device's place on the rig: constant for a head held still
// against the seat, and its spread is the user's own head movement (plus what the estimate has not learned yet).
void Service::updateAutocalHeadMotion() {
	autocalHeadMotion_ = -1;
	const std::vector<AutocalSample>& rec = autocalRecording_;
	const AutocalResult& r = autocalResult_;
	// (the copy of the recording stops growing at 120000 samples: nothing recent to judge after that)
	if (rec.size() < 200 || rec.size() >= 120000 || !r.ok() || !std::isfinite(r.latency)) return;
	// When the telemetry lags the rig, the telemetry belonging to the newest poses has not arrived yet.
	const double end = rec.back().time - (r.latency < 0 ? -r.latency : 0.0);
	const double start = end - 2.0;
	Vec3 sum;
	double sum2 = 0;
	int n = 0;
	Dof low{}, high{}; // telemetry range inside the window
	size_t j = rec.size() - 1; // telemetry sample for pose sample i; both walk backwards
	for (size_t i = rec.size(); i-- > 0;) {
		const AutocalSample& sample = rec[i];
		if (sample.time > end) continue;
		if (sample.time < start) break;
		if ((i & 3) != 0) continue; // 50 Hz is plenty
		const double wanted = sample.time - r.latency;
		while (j > 0 && rec[j].time > wanted) --j;
		Dof dof = rec[j].rig;
		for (size_t k = 0; k < kDofCount; ++k) {
			if (n == 0 || dof[k] < low[k]) low[k] = dof[k];
			if (n == 0 || dof[k] > high[k]) high[k] = dof[k];
			dof[k] *= r.gain[k];
		}
		const Pose rig = compose(r.cor, VirtualTracker::rigPose(settings_.tracker.type, dof, settings_.tracker.constantPitch));
		const Vec3 place = transform(inverse(rig), sample.hmd.p);
		sum += place;
		sum2 += dot(place, place);
		++n;
	}
	if (n < 50) return;
	// A rotation axis that moved in these two seconds but whose gain the estimate has not determined yet (a yaw
	// move that has only just begun): its error would be counted as the user's head movement. No figure then.
	// The same goes for an axis whose moves the recording has only just begun to hold (under 3 degrees so far): its
	// gain is in the estimate, but from so little movement that it is still several millimetres out at the headset.
	for (size_t k = 3; k < kDofCount; ++k) {
		const double since = autocalAxisSince_[k - 3];
		if (high[k] - low[k] > 0.5 && (!r.solved[k] || since < 0 || rec.back().time - since < kAxisLearnSeconds)) return;
	}
	const Vec3 mean = sum * (1.0 / n);
	const double variance = sum2 / n - dot(mean, mean);
	if (std::isfinite(variance)) autocalHeadMotion_ = std::sqrt(variance > 0 ? variance : 0.0);
}

// Called on every service iteration while a virtual tracker is configured.
void Service::tickAutocal(double now) {
	if (autocalState_ != AutocalState::Capturing && autocalState_ != AutocalState::Verifying) return;
	if (now - autocalLastSample_ < 0.005) return; // 200 Hz
	autocalLastSample_ = now;
	Pose hmd;
	if (autocalState_ == AutocalState::Capturing) {
		if (!virtualTracker_ || !virtualConnected_) return; // no telemetry right now: the last values are stale
		AutocalSample sample;
		sample.time = now;
		sample.rig = rawDof_;
		if (autocalUsedProbe_) {
			std::lock_guard lock(probeMutex_);
			if (now - probeTime_ > 0.25) return; // probe not tracking: skip rather than mix sources
			sample.hmd = probePose_;
		} else {
			if (!engine_.hmdPose(hmd)) return;
			sample.hmd = hmd;
		}
		autocal_.add(sample);
		if (autocalRecording_.size() < 120000) autocalRecording_.push_back(sample);
		// Running estimate, so clients can show the pivot converging while the rig moves.
		if (now - autocalLastLive_ >= 1.0 && autocal_.progress().readyToSolve) {
			autocalLastLive_ = now;
			const AutocalResult live = autocal_.solve();
			if (live.ok()) {
				autocalResult_ = live;
				autocalLiveValid_ = true;
				finishAutocalRecording(false);
				// Judged right after the solve, against an estimate that has seen these very two seconds: an
				// estimate that has not met a newly moving axis yet would count the rig's movement as the head's.
				autocalLastHeadMotion_ = now;
				const AutocalProgress progress = autocal_.progress();
				for (size_t k = 3; k < kDofCount; ++k)
					if (autocalAxisSince_[k - 3] < 0 && progress.range[k] >= kAxisLearnDeg) autocalAxisSince_[k - 3] = now;
				updateAutocalHeadMotion();
			}
		}
		return;
	}
	// Verifying: how much does the compensated headset pose still move?
	if (!engine_.active() || !engine_.hmdPose(hmd)) return;
	const Pose compensated = compose(compose(engine_.referencePose(), inverse(engine_.trackerPose())), hmd);
	Verify& v = verify_;
	if (!v.haveRef) {
		v.haveRef = true;
		v.ref = compensated;
		v.start = now;
		v.rigMin = v.rigMax = rawDof_;
	}
	if (probeId_.load() != vr::k_unTrackedDeviceIndexInvalid) {
		Pose probe;
		bool fresh;
		{
			std::lock_guard lock(probeMutex_);
			probe = probePose_;
			fresh = now - probeTime_ < 0.25;
		}
		if (fresh) {
			const Pose probeComp = compose(compose(engine_.referencePose(), inverse(engine_.trackerPose())), probe);
			if (!v.haveProbeRef) {
				v.haveProbeRef = true;
				v.probeRef = probeComp;
			}
			const double d = length(probeComp.p - v.probeRef.p);
			v.probeSumPos2 += d * d;
			if (d > v.probeMaxPos) v.probeMaxPos = d;
			++v.probeN;
		}
	}
	const double pos = length(compensated.p - v.ref.p);
	const double rot = length(logRot(compensated.q * conj(v.ref.q)));
	v.sumPos2 += pos * pos;
	v.sumRot2 += rot * rot;
	if (pos > v.maxPos) v.maxPos = pos;
	if (rot > v.maxRot) v.maxRot = rot;
	++v.n;
	v.seconds = now - v.start;
	for (size_t i = 0; i < kDofCount; ++i) {
		if (rawDof_[i] < v.rigMin[i]) v.rigMin[i] = rawDof_[i];
		if (rawDof_[i] > v.rigMax[i]) v.rigMax[i] = rawDof_[i];
	}
}

// Every session: start the in-VR companion (dashboard tab) once the headset is alive; on the first run it
// opens the setup wizard as well.
void Service::tickWizardLaunch(double now) {
	if (xrMode_ || wizardLaunched_ || !settings_.general.enabled || !settings_.general.dashboardCompanion) return;
	const double seen = hmdFirstSeen_.load();
	if (seen == 0 || now - seen < 3.0) return; // let SteamVR settle first
	wizardLaunched_ = true;

	HMODULE module = nullptr;
	wchar_t path[MAX_PATH * 2] = L"";
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                        reinterpret_cast<LPCWSTR>(&g_secondsPerTick), &module) ||
	    !GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path) - 32))) {
		LOG_WARN("Setup wizard: cannot locate the driver folder");
		return;
	}
	// <driver root>/bin/win64/driver_*.dll  ->  <driver root>/wizard/ovrmc-wizard.exe
	const std::filesystem::path wizardDir = std::filesystem::path(path).parent_path().parent_path().parent_path() / L"wizard";
	const std::filesystem::path wizardExe = wizardDir / L"ovrmc-wizard.exe";
	std::error_code ec;
	if (!std::filesystem::exists(wizardExe, ec)) {
		if (!settings_.general.wizardCompleted) note("First run: setup wizard not installed; configure with ovrmc-panel or the ini file");
		return;
	}
	std::wstring commandLine = L"\"" + wizardExe.wstring() + L"\" --dashboard";
	if (!settings_.general.wizardCompleted) commandLine += L" --first-run";
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, CREATE_NEW_PROCESS_GROUP, nullptr, wizardDir.c_str(), &startup,
	                   &process)) {
		CloseHandle(process.hThread);
		CloseHandle(process.hProcess);
		if (!settings_.general.wizardCompleted) note("First run: setup wizard started");
		else LOG_INFO("In-VR companion started");
	} else {
		LOG_WARN("Setup wizard could not be started (error %lu)", GetLastError());
	}
}

// ---------------------------------------------------------------- periodic work

// The room setup right now. SteamVR driver: of the headset's tracking universe.
std::string Service::currentRoomSetup() {
	if (xrMode_) return xr_.roomSetup ? xr_.roomSetup() : std::string(); // no vrserver in the game's process
	uint64_t universe = 0;
	try {
		const uint32_t hmd = hmdId_.load();
		if (hmd != vr::k_unTrackedDeviceIndexInvalid && vr::VRProperties()) {
			vr::ETrackedPropertyError error = vr::TrackedProp_Success;
			const uint64_t id = vr::VRProperties()->GetUint64Property(vr::VRProperties()->TrackedDeviceToPropertyContainer(hmd),
			                                                          vr::Prop_CurrentUniverseId_Uint64, &error);
			if (error == vr::TrackedProp_Success) universe = id;
		}
	} catch (...) {
	}
	return roomSetupFingerprint(universe);
}

// Once per start, when the headset is there: is this still the room the locked reference pose was saved in?
void Service::checkRoomSetup(double now) {
	if (roomChecked_) return;
	const double seen = hmdFirstSeen_.load();
	if (seen == 0 || now - seen < 2.0) return; // the headset reports its universe a moment after it appears
	roomChecked_ = true;
	roomNow_ = currentRoomSetup();
	TrackerSettings& t = settings_.tracker;
	if (roomNow_.empty()) return; // no room setup known: nothing to compare
	if (!t.loadRefPoseFromFile) return; // nothing locked: every start calibrates afresh
	if (t.roomSetup.empty()) {
		// Locked by an earlier version: remember the room from now on.
		t.roomSetup = roomNow_;
		std::string error;
		if (!saveConfig(settings_, &error)) LOG_WARN("Room setup could not be noted: %s", error.c_str());
		return;
	}
	if (t.roomSetup == roomNow_) return;
	roomChanged_ = true;
	LOG_WARN("Room setup changed since the reference pose was locked (%s -> %s)", t.roomSetup.c_str(), roomNow_.c_str());
	say(Sound::Error, "Room setup changed since the pivot was locked: check it (pivot marker) or run setup again");
}

// The locked reference pose now belongs to the room as it is.
void Service::stampRoomSetup() {
	const std::string now = currentRoomSetup();
	if (!now.empty()) settings_.tracker.roomSetup = roomNow_ = now;
	roomChanged_ = false;
}

void Service::tickAutoActivate(double now) {
	checkRoomSetup(now);
	if (!settings_.general.autoActivate || autoActivateDone_) return;
	const double seen = hmdFirstSeen_.load();
	if (seen == 0) return;
	if (!roomChecked_) return;
	if (roomChanged_) {
		// The locked pivot may sit somewhere else in the room now: switching on unattended would move the view
		// around the wrong point. Leave it to the user.
		autoActivateDone_ = true;
		note("Not switched on automatically: room setup changed since the pivot was locked. Check it or run setup again");
		return;
	}
	if (engine_.active()) {
		autoActivateDone_ = true;
		return;
	}
	const double remaining = seen + settings_.general.autoActivateDelay + 5.0 * autoActivateRetries_ - now;
	if (remaining > 0) {
		const int n = static_cast<int>(std::ceil(remaining));
		if (settings_.general.autoActivateCountdown && n <= 10 && n != lastCountdown_ && autoActivateRetries_ == 0) {
			lastCountdown_ = n;
			if (settings_.general.audioFeedback) playSound(Sound::CountdownTick);
		}
		return;
	}
	setActive(true, " (auto)");
	if (engine_.active() || ++autoActivateRetries_ > 12) {
		autoActivateDone_ = true;
		if (!engine_.active()) note("Auto activation gave up: no reference data");
	}
}

void Service::tickWatchdog(double now) {
	const double timeout = settings_.tracker.connectionTimeout;
	if (timeout <= 0 || !engine_.active()) return;
	if (now - engine_.lastReferenceTime() > timeout) {
		engine_.setActive(false);
		say(Sound::ConnectionLost, "Reference data lost for %.1f s; motion compensation deactivated", timeout);
	}
}

void Service::publishStatus(double now) {
	Status s{};
	const double interval = now - lastStatus_;
	const double refAge = now - engine_.lastReferenceTime();
	const bool trackerConnected = engine_.lastReferenceTime() != 0 && refAge < 0.5;

	if (settings_.general.enabled) s.flags |= kStatusEnabled;
	if (hooked_) s.flags |= kStatusHooked;
	if (xrMode_) s.flags |= kStatusOpenXr;
	if (engine_.active()) s.flags |= kStatusActive;
	if (engine_.calibrated()) s.flags |= kStatusCalibrated;
	if (settings_.tracker.loadRefPoseFromFile) s.flags |= kStatusReferenceLocked;
	if (trackerConnected) s.flags |= kStatusTrackerConnected;
	if (hmdId_.load() != vr::k_unTrackedDeviceIndexInvalid) s.flags |= kStatusHmdSeen;
	if (settings_.stabilizer.enabled) s.flags |= kStatusStabilizer;
	if (settings_.modifier.enabled) s.flags |= kStatusModifier;
	if (recorder_.recording()) s.flags |= kStatusRecording;
	if (settings_.general.compensateControllers) s.flags |= kStatusControllers;
	if (settings_.general.autoActivate && !autoActivateDone_) s.flags |= kStatusAutoActivatePending;
	if (roomChanged_) s.flags |= kStatusRoomChanged;
	if (settings_.general.wizardCompleted) s.flags |= kStatusWizardCompleted;
	if (markerId_.load() != vr::k_unTrackedDeviceIndexInvalid) s.flags |= kStatusMarkerDevice;
	if (settings_.general.showMarker) s.flags |= kStatusMarkerShown;

	s.trackerType = static_cast<uint32_t>(settings_.tracker.type);
	s.translationStrength = settings_.filter.translationStrength;
	s.rotationStrength = settings_.filter.rotationStrength;
	s.stabilizerStrength = settings_.stabilizer.strength;
	s.offsetForward = settings_.tracker.offsetForward;
	s.offsetDown = settings_.tracker.offsetDown;
	s.offsetRight = settings_.tracker.offsetRight;
	s.offsetYaw = settings_.tracker.offsetYaw;

	const Pose ref = engine_.referencePose(), cur = engine_.trackerPose();
	toStatus(ref, s.reference);
	toStatus(cur, s.tracker);
	toStatus(engine_.calibrated() ? compose(ref, inverse(cur)) : Pose{}, s.delta);

	const uint32_t calls = statCalls_.exchange(0, std::memory_order_relaxed);
	const uint64_t ticks = statTicks_.exchange(0, std::memory_order_relaxed);
	const uint64_t maxTicks = statMaxTicks_.exchange(0, std::memory_order_relaxed);
	s.poseRateHz = interval > 0 ? calls / interval : 0;
	s.hookMicrosAvg = calls ? static_cast<double>(ticks) / calls * g_secondsPerTick * 1e6 : 0;
	s.hookMicrosMax = static_cast<double>(maxTicks) * g_secondsPerTick * 1e6;
	s.uptimeMs = static_cast<uint64_t>((now - startTime_) * 1000.0);
	{
		Pose hmd;
		if (engine_.hmdPose(hmd)) toStatus(hmd, s.hmd);
		else s.hmd.q[0] = 1;
		for (size_t i = 0; i < kDofCount; ++i) {
			s.rig[i] = rawDof_[i];
			s.gain[i] = settings_.tracker.gain[i];
		}
		s.latencyMs = settings_.tracker.latency * 1000.0;

		AutocalStatus& a = s.autocal;
		a.state = static_cast<uint32_t>(autocalState_);
		a.probeDevice = probeId_.load();
		a.probe.q[0] = 1;
		if (a.probeDevice != vr::k_unTrackedDeviceIndexInvalid) {
			std::lock_guard lock(probeMutex_);
			toStatus(probePose_, a.probe);
			a.probeFresh = now - probeTime_ < 0.25 ? 1u : 0u;
		}
		a.cor.q[0] = 1;
		for (double& g : a.gain) g = 1;
		if (autocalState_ == AutocalState::Capturing) {
			const AutocalProgress p = autocal_.progress();
			a.samples = static_cast<uint32_t>(p.samples);
			a.duration = p.duration;
			a.hmdTravel = p.hmdTravel;
			for (size_t i = 0; i < kDofCount; ++i) a.range[i] = p.range[i];
			if (p.pitchExcited) a.flags |= kAutocalPitchExcited;
			if (p.rollExcited) a.flags |= kAutocalRollExcited;
			if (p.yawExcited) a.flags |= kAutocalYawExcited;
			if (p.readyToSolve) a.flags |= kAutocalReady;
			if (autocalLiveValid_) a.flags |= kAutocalLiveEstimate;
			if (autocalLiveValid_ && autocalHeadMotion_ >= 0 && now - autocalLastHeadMotion_ < 2.5)
				a.headMotion = static_cast<uint32_t>(std::fmin(autocalHeadMotion_ * 10000.0, 1e6) + 0.5) + 1u;
		} else if (autocalState_ != AutocalState::Idle && autocalAttempt_ > 0) {
			const AutocalResult& r = autocalResult_;
			const uint32_t explained = r.ok() || r.rejected ? static_cast<uint32_t>(r.explained * 100.0 + 0.5) + 1u : 0u;
			a.solveInfo = (explained & kSolveInfoExplainedMask) | ((r.rejected & kSolveInfoRejectMask) << kSolveInfoRejectShift) |
			              (static_cast<uint32_t>(autocalAttempt_ > 0xFFFF ? 0xFFFF : autocalAttempt_) << kSolveInfoAttemptShift);
		}
		if (autocalState_ != AutocalState::Idle && (autocalState_ != AutocalState::Capturing || autocalLiveValid_)) {
			const AutocalResult& r = autocalResult_;
			a.failure = static_cast<uint32_t>(r.failure);
			toStatus(r.cor, a.cor);
			a.offsetForward = r.offsetForward;
			a.offsetDown = r.offsetDown;
			a.offsetRight = r.offsetRight;
			a.offsetYaw = r.offsetYaw;
			for (size_t i = 0; i < kDofCount; ++i) {
				a.gain[i] = r.gain[i];
				if (r.solved[i]) a.flags |= 1u << (kAutocalGainShift + i);
			}
			if (r.corRightDetermined) a.flags |= kAutocalCorRight;
			if (r.corUpDetermined) a.flags |= kAutocalCorUp;
			if (r.corForwardDetermined) a.flags |= kAutocalCorForward;
			a.latencyMs = r.latency * 1000.0;
			a.pivotForward = autocalPivot_.x;
			a.pivotDown = autocalPivot_.y;
			a.pivotRight = autocalPivot_.z;
			a.pivotValid = autocalPivotValid_ ? 1u : 0u;
			a.pivotWorld[0] = autocalPivotWorld_.x;
			a.pivotWorld[1] = autocalPivotWorld_.y;
			a.pivotWorld[2] = autocalPivotWorld_.z;
			a.rmsBeforeMm = r.rmsBefore * 1000.0;
			a.rmsAfterMm = r.rmsAfter * 1000.0;
			a.rmsRotBeforeDeg = r.rmsRotBefore * kRadToDeg;
			a.rmsRotAfterDeg = r.rmsRotAfter * kRadToDeg;
			a.verifySeconds = verify_.seconds;
			if (verify_.n > 0) {
				a.verifyRmsMm = std::sqrt(verify_.sumPos2 / verify_.n) * 1000.0;
				a.verifyMaxMm = verify_.maxPos * 1000.0;
				a.verifyRmsDeg = std::sqrt(verify_.sumRot2 / verify_.n) * kRadToDeg;
				a.verifyMaxDeg = verify_.maxRot * kRadToDeg;
				for (size_t i = 0; i < kDofCount; ++i) a.verifyRigRange[i] = verify_.rigMax[i] - verify_.rigMin[i];
				a.verifyProbeSamples = static_cast<uint32_t>(verify_.probeN);
				if (verify_.probeN > 0) {
					a.verifyProbeRmsMm = std::sqrt(verify_.probeSumPos2 / verify_.probeN) * 1000.0;
					a.verifyProbeMaxMm = verify_.probeMaxPos * 1000.0;
				}
			}
		}
	}
	std::memcpy(s.message, message_, sizeof(s.message));
	s.message[sizeof(s.message) - 1] = 0;

	{
		std::lock_guard lock(deviceMutex_);
		for (uint32_t id = 0; id < vr::k_unMaxTrackedDeviceCount && id < kMaxDevices; ++id) {
			const Device& d = devices_[id];
			if (!d.known) continue;
			DeviceStatus& out = s.devices[id];
			out.present = 1;
			out.deviceClass = static_cast<uint8_t>(d.deviceClass);
			out.role = roles_[id].load(std::memory_order_relaxed);
			strncpy_s(out.serial, d.serial.c_str(), _TRUNCATE);
		}
	}
	control_.publish(s);
	lastStatus_ = now;
}

void Service::run() {
	SetThreadDescription(GetCurrentThread(), L"OVRMC service");
	// This thread briefly shares the engine lock with the pose hook; it must not sit pre-empted while holding it.
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
	// Sleep() granularity is ~15.6 ms by default; a high-resolution waitable timer gives real 1 ms ticks.
	HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /*CREATE_WAITABLE_TIMER_HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
	auto sleepMs = [timer](int ms) {
		LARGE_INTEGER due;
		due.QuadPart = -10000LL * ms;
		if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
		else Sleep(static_cast<DWORD>(ms));
	};

	std::string error;
	if (!control_.open(&error)) LOG_WARN("Control channel unavailable: %s", error.c_str());
	applySettings();
	note("Started (%s, reference: %s)", hooked_ ? "hooks installed" : (settings_.general.enabled ? "HOOKS FAILED" : "disabled in config"),
	     trackerTypeName(settings_.tracker.type));

	std::vector<ActionEvent> events;
	events.reserve(16);
	while (running_.load(std::memory_order_relaxed)) {
		try {
			const double now = secondsNow();
			if (devicesDirty_.exchange(false)) updateRoles();

			const TrackerType type = settings_.tracker.type;
			if (type != TrackerType::Physical) {
				if (!virtualTracker_ || virtualTracker_->type() != type || virtualCheck_ != settings_.tracker.connectionCheck) {
					virtualCheck_ = settings_.tracker.connectionCheck;
					virtualTracker_ = std::make_unique<VirtualTracker>(type, virtualCheck_);
				}
				Dof dof{};
				const bool ok = virtualTracker_->read(dof, now);
				if (ok) {
					rawDof_ = dof;
					for (size_t i = 0; i < dof.size(); ++i) dof[i] *= settings_.tracker.gain[i];
					lastDof_ = dof;
					const double latency = settings_.tracker.latency;
					if (latency > 0) {
						// The rig lags the telemetry: hold each sample back until the rig has caught up. The
						// vibration filter delays the axes it works on by itself; that part of the wait is
						// already served, so those axes are held back less (never less than not at all).
						delayLine_.emplace_back(now, dof);
						double hold[kDofCount];
						for (size_t i = 0; i < kDofCount; ++i) {
							const double filterDelay =
								settings_.stabilizer.enabled ? Stabilizer::delayFor(settings_.stabilizer.strength, settings_.stabilizer.factor[i]) : 0.0;
							hold[i] = latency > filterDelay ? latency - filterDelay : 0.0;
						}
						// entries older than the longest wait are only needed until a newer one is that old too
						while (delayLine_.size() > 1 && delayLine_[1].first <= now - latency) delayLine_.pop_front();
						if (delayLine_.front().first <= now - latency) {
							for (size_t i = 0; i < kDofCount; ++i) {
								const double wanted = now - hold[i];
								size_t k = delayLine_.size() - 1;
								while (k > 0 && delayLine_[k].first > wanted) --k;
								dof[i] = delayLine_[k].second[i];
							}
							engine_.updateVirtual(dof, now);
						}
					} else {
						// The telemetry lags the rig: the sample describes an earlier moment; the engine extrapolates.
						delayLine_.clear();
						engine_.updateVirtual(dof, now + latency);
					}
				}
				if (ok != virtualConnected_) {
					virtualConnected_ = ok;
					LOG_INFO("%s telemetry %s", trackerTypeName(type), ok ? "connected" : "disconnected");
				}
			} else if (virtualTracker_) {
				virtualTracker_.reset();
				virtualConnected_ = false;
			}

			if (xrMode_) tickXr(now);
			tickAutocal(now); // recording needs telemetry; verification works with any reference

			Command command;
			for (int i = 0; i < 16 && control_.poll(command); ++i) handleCommand(command);

			if (now - lastSlowTick_ >= 0.01) { // 100 Hz housekeeping
				lastSlowTick_ = now;
				events.clear();
				hotkeys_.poll(now, events);
				for (const ActionEvent& e : events) handleAction(e.action, e.fast);
				tickAutoActivate(now);
				tickWatchdog(now);
				tickWizardLaunch(now);
				tickMarker();
				if (recorder_.recording()) {
					RecordSample sample{};
					sample.time = now - startTime_;
					sample.rawDof = type != TrackerType::Physical ? lastDof_ : Dof{};
					sample.tracker = engine_.trackerPose();
					sample.reference = engine_.referencePose();
					sample.delta = engine_.calibrated() ? compose(sample.reference, inverse(sample.tracker)) : Pose{};
					engine_.hmdPose(sample.hmd);
					sample.active = engine_.active();
					recorder_.add(sample);
				}
				if (now - lastStatus_ >= 0.05) publishStatus(now);
			}
		} catch (const std::exception& e) {
			LOG_ERROR("Service loop exception: %s", e.what());
		} catch (...) {
			LOG_ERROR("Service loop: unknown exception");
		}
		// Virtual trackers are sampled at 1 kHz; with a physical tracker there is nothing time-critical here.
		sleepMs(settings_.tracker.type == TrackerType::Physical ? 5 : 1);
	}

	engine_.setActive(false);
	recorder_.stop();
	control_.close();
	if (timer) CloseHandle(timer);
}

} // namespace ovrmc
