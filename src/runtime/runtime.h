// Driver-side runtime services: configuration file, keyboard shortcuts, audio feedback,
// telemetry recorder and the shared-memory control channel. Windows only. No OpenVR dependency.
#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "../shared/math.h"
#include "../shared/protocol.h"
#include "../shared/settings.h"

namespace ovrmc {

// ---------- configuration ----------
// %LOCALAPPDATA%\OpenVR-MotionCompensation (created on demand).
std::filesystem::path configDirectory();
// <configDirectory>\OpenVR-MotionCompensation.ini
std::filesystem::path configFilePath();
// Another product sharing this code (the OpenXR layer) keeps its settings in its own folder and file.
// Call once at startup, before anything reads the configuration. nullptr keeps the current name.
inline constexpr wchar_t kXrConfigDirName[] = L"OXRMC-AutoCal";
inline constexpr wchar_t kXrConfigFileName[] = L"OXRMC-AutoCal.ini";
void setConfigNames(const wchar_t* directoryName, const wchar_t* fileName);
// For programs that only read a calibration (ovrmc-screen): this program's own ini if it exists, otherwise the
// ini of the other backend (SteamVR driver / OpenXR layer) if that one exists, otherwise configFilePath().
std::filesystem::path calibrationConfigFile();

// ---------- room setup ----------
// SteamVR's chaperone_info.vrchap (found through %LOCALAPPDATA%\openvr\openvrpaths.vrpath); empty if unknown.
std::filesystem::path steamVrChaperoneFile();
// Short text that changes when room setup is redone: "<universe id>:<standing origin, mm>,<yaw, 0.1 deg>".
// universeId 0: the universe whose room setup ran last. chaperoneFile empty: SteamVR's own. Empty result:
// no room setup known (not an error).
std::string roomSetupFingerprint(uint64_t universeId, const std::filesystem::path& chaperoneFile = {});
// Settings with defaults, including the default keyboard shortcuts.
Settings defaultSettings();
// Loads the ini over `settings` (missing keys keep their current value, values are range-clamped).
// If the file does not exist it is created with defaults and comments. Returns false on I/O error.
bool loadConfig(Settings& settings, std::string* error = nullptr);
// Writes all settings, preserving unrelated lines/comments of an existing file where practical.
bool saveConfig(const Settings& settings, std::string* error = nullptr);
// Sets one value by its ini name, "section.key" (e.g. "translation_filter.strength", "tracker.type",
// "shortcuts.activate"). Returns false for unknown keys or unparsable values. Clamps ranges.
bool setConfigValue(Settings& settings, std::string_view sectionDotKey, std::string_view value);
// Reverse of setConfigValue; empty string for unknown keys.
std::string getConfigValue(const Settings& settings, std::string_view sectionDotKey);
// All "section.key" names understood by set/getConfigValue (for `ovrmc-ctl list` and the panel).
std::vector<std::string> configKeys();

// ---------- keyboard shortcuts ----------
struct ActionEvent {
	Action action;
	bool fast; // fast modifier held
};

class Hotkeys {
public:
	Hotkeys();
	~Hotkeys();
	// Parses settings.shortcuts / settings.fastModifier. Unparsable entries are reported in `errors`.
	void configure(const Settings& settings, std::vector<std::string>* errors = nullptr);
	// Polls the keyboard (GetAsyncKeyState). Appends triggered actions. A shortcut fires on press,
	// repeats after 300 ms while held for inc/dec/offset/rotate actions only, and does not fire
	// if modifier keys (CTRL/SHIFT/ALT) other than its own and the fast modifier are held.
	void poll(double now, std::vector<ActionEvent>& out);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

// ---------- audio feedback ----------
enum class Sound {
	Activated, Deactivated, Calibrated, CalibrationFailed, ConnectionLost, Plus, Minus, Max, Min,
	ToggleOn, ToggleOff, Saved, Loaded, Error, CountdownTick, RecordingStarted, RecordingStopped
};
// Asynchronous, never blocks the caller; a new sound replaces one still playing. Sounds are short
// synthesised tones (no external files needed).
void playSound(Sound sound);

// ---------- recorder ----------
struct RecordSample {
	double time;       // seconds
	Dof rawDof;        // raw virtual tracker telemetry (zeros for physical trackers)
	Pose tracker;      // filtered reference tracker pose
	Pose reference;    // reference pose
	Pose delta;        // applied correction
	Pose hmd;          // raw HMD pose
	bool active;
};

class Recorder {
public:
	Recorder();
	~Recorder();
	// Creates <dir>\recording_<yyyy-mm-dd_hh-mm-ss>.csv with a header row.
	bool start(const std::filesystem::path& dir, std::string* error = nullptr);
	void stop();
	bool recording() const;
	// Buffered; file I/O happens at most every ~0.5 s. Rolls over to a new file after 36000 rows.
	void add(const RecordSample& sample);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

// ---------- control channel (driver side) ----------
class ControlServer {
public:
	ControlServer();
	~ControlServer();
	// Creates the mapping described in protocol.h. Returns false on failure (driver keeps running).
	bool open(std::string* error = nullptr);
	void close();
	// Pops the next pending client command. Non-blocking.
	bool poll(Command& out);
	// Publishes a status snapshot (seqlock write). statusCounter is filled in by the server.
	void publish(const Status& status);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace ovrmc
