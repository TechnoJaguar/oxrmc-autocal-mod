// Screen-correction settings: named profiles plus application options, stored in
// <configDirectory>\ScreenCorrection.ini. No Qt.
#pragma once
#include <array>
#include <filesystem>
#include <string>
#include <vector>
#include "../shared/settings.h"
#include "filters.h"
#include "spline.h"

namespace ovrmc::screen {

// Where the rig telemetry comes from.
//   Auto: the main ini's tracker type when it is a telemetry type, otherwise the first telemetry
//         mapping that is live (FlyPT/SimHub, SRS, Yaw, RotoVR).
//   Main: strictly the main ini's tracker type.
enum class SourceType { Auto = 0, Main, Yaw, Srs, FlyPt, RotoVr };
const char* sourceTypeName(SourceType t);
bool parseSourceType(const std::string& s, SourceType& out);
const char* trackerTypeLabel(TrackerType t);

struct SourceSettings {
	SourceType type = SourceType::Auto;
	Dof gain{1, 1, 1, 1, 1, 1}; // per-DOF telemetry factor (DofIndex order), negative inverts
	double latency = 0.0;       // seconds the real rig lags the telemetry; > 0 delays the samples
	double constantPitch = 0.0; // degrees subtracted from the telemetry pitch
	bool operator==(const SourceSettings&) const = default;
};

// Screen arrangement.
//   Single: one flat screen.
//   Triple: three equal flat screens; the side screens are turned towards the driver by
//           GeometrySettings::sideAngle (0 = all three in one plane), with a gap `bezel` between
//           the visible images of neighbouring screens.
//   Curved: one screen curved around the driver with radius `curveRadius` (1000R = 100 cm);
//           screenWidth is then the straight edge-to-edge width.
enum class ScreenLayout { Single = 0, Triple, Curved };
// What the game's FOV value measures.
//   Horizontal:      horizontal FOV of one screen (single / curved screen, or each screen of a
//                    game's own triple-screen mode)
//   HorizontalTotal: horizontal FOV of one wide image stretched across all three screens
//                    (games without triple-screen support, e.g. on NVIDIA Surround / AMD Eyefinity)
//   Vertical:        vertical FOV (many sims set the FOV this way)
enum class FovType { Horizontal = 0, HorizontalTotal, Vertical };
const char* screenLayoutName(ScreenLayout l);
bool parseScreenLayout(const std::string& s, ScreenLayout& out);
const char* fovTypeName(FovType t);
bool parseFovType(const std::string& s, FovType& out);

struct GeometrySettings {
	bool fromVr = false;   // informational: lever arm was imported from the VR calibration
	// Eye point relative to the rig's centre of rotation, cm ("point of rotation offsets").
	double eyeForward = 0, eyeUp = 0, eyeRight = 0;
	// By-eye fine trim added on top, cm.
	double trimForward = 0, trimUp = 0, trimRight = 0;
	// Screen / game camera.
	ScreenLayout layout = ScreenLayout::Single;
	double screenWidth = 0;  // cm, visible width of the (centre) screen; curved: straight edge to edge; 0 = unknown
	double screenHeight = 0; // cm, visible height; needed for a vertical game FOV; 0 = unknown
	double eyeDistance = 0;  // cm, eye to the centre of the (centre) screen; 0 = unknown
	double bezel = 0;        // cm, triple: gap between the images of neighbouring screens
	double sideAngle = 0;    // degrees, triple: side screens turned towards the driver (0 = flat)
	double curveRadius = 0;  // cm, curved: radius of curvature (1000R = 100 cm); 0 = unknown
	FovType fovType = FovType::Horizontal;
	double gameFov = 0;      // degrees, field of view set in the game (see fovType); 0 = unknown
	// Translation -> rotation mixing for games without positional head tracking.
	bool mixEnabled = false;
	double mixYaw = 1.0;     // gain on  -atan(d_x / D_g)
	double mixPitch = 1.0;   // gain on  -atan(d_y / D_g)
	bool operator==(const GeometrySettings&) const = default;
};

constexpr int kSourceDisabled = 6; // AxisSettings::source value meaning "no input" (as opentrack)
constexpr double kFactorLimit = 2.5;
constexpr double kDefaultUpdateRate = 250.0;
constexpr double kMasterGainMax = 2.0;   // master gain range 0 .. 2 (0 .. 200 %)
constexpr double kMasterGainStep = 0.05; // per hotkey press
constexpr double kMinUpdateRate = 30.0, kMaxUpdateRate = 1000.0; // Hz

struct AxisSettings {
	bool enabled = true;
	double factor = 1.0;      // compensation factor, -2.5 .. 2.5
	int source = 0;           // which of the six model values feeds this output; 6 = disabled
	bool invertPre = false;
	bool invertPost = false;
	double zero = 0.0;        // added after the curve (cm / degrees)
	double limit = 0.0;       // output clamp +-limit; 0 = none
	int maxInput = 180;
	int maxOutput = 180;
	bool asymmetric = false;  // separate curve for negative input
	std::vector<SplinePoint> points;    // empty = straight line (0,0) -> (maxInput, maxOutput)
	std::vector<SplinePoint> pointsAlt; // used for negative input when `asymmetric`
	bool operator==(const AxisSettings&) const = default;
};

struct OutputSettings {
	bool freetrack = true;
	bool trackir = false;        // the TrackIR-compatible client interface (our NPClient DLL)
	// Some games only switch head tracking on while a process named TrackIR.exe runs. Off unless asked for.
	bool trackirProcess = false;
	// Games on the "enhanced" interface expect frames scrambled with a per-game key. No keys are shipped with
	// this program; a user who needs them names a game list of their own here (opentrack's
	// "facetracknoir supported games.csv" format, UTF-8 path). Empty: every game is served without a key.
	std::string gameList;
	bool vjoy = false;
	int vjoyDevice = 1;
	// Target vJoy axis (0..5 = X, Y, Z, RX, RY, RZ; -1 = none) for TX, TY, TZ, yaw, pitch, roll.
	std::array<int, 6> vjoyAxis{0, 1, 2, 3, 4, 5};
	double vjoyTranslationRange = 50.0; // cm for full deflection (opentrack: 50)
	double vjoyRotationRange = 180.0;   // degrees for full deflection (opentrack: 180)
	bool udp = false;
	std::string udpHost = "127.0.0.1";
	int udpPort = 4242;
	bool operator==(const OutputSettings&) const = default;
};

struct Profile {
	std::string name = "Default";
	std::string notes;
	// Games this profile is meant for: the auto-switcher selects it while one of them runs.
	std::vector<std::string> gameExes; // lower-case executable names, e.g. "acs.exe"
	std::vector<int> gameIds;          // TrackIR game ids, e.g. 1002
	SourceSettings source;
	GeometrySettings geometry;
	std::array<AxisSettings, 6> axes; // TX, TY, TZ, yaw, pitch, roll
	SmoothingSettings filter;
	OutputSettings outputs;
	// Engine ticks (telemetry read + pose sent) per second. Best at the game's own physics or
	// frame rate, e.g. 333 for Assetto Corsa.
	double updateRate = kDefaultUpdateRate;
	// Scales the whole compensation (every axis and the mixing): 1 = physically correct, 0 = none.
	double masterGain = 1.0;
	Profile();
	bool operator==(const Profile&) const = default;
};

enum class RegistrationMode { Off = 0, WhileRunning = 1, Permanent = 2 };

struct AppSettings {
	std::string activeProfile = "Default";
	bool startMinimized = false;
	bool autoStart = false;
	bool autoSwitch = true; // select a game's profile while it runs (see games.h)
	bool showGuide = true;  // the four quick-start steps at the top of the Home page
	std::string hotkeyCentre = "CTRL+ALT+C";
	std::string hotkeyToggle = "CTRL+ALT+S";
	std::string hotkeyGainUp = "CTRL+ALT+PGUP";
	std::string hotkeyGainDown = "CTRL+ALT+PGDN";
	RegistrationMode registration = RegistrationMode::Off;
	bool registerFreetrack = true;
	bool registerNpclient = true;
	// Registry values found before we registered ("only while running" restores them).
	bool regSaved = false;
	bool regPrevFtPresent = false, regPrevNpPresent = false;
	std::string regPrevFt, regPrevNp;
	std::vector<Profile> profiles;

	Profile* find(const std::string& name);
	Profile& active(); // creates a default profile when there is none
	bool operator==(const AppSettings&) const = default;
};

// Profiles shipped on first run (starting points; no per-game claims).
std::vector<Profile> starterProfiles();
const char* axisName(int axis);      // "TX" .. "Roll"
const char* axisKey(int axis);       // "tx" .. "roll"
const char* axisUnit(int axis);      // "cm" / "deg"

std::filesystem::path screenConfigPath(); // <configDirectory>\ScreenCorrection.ini
// Missing file: returns true with the starter profiles. Values are range-clamped.
bool loadScreenSettings(AppSettings& out, const std::filesystem::path& file, std::string* error = nullptr);
// Atomic: writes <file>.tmp, then replaces the file.
bool saveScreenSettings(const AppSettings& in, const std::filesystem::path& file, std::string* error = nullptr);

std::string pointsToString(const std::vector<SplinePoint>& pts);
std::vector<SplinePoint> pointsFromString(const std::string& s);

} // namespace ovrmc::screen
