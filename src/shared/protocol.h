// Shared-memory contract between the driver (server) and clients (CLI, panel, 3rd-party tools).
// Plain C layout, fixed-width types only. Bump kProtocolVersion on any layout change.
//
//   File mapping : "Local\\OVRMC_Control_v3"   (created by the driver, sizeof(ControlBlock))
//   Named mutex  : "Local\\OVRMC_Control_Mutex" (clients hold it while enqueueing a command)
//
// Commands: single consumer (driver), multiple producers (clients, serialised by the mutex).
//   A client writes commands[writeIndex % kCommandSlots] and then increments writeIndex
//   (InterlockedIncrement). The driver consumes while readIndex != writeIndex.
// Status: seqlock. The driver increments statusSeq (odd = write in progress), writes, increments
//   again. Readers copy and retry until they see the same even value before and after.
#pragma once
#include <cstdint>

namespace ovrmc {

constexpr wchar_t kControlMappingName[] = L"Local\\OVRMC_Control_v3";
constexpr wchar_t kControlMutexName[] = L"Local\\OVRMC_Control_Mutex";
constexpr uint32_t kProtocolMagic = 0x434D564F; // 'OVMC'
constexpr uint32_t kProtocolVersion = 3;
constexpr uint32_t kCommandSlots = 64;
constexpr uint32_t kMaxDevices = 64;

enum class TrackerType : uint32_t { Physical = 0, Yaw = 1, Srs = 2, FlyPt = 3, RotoVr = 4 };

// User actions. Triggered by keyboard shortcut or by a client command.
enum class Action : uint32_t {
	None = 0,
	ToggleActive,          // activate / deactivate compensation (calibrates first if needed)
	Calibrate,             // (re)set the reference pose
	LockReferencePose,     // save current reference pose and reuse it on later calibrations
	ReleaseReferencePose,
	TranslationFilterInc, TranslationFilterDec,
	RotationFilterInc, RotationFilterDec,
	ToggleStabilizer, StabilizerInc, StabilizerDec,
	OffsetForward, OffsetBack, OffsetUp, OffsetDown, OffsetRight, OffsetLeft,
	RotateRight, RotateLeft,
	TogglePoseModifier,
	ToggleControllers,     // toggle compensation of controllers/other devices
	SaveConfig, ReloadConfig,
	ToggleVerboseLogging,
	ToggleRecording,
	LogTrackerPose,
	Count
};

enum class CommandType : uint32_t {
	None = 0,
	Action = 1,     // action = Action id, flags bit0 = fast modifier
	SetValue = 2,   // text = "section.key=value" using the ini key names, e.g. "translation_filter.strength=0.7"
	SetActive = 3,  // value != 0 -> activate, 0 -> deactivate (explicit, unlike the toggle)
	Autocal = 4,    // action = AutocalCommand; for Apply, flags bit0 = lock the solved reference pose
};

// Automatic COR calibration for virtual trackers (see core/autocal.h). Typical sequence:
// Start -> (rig performs test moves) -> Solve -> Apply -> VerifyStart -> (moves again) -> VerifyStop.
enum class AutocalCommand : uint32_t {
	Start = 1,        // deactivate compensation and start recording telemetry + raw headset pose
	Cancel = 2,       // stop and discard
	Solve = 3,        // stop recording and solve; result appears in Status.autocal
	Apply = 4,        // write the solved COR / gains / latency into the settings, calibrate, save, activate
	VerifyStart = 5,  // start measuring residual movement of the compensated headset pose
	VerifyStop = 6,
	Count
};

enum class AutocalState : uint32_t { Idle = 0, Capturing, Solved, Failed, Applied, Verifying, Verified };

enum AutocalFlags : uint32_t {
	kAutocalPitchExcited = 1u << 0,
	kAutocalRollExcited = 1u << 1,
	kAutocalYawExcited = 1u << 2,
	kAutocalReady = 1u << 3,            // enough movement recorded to solve
	kAutocalCorRight = 1u << 4,         // COR component determined by the recording
	kAutocalCorUp = 1u << 5,
	kAutocalCorForward = 1u << 6,
	kAutocalLiveEstimate = 1u << 7,     // while Capturing: the result fields hold a running estimate (updated ~1 Hz)
	kAutocalGainShift = 8,              // bits 8..13: gain solved for DOF (sway, surge, heave, yaw, roll, pitch)
};

// AutocalStatus.solveInfo: bits 0..7 = share of the headset's movement that the solved model explains, in
// percent, plus 1 (0 = not known); bits 8..15 = AutocalReject bits (which plausibility checks failed);
// bits 16..31 = number of this Solve since the driver started (1 = first).
enum AutocalReject : uint32_t {
	kAutocalRejectNotFinite = 1u << 0,   // the fit produced no usable numbers
	kAutocalRejectGain = 1u << 1,        // a telemetry gain outside 0.2 .. 5
	kAutocalRejectCorDistance = 1u << 2, // reference point more than 3 m from the headset
	kAutocalRejectExplained = 1u << 3,   // the rig's movement explains less than half of the headset's
};
constexpr uint32_t kSolveInfoExplainedMask = 0xFFu;
constexpr uint32_t kSolveInfoRejectShift = 8, kSolveInfoRejectMask = 0xFFu;
constexpr uint32_t kSolveInfoAttemptShift = 16;

struct Command {
	uint32_t type;      // CommandType
	uint32_t action;    // Action
	uint32_t flags;
	uint32_t reserved;
	double value;
	char text[104];     // NUL-terminated
};

enum StatusFlags : uint32_t {
	kStatusEnabled = 1u << 0,           // master switch on
	kStatusHooked = 1u << 1,            // pose hook installed
	kStatusActive = 1u << 2,            // compensation currently applied
	kStatusCalibrated = 1u << 3,
	kStatusReferenceLocked = 1u << 4,
	kStatusTrackerConnected = 1u << 5,  // reference data arriving
	kStatusHmdSeen = 1u << 6,
	kStatusStabilizer = 1u << 7,
	kStatusModifier = 1u << 8,
	kStatusRecording = 1u << 9,
	kStatusControllers = 1u << 10,
	kStatusAutoActivatePending = 1u << 11,
	kStatusWizardCompleted = 1u << 12,
	kStatusMarkerDevice = 1u << 13,     // a marker device (motionPose virtual controller) is present and driven by us
	kStatusOpenXr = 1u << 15,           // the server is the OpenXR API layer (inside the game), not the SteamVR driver
	kStatusRoomChanged = 1u << 16,      // room setup was redone since the reference pose was locked: check it before use
	kStatusMarkerShown = 1u << 14,      // [startup] show_marker: the marker device is visible  // the setup wizard has been completed ([startup] wizard_completed)
};

enum class DeviceRole : uint8_t { None = 0, Reference = 1, Compensated = 2 };

struct DeviceStatus {
	uint8_t present;    // 1 if this OpenVR id has been seen
	uint8_t deviceClass;// vr::ETrackedDeviceClass
	uint8_t role;       // DeviceRole
	uint8_t reserved;
	char serial[60];    // NUL-terminated
};

struct PoseStatus { // position in metres, quaternion w,x,y,z
	double p[3];
	double q[4];
};

struct AutocalStatus {
	uint32_t state;             // AutocalState
	uint32_t failure;           // AutocalFailure (core/autocal.h) when state == Failed
	uint32_t samples;
	uint32_t flags;             // AutocalFlags
	double duration;            // seconds recorded
	double range[6];            // peak-to-peak telemetry per DOF while capturing (mm / degrees)
	double hmdTravel;           // peak-to-peak headset travel while capturing, metres
	// result (state >= Solved)
	PoseStatus cor;
	double offsetForward, offsetDown, offsetRight, offsetYaw; // cm / degrees
	double gain[6];             // DOF order: sway, surge, heave, yaw, roll, pitch
	double latencyMs;
	// Physical pivot: the point of the rig that stays (nearly) still during the recorded moves,
	// relative to the headset like the offsets (cm). Differs from the COR above when the motion
	// software publishes translations coupled to its rotations (the COR is then only the telemetry's
	// reference point). Valid only when pivotValid != 0.
	double pivotForward, pivotDown, pivotRight;
	uint32_t pivotValid;
	// Optional "probe": a controller/tracker resting on the rig whose pose is recorded instead of the
	// headset's (rigid, no head wobble). Selected with SetValue "autocal.device=<serial>" ("" = headset).
	uint32_t probeDevice;       // OpenVR id, 0xFFFFFFFF = none (headset is used)
	uint32_t probeFresh;        // 1 if the probe delivered a pose within the last 0.25 s
	// While Capturing with a running estimate: movement of the recorded device over the last 2 s that the rig's
	// movement does not explain (the user's own head movement), RMS in 0.1 mm, plus 1. 0 = not measured.
	// (Was a reserved field: a driver that does not measure it publishes 0.)
	uint32_t headMotion;
	PoseStatus probe;           // latest raw probe pose (also usable to mark points such as the seat base)
	double rmsBeforeMm, rmsAfterMm;         // headset movement in the recording: raw vs. with the result applied
	double rmsRotBeforeDeg, rmsRotAfterDeg;
	// verification (state Verifying / Verified): movement of the compensated headset pose
	double verifySeconds;
	double verifyRmsMm, verifyMaxMm;
	double verifyRmsDeg, verifyMaxDeg;
	double verifyRigRange[6];   // telemetry peak-to-peak during verification
	// With a probe on the rig during verification: residual movement of the compensated PROBE pose.
	// This is the true compensation error; verifyRms/Max above additionally contain the user's own
	// head movement relative to the seat. 0 samples -> not measured.
	double verifyProbeRmsMm, verifyProbeMaxMm;
	uint32_t verifyProbeSamples;
	// About the last Solve (state Solved / Failed and later), see the kSolveInfo constants. 0 = not published.
	// (Was a reserved field.)
	uint32_t solveInfo;
	double pivotWorld[3];       // physical pivot in the tracking universe (metres), valid when pivotValid
};

struct Status {
	uint32_t flags;             // StatusFlags
	uint32_t trackerType;       // TrackerType
	double translationStrength;
	double rotationStrength;
	double stabilizerStrength;
	double offsetForward, offsetDown, offsetRight, offsetYaw; // cm / degrees
	PoseStatus reference;       // reference (COR) pose, tracking-universe space
	PoseStatus tracker;         // current filtered reference tracker pose
	PoseStatus delta;           // correction applied to compensated devices
	double poseRateHz;          // compensated pose updates per second
	double hookMicrosAvg;       // average time spent in the pose hook per call
	double hookMicrosMax;       // worst case over the last status interval
	uint64_t uptimeMs;
	uint64_t statusCounter;     // increments on every publish; lets clients detect a dead driver
	char message[128];          // last user-visible event text
	PoseStatus hmd;             // raw (uncompensated) headset pose
	double rig[6];              // latest virtual tracker telemetry (mm / degrees), DOF order as above
	double gain[6];             // configured telemetry gains
	double latencyMs;           // configured telemetry latency
	AutocalStatus autocal;
	DeviceStatus devices[kMaxDevices];
};

struct ControlBlock {
	uint32_t magic;
	uint32_t version;
	uint32_t size;                // sizeof(ControlBlock)
	uint32_t driverPid;
	volatile long writeIndex;     // clients
	volatile long readIndex;      // driver
	volatile long statusSeq;      // seqlock
	uint32_t reserved;
	Command commands[kCommandSlots];
	Status status;
};

const char* actionName(Action a);            // ini key name, e.g. "activate"; nullptr for None/Count
Action actionFromName(const char* name);     // Action::None if unknown

} // namespace ovrmc
