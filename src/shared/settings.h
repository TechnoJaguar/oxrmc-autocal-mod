// All user-configurable state. Shared by core, runtime and driver.
#pragma once
#include <array>
#include <map>
#include <string>
#include "math.h"
#include "protocol.h"

namespace ovrmc {

// Six degrees of freedom of a motion rig. Translations in millimetres, angles in degrees.
// Index order matches the FlyPT Mover / SRS memory-mapped layout.
enum DofIndex { kSway = 0, kSurge = 1, kHeave = 2, kYaw = 3, kRoll = 4, kPitch = 5, kDofCount = 6 };
using Dof = std::array<double, kDofCount>;

struct GeneralSettings {
	bool enabled = true;               // master switch; false = driver passes everything through
	bool autoActivate = false;         // activate automatically after startup
	double autoActivateDelay = 10.0;   // seconds after the HMD is first seen
	bool autoActivateCountdown = true; // audible countdown before auto activation
	bool compensateControllers = false;// also compensate controllers / other trackers
	bool compensateRotation = true;    // false = translation only (old "Oculus mode")
	bool zeroVelocities = false;       // report zero velocity for compensated devices (legacy option)
	bool alignTimestamps = true;       // extrapolate the reference to the compensated pose's timestamp
	bool audioFeedback = true;
	bool verboseLogging = false;
	bool showMarker = true;            // false hides the marker device (its axis arrows)
	bool driveMarker = true;           // place the motionPose driver's virtual controller (axis marker) at our reference pose
	bool dashboardCompanion = true;    // start the in-VR dashboard companion (ovrmc-wizard --dashboard) each session
	bool wizardCompleted = false;      // set once the setup wizard has run; the wizard auto-starts until then
};

struct TrackerSettings {
	TrackerType type = TrackerType::Physical;
	std::string serial;                // physical: serial of the reference device ("" = first generic tracker)
	// Virtual trackers: centre of rotation (COR) relative to the HMD at calibration time.
	double offsetForward = 0.0;        // cm
	double offsetDown = 0.0;           // cm
	double offsetRight = 0.0;          // cm
	double offsetYaw = 0.0;            // degrees, counter-clockwise seen from above
	bool nonNeutralCalibration = true; // allow calibrating while the rig is not in its neutral position
	double constantPitch = 0.0;        // degrees subtracted from the virtual tracker pitch
	double connectionTimeout = 3.0;    // seconds without reference data before deactivating; <0 disables
	double connectionCheck = 1.0;      // seconds between memory-mapped-file reopen checks; 0 disables
	// Virtual trackers: correction of the telemetry before use (found by the automatic calibration).
	Dof gain{1, 1, 1, 1, 1, 1};        // per-DOF factor, negative inverts the axis
	double latency = 0.0;              // seconds the real rig lags the telemetry (negative: telemetry lags)
	bool loadRefPoseFromFile = false;  // "locked" reference pose: calibration restores savedRef
	Pose savedRef;                     // valid when loadRefPoseFromFile
	std::string roomSetup;             // room setup savedRef was locked in (runtime: roomSetupFingerprint); empty = unknown
};

struct FilterSettings {
	double translationStrength = 0.5;  // 0..1, 0 = off
	int translationOrder = 2;          // 1..3 (EMA, DEMA, TEMA)
	double verticalFactor = 1.0;       // extra strength multiplier for the vertical axis
	double rotationStrength = 0.5;     // 0..1, 0 = off
	int rotationOrder = 2;             // 1..3 cascaded slerp stages
};

struct StabilizerSettings {
	bool enabled = false;
	double strength = 0.5;             // 0..1
	Dof factor{1, 1, 1, 1, 1, 1};      // per-DOF strength multipliers, DofIndex order
};

struct ModifierSettings {
	bool enabled = false;
	Dof tracker{1, 1, 1, 1, 1, 1};     // scale factors on the reference movement, DofIndex order
	Dof hmd{1, 1, 1, 1, 1, 1};         // scale factors on the compensation applied to the HMD
};

struct Settings {
	GeneralSettings general;
	TrackerSettings tracker;
	FilterSettings filter;
	StabilizerSettings stabilizer;
	ModifierSettings modifier;
	std::map<Action, std::string> shortcuts; // e.g. "CTRL+INS"; "NONE" or missing = unbound
	std::string fastModifier = "ALT";         // held to make inc/dec actions take big steps
};

} // namespace ovrmc
