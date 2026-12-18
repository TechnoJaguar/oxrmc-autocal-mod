// Automatic calibration of a virtual tracker: finds the rig's centre of rotation (COR), heading,
// telemetry gains/signs and telemetry latency from a recording of
//   - the rig telemetry the motion software publishes (Dof, as read by VirtualTracker), and
//   - the raw (uncompensated) headset pose,
// taken while the rig performs small test movements and the user holds their head still against
// the seat. Pure math: no OpenVR, no I/O. Not thread-safe (owned by the service thread).
//
// Model:   Hmd(t) = Cor * Rig(gain .* dof(t - latency)) * Mount
//   Cor    : COR pose in the tracking universe; orientation is yaw-only (the rig's heading)
//   Rig    : VirtualTracker::rigPose(type, dof, constantPitch)  (rig pose in the COR's frame)
//   gain   : per-DOF factor between reported and actual movement (negative = inverted axis)
//   latency: seconds by which the real rig lags the telemetry (negative: telemetry lags the rig)
//   Mount  : constant pose of the headset relative to the moving platform
#pragma once
#include <memory>
#include <string>
#include "../shared/math.h"
#include "../shared/settings.h"

namespace ovrmc {

struct AutocalSample {
	double time = 0; // seconds, monotonic
	Dof rig{};       // raw telemetry (mm / degrees), DofIndex order
	Pose hmd;        // raw headset pose, tracking universe
};

struct AutocalProgress {
	int samples = 0;
	double duration = 0;        // seconds covered by the recording
	Dof range{};                // peak-to-peak telemetry seen per DOF (mm / degrees)
	double hmdTravel = 0;       // peak-to-peak headset travel, metres
	bool pitchExcited = false;  // enough pitch movement recorded to solve with
	bool rollExcited = false;
	bool yawExcited = false;
	bool readyToSolve = false;  // at least two rotational axes excited (or one, with reduced result)
};

enum class AutocalFailure {
	None = 0,
	TooFewSamples,     // recording too short
	NoRigMotion,       // telemetry never moved: motion software not running / not publishing
	NoHeadsetMotion,   // telemetry moved but the headset did not: rig not actually moving
	Inconsistent,      // headset motion does not follow the telemetry (user moved their head, wrong source)
};

struct AutocalResult {
	AutocalFailure failure = AutocalFailure::None;
	bool ok() const { return failure == AutocalFailure::None; }

	Pose cor;                    // solved COR pose (yaw-only orientation)
	// The same COR expressed the way TrackerSettings stores it, relative to `hmdNeutral`
	// (the headset pose with the rig at neutral): cm / degrees.
	double offsetForward = 0, offsetDown = 0, offsetRight = 0, offsetYaw = 0;
	Pose hmdNeutral;             // estimated headset pose with the rig at neutral
	Dof gain{1, 1, 1, 1, 1, 1};  // per DOF; 1 for DOFs that were not excited
	bool solved[kDofCount]{};    // which DOF gains were actually estimated
	// COR components (in the rig's own frame) that the recorded movements could not determine
	// are taken from the configured offsets passed to reset() and are flagged here.
	bool corRightDetermined = false;   // needs roll or yaw movement
	bool corUpDetermined = false;      // needs pitch or roll movement
	bool corForwardDetermined = false; // needs pitch or yaw movement
	double latency = 0;          // seconds, see the model above; clamped to +-0.25
	// Quality: headset movement (RMS distance / angle from its neutral pose) before and after
	// applying the solved model to the same recording.
	double rmsBefore = 0, rmsAfter = 0;        // metres
	double rmsRotBefore = 0, rmsRotAfter = 0;  // radians

	// Diagnostics, for the log and for telling the user why a recording was rejected. samples, duration
	// and telemetryRange are always filled; the others once the fit has run (also when it is then rejected).
	int samples = 0;
	double duration = 0;         // seconds
	Dof telemetryRange{};        // peak-to-peak per DOF (mm / degrees)
	double explained = 0;        // 0..1: share of the (whitened) headset movement the model explains
	double corDistance = 0;      // metres between the solved COR and the neutral headset pose
	uint32_t rejected = 0;       // AutocalReject bits (shared/protocol.h): the plausibility checks that failed
};

// Limits of the plausibility checks behind AutocalFailure::Inconsistent.
constexpr double kAutocalMinExplained = 0.5;                     // AutocalResult::explained must reach this
constexpr double kAutocalGainMin = 0.2, kAutocalGainMax = 5.0;   // plausible |gain|
constexpr double kAutocalMaxCorDistance = 3.0;                   // metres

class Autocal {
public:
	Autocal();
	~Autocal();

	// Starts a new recording. Uses tracker.type, tracker.constantPitch and, as the fallback for
	// undetermined COR components, tracker.offsetForward/Down/Right/Yaw.
	void reset(const TrackerSettings& tracker);
	// Adds a sample (expected at 100-500 Hz; at most ~10 minutes are kept, older data is thinned).
	void add(const AutocalSample& sample);
	AutocalProgress progress() const;
	// Solves from everything recorded so far. May take tens of milliseconds.
	AutocalResult solve() const;

	// Residual headset movement if `result` were applied to this recording (same metrics as
	// rmsAfter / rmsRotAfter). Lets a caller score a recording made after applying a result.
	void evaluate(const AutocalResult& result, double& rmsPos, double& rmsRot) const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

// Why a solve failed, in plain words with the numbers behind it ("" when it did not fail), e.g.
// "the rig's movement explains only 31 % of the headset's movement (needs 50 %)". At most ~110 characters
// for a single cause; several causes are joined with "; ".
std::string autocalFailureReason(const AutocalResult& result);
// One line for the log about a finished solve, successful or not: outcome, reason, and every number
// needed to judge the recording from a user's log file.
std::string autocalSummary(const AutocalResult& result);

} // namespace ovrmc
