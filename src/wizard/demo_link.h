// DemoLink: an in-process stand-in for the driver, used by `ovrmc-wizard --demo` (try the wizard
// with no SteamVR / rig) and by the unit tests. It simulates a rig (rig_model.h) and imitates the
// driver's control-channel behaviour (driver/service.cpp); its "solver" simply reports the
// simulation's ground truth, so the numbers are plausible but NOT a test of the real solver.
#pragma once
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

#include "driver_link.h"
#include "rig_model.h"

namespace ovrmc::wizard {

class DemoLink final : public DriverLink {
public:
	// ---- knobs for tests
	bool driverRunning = true;
	bool hooked = true;
	bool hmdPresent = true;
	bool trackerPresent = false;       // a generic tracker with serial "DEMO-TRACKER"
	bool controllerPresent = false;    // a controller "DEMO-CTRL" (candidate calibration probe)
	bool clutterPresent = false;       // a base station "LHB-DEMO" and "MotionPoseVirtualController 0.2.2": never candidates
	bool probeTracking = true;         // the selected probe delivers poses
	bool probeHeld = false;            // ... and is being waved about
	double probeResidualMm = 0.6;      // verification residual of the compensated probe
	bool pivotValid = true;            // the driver could determine the physical pivot
	bool liveEstimates = true;         // publish a running estimate while capturing (settles over ~10 s)
	double referenceShiftCm[3]{};      // telemetry reference point minus physical pivot: forward, down, right
	std::string probeSerial;           // "autocal.device"
	bool markerDevice = false;         // the driver drives a marker device (RGB arrows) ...
	bool markerShown = false;          // ... and it is visible ("startup.show_marker")
	bool stabilizerOn = false;         // "input_stabilizer.enabled"
	double stabilizerStrength = 0.5, translationStrength = 0.5, rotationStrength = 0.5;
	bool telemetryLive = true;         // the motion software publishes its memory-mapped file
	bool anyTelemetryType = false;     // demo app: whichever source is picked delivers the simulated rig's telemetry
	uint32_t failNextSolve = 0;        // AutocalFailure to report on the next solve (0 = none)
	int failSolves = 0;                // ... and on this many solves after it (the same failure)
	uint32_t failExplainedPercent = 31;// "Inconsistent": share of the headset movement the rig explained
	double headMotionMm = 1.0;         // the user's own head movement published with the running estimate (< 0: not published)
	int solves = 0;                    // AutocalCommand::Solve received while capturing
	double residualMm[4] = {1.2, 1.2, 1.2, 1.2}; // verification result per verification run
	bool verifyWorks = true;           // false: verification never accumulates (physical tracker today)
	std::map<std::string, std::string> values; // every setValue() received
	int saves = 0;
	int verifyRuns = 0;
	int recordingStarts = 0;           // AutocalCommand::Start received
	bool lockedReference = false;

	explicit DemoLink(const RigConfig& rig = RigConfig{}) : rig_(rig) {
		status_.hmd.q[0] = 1;
		type_ = TrackerType::Physical;
	}
	RigSim& rig() { return rig_; }
	bool wizardCompleted() const { return completed_; }
	bool active() const { return active_; }
	AutocalState autocalState() const { return state_; }
	double status_duration() const { return duration_; } // seconds actually recorded

	// Advances the simulated world to `now` (seconds). Call before every WizardCore::tick().
	void advance(double now) {
		rig_.step(now);
		const double dt = last_ < 0 ? 0 : now - last_;
		last_ = now;
		++counter_;
		const bool virtualType = type_ != TrackerType::Physical;
		const bool data = virtualType ? telemetryLive && (anyTelemetryType || type_ == rig_.config().type) : trackerPresent;
		const SimDof dof = rig_.telemetry();
		const bool probeSelected = !probeSerial.empty() && controllerPresent;
		const bool probeOk = probeSelected && probeTracking;
		if (state_ == AutocalState::Verifying && active_ && verifyWorks && probeOk) ++verifyProbeSamples_;

		if (state_ == AutocalState::Capturing && data && virtualType && hmdPresent && (!probeSelected || probeOk)) {
			const Pose hmd = rig_.headset();
			if (samples_ == 0) {
				for (size_t i = 0; i < 6; ++i) min_[i] = max_[i] = dof[i];
				first_ = hmd.p;
				boxMin_ = boxMax_ = hmd.p;
			}
			for (size_t i = 0; i < 6; ++i) {
				if (dof[i] < min_[i]) min_[i] = dof[i];
				if (dof[i] > max_[i]) max_[i] = dof[i];
			}
			grow(hmd.p);
			const double d = length(hmd.p - first_);
			sum2_ += d * d;
			samples_ += static_cast<uint32_t>(dt * 200.0 + 0.5) > 0 ? static_cast<uint32_t>(dt * 200.0 + 0.5) : 1u;
			++n_;
			duration_ += dt;
		}
		if (state_ == AutocalState::Verifying && active_ && verifyWorks) {
			if (verifySeconds_ == 0)
				for (size_t i = 0; i < 6; ++i) vmin_[i] = vmax_[i] = dof[i];
			for (size_t i = 0; i < 6; ++i) {
				if (dof[i] < vmin_[i]) vmin_[i] = dof[i];
				if (dof[i] > vmax_[i]) vmax_[i] = dof[i];
			}
			verifySeconds_ += dt;
		}
		if (active_ && virtualType && !data) {
			active_ = false;
			say("Reference data lost; motion compensation deactivated");
		}

		// ---- publish
		Status& s = status_;
		s.flags = kStatusEnabled;
		if (hooked) s.flags |= kStatusHooked;
		if (hmdPresent) s.flags |= kStatusHmdSeen;
		if (active_) s.flags |= kStatusActive;
		if (calibrated_) s.flags |= kStatusCalibrated;
		if (data) s.flags |= kStatusTrackerConnected;
		if (completed_) s.flags |= kStatusWizardCompleted;
		if (lockedReference) s.flags |= kStatusReferenceLocked;
		if (stabilizerOn) s.flags |= kStatusStabilizer;
		if (markerDevice) s.flags |= kStatusMarkerDevice;
		if (markerDevice && markerShown) s.flags |= kStatusMarkerShown;
		s.stabilizerStrength = stabilizerStrength;
		s.translationStrength = translationStrength;
		s.rotationStrength = rotationStrength;
		s.trackerType = static_cast<uint32_t>(type_);
		s.statusCounter = counter_;
		s.uptimeMs = static_cast<uint64_t>(now * 1000.0);
		for (size_t i = 0; i < 6; ++i) {
			s.rig[i] = virtualType && data ? dof[i] : 0.0;
			s.gain[i] = 1;
		}
		const Pose hmd = rig_.headset();
		s.hmd.p[0] = hmd.p.x; s.hmd.p[1] = hmd.p.y; s.hmd.p[2] = hmd.p.z;
		s.hmd.q[0] = hmd.q.w; s.hmd.q[1] = hmd.q.x; s.hmd.q[2] = hmd.q.y; s.hmd.q[3] = hmd.q.z;
		std::memset(s.devices, 0, sizeof(s.devices));
		if (hmdPresent) device(0, 1, "DEMO-HMD");
		if (trackerPresent) device(1, 3, "DEMO-TRACKER");
		if (trackerPresent && type_ == TrackerType::Physical) s.devices[1].role = static_cast<uint8_t>(DeviceRole::Reference);
		if (controllerPresent) device(2, 2, "DEMO-CTRL");
		if (clutterPresent) {
			device(3, 4, "LHB-DEMO");
			device(4, 3, "MotionPoseVirtualController 0.2.2");
			device(5, 2, "LHB-0A1B2C3D");
		}

		AutocalStatus& a = s.autocal;
		const AutocalStatus solved = a;
		a = AutocalStatus{};
		a.state = static_cast<uint32_t>(state_);
		a.cor.q[0] = 1;
		for (double& g : a.gain) g = 1;
		if (state_ == AutocalState::Capturing) {
			a.samples = samples_;
			a.duration = duration_;
			a.hmdTravel = length(boxMax_ - boxMin_);
			for (size_t i = 0; i < 6; ++i) a.range[i] = samples_ ? max_[i] - min_[i] : 0.0;
			if (a.range[5] >= 2.0) a.flags |= kAutocalPitchExcited;
			if (a.range[4] >= 2.0) a.flags |= kAutocalRollExcited;
			if (a.range[3] >= 2.0) a.flags |= kAutocalYawExcited;
			if ((a.flags & 7u) && duration_ >= 5.0) a.flags |= kAutocalReady;
			if (liveEstimates && (a.flags & kAutocalReady) && duration_ >= 6.0) {
				// like the driver: a new estimate about once a second, wandering less and less
				const double t = std::floor(duration_);
				const double wander = 6.0 * std::exp(-(t - 6.0) / 2.5);
				a.flags |= kAutocalLiveEstimate;
				if (headMotionMm >= 0) a.headMotion = static_cast<uint32_t>(headMotionMm * 10.0 + 0.5) + 1u;
				rig_.truthOffsets(a.pivotForward, a.pivotDown, a.pivotRight);
				a.pivotDown += wander * std::cos(t);
				a.pivotForward += 0.6 * wander * std::sin(1.7 * t);
				a.pivotValid = pivotValid ? 1u : 0u;
				a.offsetForward = a.pivotForward + referenceShiftCm[0];
				a.offsetDown = a.pivotDown + referenceShiftCm[1];
				a.offsetRight = a.pivotRight + referenceShiftCm[2];
				a.latencyMs = 65.0;
				const RigConfig& c = rig_.config();
				for (size_t i = 3; i < 6; ++i) {
					a.gain[i] = c.gain[i];
					if (a.range[i] >= 2.0) a.flags |= 1u << (kAutocalGainShift + i);
				}
				a.cor.p[0] = c.cor.p.x; a.cor.p[1] = c.cor.p.y - wander * 0.01; a.cor.p[2] = c.cor.p.z;
				a.cor.q[0] = c.cor.q.w; a.cor.q[1] = c.cor.q.x; a.cor.q[2] = c.cor.q.y; a.cor.q[3] = c.cor.q.z;
				a.pivotWorld[0] = a.cor.p[0]; a.pivotWorld[1] = a.cor.p[1]; a.pivotWorld[2] = a.cor.p[2];
			}
		} else if (state_ != AutocalState::Idle) {
			a = solved; // keep the result published at solve time
			a.state = static_cast<uint32_t>(state_);
			a.verifySeconds = verifySeconds_;
			if (verifySeconds_ > 0) {
				const double r = residualMm[verifyRuns < 4 ? (verifyRuns > 0 ? verifyRuns - 1 : 0) : 3];
				a.verifyRmsMm = r;
				a.verifyMaxMm = r * 2.3;
				a.verifyRmsDeg = r * 0.05;
				a.verifyMaxDeg = r * 0.12;
				for (size_t i = 0; i < 6; ++i) a.verifyRigRange[i] = vmax_[i] - vmin_[i];
				a.verifyProbeSamples = verifyProbeSamples_;
				a.verifyProbeRmsMm = verifyProbeSamples_ ? probeResidualMm : 0.0;
				a.verifyProbeMaxMm = verifyProbeSamples_ ? probeResidualMm * 2.1 : 0.0;
			}
		}
		a.probeDevice = probeSelected ? 2u : 0xFFFFFFFFu;
		a.probeFresh = probeOk ? 1u : 0u;
		a.probe = PoseStatus{};
		a.probe.q[0] = 1;
		if (probeOk) {
			Pose p = rig_.controllerOnRig();
			if (probeHeld) p.p += Vec3{0.2 * std::sin(3.0 * now), 0.3 + 0.1 * std::cos(2.0 * now), 0.0};
			a.probe.p[0] = p.p.x; a.probe.p[1] = p.p.y; a.probe.p[2] = p.p.z;
			a.probe.q[0] = p.q.w; a.probe.q[1] = p.q.x; a.probe.q[2] = p.q.y; a.probe.q[3] = p.q.z;
		}
		std::snprintf(s.message, sizeof(s.message), "%s", message_.c_str());
	}

	// ---- DriverLink
	bool connect() override { return connected_ = driverRunning; }
	void disconnect() override { connected_ = false; }
	bool connected() const override { return connected_ && driverRunning; }
	bool status(Status& out) const override {
		if (!connected()) return false;
		out = status_;
		return true;
	}
	bool alive() const override { return connected(); }

	bool sendAction(Action action) override {
		if (!connected()) return false;
		if (action == Action::Calibrate) {
			const bool virtualType = type_ != TrackerType::Physical;
			if (virtualType ? (telemetryLive && hmdPresent) : trackerPresent) {
				calibrated_ = true;
				say("Calibrated");
			} else {
				say("Calibration failed: no data from the reference tracker");
			}
		} else if (action == Action::SaveConfig) {
			++saves;
			say("Configuration saved");
		}
		return true;
	}
	bool setActive(bool on) override {
		if (!connected()) return false;
		if (on && !calibrated_) return sendAction(Action::Calibrate) && (active_ = calibrated_, true);
		active_ = on;
		say(on ? "Motion compensation activated (remote)" : "Motion compensation deactivated (remote)");
		return true;
	}
	bool setValue(const std::string& key, const std::string& value) override {
		if (!connected()) return false;
		values[key] = value;
		if (key == "tracker.type") {
			const char* names[] = {"physical", "yaw", "srs", "flypt", "rotovr"};
			for (uint32_t i = 0; i < 5; ++i)
				if (value == names[i]) type_ = static_cast<TrackerType>(i);
		} else if (key == "startup.wizard_completed") {
			completed_ = value == "1";
		} else if (key == "startup.show_marker") {
			markerShown = value == "1";
		} else if (key == "input_stabilizer.enabled") {
			stabilizerOn = value == "1";
		} else if (key == "input_stabilizer.strength") {
			stabilizerStrength = std::atof(value.c_str());
		} else if (key == "translation_filter.strength") {
			translationStrength = std::atof(value.c_str());
		} else if (key == "rotation_filter.strength") {
			rotationStrength = std::atof(value.c_str());
		} else if (key == "autocal.device") {
			probeSerial = value;
		} else if (key == "tracker.load_ref_pose_from_file") {
			lockedReference = value == "1";
		}
		say("Set " + key + " = " + value);
		return true;
	}
	bool sendAutocal(AutocalCommand command, bool lockReference) override {
		if (!connected()) return false;
		AutocalStatus& a = status_.autocal;
		switch (command) {
		case AutocalCommand::Start:
			if (type_ == TrackerType::Physical) {
				say("Automatic calibration is for motion-software telemetry; a physical tracker needs none");
				break;
			}
			active_ = false;
			++recordingStarts;
			state_ = AutocalState::Capturing;
			samples_ = 0;
			n_ = 0;
			duration_ = 0;
			sum2_ = 0;
			verifySeconds_ = 0;
			say("Automatic calibration: recording");
			break;
		case AutocalCommand::Cancel:
			state_ = AutocalState::Idle;
			say("Automatic calibration cancelled");
			break;
		case AutocalCommand::Solve: {
			if (state_ != AutocalState::Capturing) break;
			a = AutocalStatus{};
			a.cor.q[0] = 1;
			double rot = 0;
			for (size_t i = 3; i < 6; ++i) rot = std::fmax(rot, max_[i] - min_[i]);
			uint32_t failure = failNextSolve;
			if (failSolves > 0) --failSolves;
			else failNextSolve = 0;
			++solves;
			if (!failure && samples_ < 400) failure = 1; // TooFewSamples
			if (!failure && rot < 0.5) failure = 2;      // NoRigMotion
			a.solveInfo = static_cast<uint32_t>(solves) << kSolveInfoAttemptShift;
			if (failure) {
				a.failure = failure;
				if (failure == 4) a.solveInfo |= (failExplainedPercent + 1u) | (kAutocalRejectExplained << kSolveInfoRejectShift);
				state_ = AutocalState::Failed;
				say("Automatic calibration failed");
				break;
			}
			const RigConfig& c = rig_.config();
			rig_.truthOffsets(a.pivotForward, a.pivotDown, a.pivotRight);
			a.pivotForward += 0.4;
			a.pivotDown -= 0.3;
			a.pivotValid = pivotValid ? 1u : 0u;
			a.offsetForward = a.pivotForward + referenceShiftCm[0];
			a.offsetDown = a.pivotDown + referenceShiftCm[1];
			a.offsetRight = a.pivotRight + referenceShiftCm[2];
			{
				// world position of the telemetry reference point
				const Vec3 shift{referenceShiftCm[2] / 100.0, -referenceShiftCm[1] / 100.0, -referenceShiftCm[0] / 100.0};
				const Vec3 p = transform(c.cor, shift);
				a.cor.p[0] = p.x; a.cor.p[1] = p.y; a.cor.p[2] = p.z;
				a.cor.q[0] = c.cor.q.w; a.cor.q[1] = c.cor.q.x; a.cor.q[2] = c.cor.q.y; a.cor.q[3] = c.cor.q.z;
				a.pivotWorld[0] = c.cor.p.x; a.pivotWorld[1] = c.cor.p.y; a.pivotWorld[2] = c.cor.p.z;
				a.offsetYaw = -2.0;
			}
			for (size_t i = 0; i < 6; ++i) {
				const bool excited = (i >= 3 ? max_[i] - min_[i] >= 2.0 : max_[i] - min_[i] >= 5.0);
				a.gain[i] = excited ? c.gain[i] : 1.0;
				if (excited) a.flags |= 1u << (kAutocalGainShift + i);
			}
			const bool pitch = max_[5] - min_[5] >= 2.0, roll = max_[4] - min_[4] >= 2.0, yaw = max_[3] - min_[3] >= 2.0;
			if (roll || yaw) a.flags |= kAutocalCorRight;
			if (pitch || roll) a.flags |= kAutocalCorUp;
			if (pitch || yaw) a.flags |= kAutocalCorForward;
			a.latencyMs = (c.delay + c.tau) * 1000.0;
			a.rmsBeforeMm = n_ ? std::sqrt(sum2_ / n_) * 1000.0 : 0.0;
			a.rmsAfterMm = 0.9;
			a.rmsRotBeforeDeg = rot * 0.35;
			a.rmsRotAfterDeg = 0.15;
			a.solveInfo |= 97u; // 96 % explained
			state_ = AutocalState::Solved;
			say("Automatic calibration solved");
			break;
		}
		case AutocalCommand::Apply:
			if (state_ != AutocalState::Solved && state_ != AutocalState::Verified) break;
			lockedReference = lockReference;
			calibrated_ = true;
			active_ = true;
			verifySeconds_ = 0;
			state_ = AutocalState::Applied;
			say("Motion compensation activated (automatic calibration applied)");
			break;
		case AutocalCommand::VerifyStart:
			if (!active_) {
				say("Activate motion compensation before verifying");
				break;
			}
			verifySeconds_ = 0;
			verifyProbeSamples_ = 0;
			++verifyRuns;
			state_ = AutocalState::Verifying;
			break;
		case AutocalCommand::VerifyStop:
			if (state_ == AutocalState::Verifying) state_ = AutocalState::Verified;
			break;
		default: break;
		}
		return true;
	}

private:
	void say(const std::string& text) { message_ = text; }
	void device(size_t index, uint8_t deviceClass, const char* serial) {
		DeviceStatus& d = status_.devices[index];
		d.present = 1;
		d.deviceClass = deviceClass;
		std::snprintf(d.serial, sizeof(d.serial), "%s", serial);
	}
	void grow(const Vec3& p) {
		boxMin_ = {std::fmin(boxMin_.x, p.x), std::fmin(boxMin_.y, p.y), std::fmin(boxMin_.z, p.z)};
		boxMax_ = {std::fmax(boxMax_.x, p.x), std::fmax(boxMax_.y, p.y), std::fmax(boxMax_.z, p.z)};
	}

	RigSim rig_;
	Status status_{};
	bool connected_ = false;
	TrackerType type_;
	bool active_ = false, calibrated_ = false, completed_ = false;
	AutocalState state_ = AutocalState::Idle;
	double last_ = -1;
	uint64_t counter_ = 0;
	std::string message_ = "Started (demo)";
	// capture
	uint32_t samples_ = 0;
	int n_ = 0;
	double duration_ = 0, sum2_ = 0;
	double min_[6]{}, max_[6]{};
	Vec3 first_, boxMin_, boxMax_;
	// verify
	double verifySeconds_ = 0;
	uint32_t verifyProbeSamples_ = 0;
	double vmin_[6]{}, vmax_[6]{};
};

} // namespace ovrmc::wizard
