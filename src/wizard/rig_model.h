// A simulated motion rig with a seated person and the "motion software" that drives it. Used by
// the rig simulator (tests/rig_sim.cpp), by the wizard's --demo backend and by the unit tests.
// Header-only; depends on shared/math.h only. Not thread-safe except command().
//
//   telemetry(t)  = what the motion software publishes (commanded rig pose, mm / degrees)
//   actual(t)     = gain .* lag(telemetry)(t)        lag = pure delay + first-order
//   headset(t)    = cor * rigPose(type, actual) * mount * wobble(t)
#pragma once
#include <array>
#include <cmath>
#include <deque>
#include <mutex>

#include "../shared/math.h"
#include "../shared/protocol.h"
#include "motion_packets.h"

namespace ovrmc::wizard {

using SimDof = std::array<double, 6>; // sway, surge, heave (mm), yaw, roll, pitch (degrees)

// Mirror of core/virtual_tracker.cpp VirtualTracker::rigPose() (constant pitch 0).
inline Pose simRigPose(TrackerType type, const SimDof& dof) {
	const double p = dof[5] * kDegToRad, y = dof[3] * kDegToRad, r = dof[4] * kDegToRad;
	Pose rig;
	switch (type) {
	case TrackerType::RotoVr: rig.q = fromEuler({-p, y, r}); break;
	case TrackerType::Yaw: rig.q = fromEuler({-p, -y, r}); break;
	case TrackerType::FlyPt: rig.q = fromEuler({p, y, -r}); break;
	case TrackerType::Srs: rig.q = fromEuler({-p, y, r}); break;
	default: return rig;
	}
	if (type == TrackerType::FlyPt || type == TrackerType::Srs)
		rig.p = rotate(rig.q, {dof[0] / 1000.0, dof[2] / 1000.0, dof[1] / -1000.0});
	return rig;
}

struct RigConfig {
	TrackerType type = TrackerType::Srs;
	// Ground truth. Default: pivot 47 cm below, 23 cm behind, 2 cm right of the headset.
	Pose cor{{0.35, 0.55, -0.20}, fromAxisAngle({0, 1, 0}, 20.0 * kDegToRad)};
	Pose mount{{-0.02, 0.47, -0.23}, fromEuler({-3.0 * kDegToRad, 2.0 * kDegToRad, 1.0 * kDegToRad})};
	SimDof gain{1, 1, 1, 1, 1, 1};  // actual movement per reported movement (negative: telemetry inverted)
	double delay = 0.040;           // s, pure actuator delay
	double tau = 0.025;             // s, first-order actuator lag
	double wobblePosMm = 1.0;       // head wobble, peak per component (low frequency)
	double wobbleRotDeg = 0.3;
	// "profile" of the motion software: game telemetry -> rig command
	double rollDegPerG = 10.0, pitchDegPerG = 9.0; // DiRT packets: from lateral / longitudinal g
	double degPerDeg = 0.7;                        // SRS API packets: from the car's roll / pitch angle
	double yawDegPerDeg = 0.0;                     // rig yaw per degree of the car's heading / slip angle; 0 = the rig has no yaw axis
	bool invertRoll = false, invertPitch = false;
	double selfTestRollDeg = 5.0, selfTestPitchDeg = 4.0, selfTestYawDeg = 4.0; // the yaw test only runs on a rig with a yaw axis
	// SimHub-style telemetry: the motion software reports the movement of a reference point (e.g. the
	// seat base) that is NOT the physical pivot, i.e. translations coupled to the rotations. Position
	// of that point relative to the pivot, rig frame, metres. Zero = telemetry referenced to the pivot.
	Vec3 telemetryRef{0, 0, 0};
};

class RigSim {
public:
	explicit RigSim(const RigConfig& config = RigConfig{}) : cfg_(config) {}

	const RigConfig& config() const { return cfg_; }

	// Built-in roll test followed by a pitch test, looping (like starting the tests in SimHub).
	void setSelfTest(bool on) {
		std::lock_guard lock(mutex_);
		if (on && !selfTest_) selfTestStart_ = -1; // latch at the next step
		selfTest_ = on;
	}
	bool selfTest() const {
		std::lock_guard lock(mutex_);
		return selfTest_;
	}
	// Game telemetry received (UDP listener thread). Thread-safe.
	void command(const MotionCommand& c) {
		std::lock_guard lock(mutex_);
		lastCommand_ = c;
		commandAge_ = 0;
		haveCommand_ = true;
		++commandCount_;
	}
	// Changes the motion software's profile on the fly (tests: a rig that suddenly answers much more strongly).
	void setProfile(double rollDegPerG, double pitchDegPerG) {
		std::lock_guard lock(mutex_);
		cfg_.rollDegPerG = rollDegPerG;
		cfg_.pitchDegPerG = pitchDegPerG;
	}
	uint64_t commandCount() const {
		std::lock_guard lock(mutex_);
		return commandCount_;
	}

	// Advances the simulation to `now` (seconds, monotonic) in 1 ms steps.
	void step(double now) {
		if (!started_) {
			started_ = true;
			time_ = now;
		}
		int guard = 0;
		while (time_ + kStep <= now && guard++ < 2000) advance();
		if (guard >= 2000) time_ = now; // long stall: skip ahead
	}

	SimDof telemetry() const { return telemetry_; }  // what the motion software publishes
	SimDof actual() const { return actual_; }        // what the platform really does
	// The platform only ever rotates about its physical pivot (cfg.cor).
	Pose platform() const { return compose(cfg_.cor, simRigPose(cfg_.type, {0, 0, 0, actual_[3], actual_[4], actual_[5]})); }
	// A controller resting on the rig: rigid, no wobble.
	Pose controllerOnRig() const { return compose(platform(), Pose{{0.12, 0.25, -0.05}, fromEuler({-1.2, 0.4, 0.3})}); }
	// The telemetry reference point the way the driver's settings express it (cm relative to the neutral headset).
	void referenceOffsets(double& forward, double& down, double& right) const {
		const Pose hmd = headsetNeutral();
		const Vec3 local = rotate(conj(yawOnly(hmd.q)), transform(cfg_.cor, cfg_.telemetryRef) - hmd.p);
		right = local.x * 100.0;
		down = -local.y * 100.0;
		forward = -local.z * 100.0;
	}
	Pose headset() const { return compose(compose(platform(), cfg_.mount), wobble_); }
	Pose headsetNeutral() const { return compose(cfg_.cor, cfg_.mount); }
	// A tracker bolted to the platform (physical-tracker scenario).
	Pose trackerOnRig() const { return compose(platform(), Pose{{0.30, -0.10, 0.25}, fromEuler({0.2, 0.9, -0.1})}); }
	double time() const { return time_; }
	// Head wobble statistics since the last resetWobbleStats(): RMS distance from the neutral pose.
	double wobbleRmsMm() const { return wobbleN_ ? std::sqrt(wobbleSum2_ / static_cast<double>(wobbleN_)) * 1000.0 : 0.0; }
	void resetWobbleStats() { wobbleSum2_ = 0; wobbleN_ = 0; }

	// The COR the way the driver's settings express it: cm relative to the neutral headset pose.
	void truthOffsets(double& forward, double& down, double& right) const {
		const Pose hmd = headsetNeutral();
		const Vec3 local = rotate(conj(yawOnly(hmd.q)), cfg_.cor.p - hmd.p);
		right = local.x * 100.0;
		down = -local.y * 100.0;
		forward = -local.z * 100.0;
	}

private:
	static constexpr double kStep = 0.001;

	static double fade(double t, double length, double ramp) {
		if (t <= 0 || t >= length) return 0;
		if (t < ramp) return 0.5 * (1 - std::cos(kPi * t / ramp));
		if (t > length - ramp) return 0.5 * (1 - std::cos(kPi * (length - t) / ramp));
		return 1;
	}

	void advance() {
		time_ += kStep;
		// ---- motion software: target for roll / pitch
		double targetRoll = 0, targetPitch = 0, targetYaw = 0;
		{
			std::lock_guard lock(mutex_);
			if (selfTest_) {
				if (selfTestStart_ < 0) selfTestStart_ = time_;
				const double t = std::fmod(time_ - selfTestStart_, cfg_.yawDegPerDeg != 0 ? 38.0 : 26.0);
				targetRoll = cfg_.selfTestRollDeg * fade(t, 10.0, 1.5) * std::sin(2 * kPi * 0.3 * t);
				targetPitch = cfg_.selfTestPitchDeg * fade(t - 12.0, 10.0, 1.5) * std::sin(2 * kPi * 0.25 * (t - 12.0));
				if (cfg_.yawDegPerDeg != 0) targetYaw = cfg_.selfTestYawDeg * fade(t - 24.0, 10.0, 1.5) * std::sin(2 * kPi * 0.25 * (t - 24.0));
			}
			if (haveCommand_) {
				commandAge_ += kStep;
				if (commandAge_ < 0.5) { // the "game" is alive
					const MotionCommand& c = lastCommand_;
					const double roll = c.fromSrs ? cfg_.degPerDeg * c.rollDeg : cfg_.rollDegPerG * c.lateralG;
					const double pitch = c.fromSrs ? cfg_.degPerDeg * c.pitchDeg : cfg_.pitchDegPerG * c.longitudinalG;
					targetRoll += cfg_.invertRoll ? -roll : roll;
					targetPitch += cfg_.invertPitch ? -pitch : pitch;
					targetYaw += cfg_.yawDegPerDeg * c.yawDeg;
				}
			}
		}
		// smoothing of the profile: first order (0.1 s) with a 30 deg/s rate limit
		auto follow = [](double& value, double target) {
			double d = (target - value) * (1.0 - std::exp(-kStep / 0.1));
			const double limit = 30.0 * kStep;
			if (d > limit) d = limit;
			if (d < -limit) d = -limit;
			value += d;
		};
		follow(telemetry_[4], targetRoll);
		follow(telemetry_[5], targetPitch);
		if (cfg_.yawDegPerDeg != 0) follow(telemetry_[3], targetYaw);

		// Coupled translations: movement of the reference point s under the reported rotation q, in the
		// convention of the driver's model  x' = q * (x + d)  ->  d = s - q^-1 * s.
		if (cfg_.telemetryRef.x != 0 || cfg_.telemetryRef.y != 0 || cfg_.telemetryRef.z != 0) {
			const Quat q = simRigPose(cfg_.type, {0, 0, 0, telemetry_[3], telemetry_[4], telemetry_[5]}).q;
			const Vec3 d = cfg_.telemetryRef - rotate(conj(q), cfg_.telemetryRef);
			telemetry_[0] = d.x * 1000.0;  // sway
			telemetry_[2] = d.y * 1000.0;  // heave
			telemetry_[1] = -d.z * 1000.0; // surge
		}

		// ---- actuators: delay line + first-order lag, then the true gain
		history_.push_back(telemetry_);
		const size_t delaySteps = static_cast<size_t>(cfg_.delay / kStep + 0.5);
		SimDof delayed = history_.front();
		if (history_.size() > delaySteps + 1) history_.pop_front();
		const double alpha = cfg_.tau > 0 ? 1.0 - std::exp(-kStep / cfg_.tau) : 1.0;
		for (size_t i = 0; i < 6; ++i) {
			lagged_[i] += (delayed[i] - lagged_[i]) * alpha;
			actual_[i] = cfg_.gain[i] * lagged_[i];
		}

		// ---- seated person: small slow head movement relative to the seat
		const double t = time_;
		const double a = cfg_.wobblePosMm / 1000.0, r = cfg_.wobbleRotDeg * kDegToRad;
		wobble_.p = {a * (0.7 * std::sin(2 * kPi * 0.21 * t + 0.4) + 0.3 * std::sin(2 * kPi * 0.47 * t)),
		             a * (0.6 * std::sin(2 * kPi * 0.17 * t + 1.3) + 0.4 * std::sin(2 * kPi * 0.39 * t + 2.0)),
		             a * (0.7 * std::sin(2 * kPi * 0.26 * t + 2.2) + 0.3 * std::sin(2 * kPi * 0.53 * t + 0.7))};
		wobble_.q = fromEuler({r * 0.6 * std::sin(2 * kPi * 0.19 * t + 0.9), r * 0.7 * std::sin(2 * kPi * 0.23 * t),
		                       r * 0.4 * std::sin(2 * kPi * 0.31 * t + 1.7)});
		wobbleSum2_ += dot(wobble_.p, wobble_.p);
		++wobbleN_;
	}

	RigConfig cfg_;
	mutable std::mutex mutex_;
	bool selfTest_ = false;
	double selfTestStart_ = -1;
	MotionCommand lastCommand_;
	bool haveCommand_ = false;
	double commandAge_ = 0;
	uint64_t commandCount_ = 0;

	bool started_ = false;
	double time_ = 0;
	SimDof telemetry_{}, lagged_{}, actual_{};
	std::deque<SimDof> history_;
	Pose wobble_;
	double wobbleSum2_ = 0;
	uint64_t wobbleN_ = 0;
};

} // namespace ovrmc::wizard
