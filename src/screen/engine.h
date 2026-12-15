// The screen-correction engine: a 250 Hz thread that reads the rig telemetry, runs the model and
// feeds the enabled outputs. Thread-safe; no Qt.
#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include "model.h"
#include "outputs.h"
#include "profile.h"

namespace ovrmc::screen {

struct EngineOptions {
	// Object names of the FreeTrack shared memory (tests and --selftest use private ones).
	FreeTrackNames ftNames;
	// Folder holding the TrackIR.exe stand-in (normally the program's folder).
	std::filesystem::path appDir;
	// A game list the user fetched or placed themselves (none is shipped). Used when the profile names none.
	std::filesystem::path userGameList;
	// Testing: read the telemetry from this mapping (FlyPT layout: six doubles sway, surge, heave,
	// yaw, roll, pitch) instead of the motion software's well-known ones.
	std::wstring telemetryMapping;
	TrackerType telemetryMappingType = TrackerType::FlyPt;
	// Testing: vJoy backend to use instead of the installed vJoyInterface.dll (not owned).
	VjoyBackend* vjoyBackend = nullptr;
	// Never acquire a real vJoy device / start TrackIR.exe / send UDP (used by --selftest).
	bool dryOutputs = false;
	double rateHz = 250.0; // used when the profile's update rate is 0
};

enum class OutputState { Off = 0, Active = 1, Error = 2 };

struct OutputStatus {
	OutputState state = OutputState::Off;
	std::string message;
};

struct EngineSnapshot {
	bool telemetryConnected = false;
	TrackerType sourceType = TrackerType::Physical; // Physical = no telemetry source selected
	Dof rawDof{};          // as read
	Dof dof{};             // after gain and latency (or the test signal)
	ModelOutput model;
	Axes sent{};           // what the outputs received (zeros while disabled)
	bool outputsRunning = false;
	bool enabled = true;
	OutputStatus freetrack, trackir, vjoy, udp;
	int gameId = 0;
	std::string gameName;
	bool gameTableLoaded = false;
	// test signal
	bool testActive = false;
	double testCountdown = 0;
	double testValue = 0;
	double tickRate = 0;   // measured, Hz
	unsigned long long ticks = 0;
};

class Engine {
public:
	explicit Engine(EngineOptions options = {});
	~Engine();
	Engine(const Engine&) = delete;
	Engine& operator=(const Engine&) = delete;

	// Starts / stops the worker thread (telemetry + model run even while the outputs are stopped,
	// so the UI can show live values).
	void start();
	void stop();

	void setProfile(const Profile& profile);
	// Tracker section of the main ini (source type for Auto / Main).
	void setMainTracker(const TrackerSettings& tracker);

	// Opens the outputs selected in the profile. Failures are reported per output, never fatal.
	void startOutputs();
	void stopOutputs();
	bool outputsRunning() const;
	// Outputs stopped and the window hidden: tick at the minimum rate instead of the profile's (up to 1000 Hz).
	void setIdle(bool idle);

	void setEnabled(bool enabled); // disabled = send the neutral pose
	bool enabled() const;
	void centre();
	void clearCentre();

	void startTest(const TestSignal& signal);
	void stopTest();

	EngineSnapshot snapshot() const;

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace ovrmc::screen
