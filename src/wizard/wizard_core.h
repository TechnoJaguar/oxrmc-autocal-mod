// The setup wizard's logic: a UI-independent state machine driven by tick(). It talks to the
// driver through DriverLink, moves the rig through IMotionSender and exposes what should be on
// screen as a plain ViewModel; the Qt layer only renders that and forwards clicks.
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "driver_link.h"
#include "motion_sender.h"

namespace ovrmc::wizard {

enum class Page {
	Welcome, Source, PhysicalRest, Posture, Probe, Motion, Safety, Recording, Result, ApplyQuestion, Verify, VerifyResult,
	Finish,
	Credits, // the end card after a completed setup: who made this, the projects it builds on, a donation hint
	Problem,
	Home,   // --dashboard: the compact companion page shown while the wizard is not running
	Filters,// vibration filter (input stabilizer) and smoothing strengths; reached from the home and finish pages
	Options,// test options, reached from the motion page: vibration filter, size and speed of the test moves
	Yaw,    // "Can your rig turn?", asked after the motion choice; with yes, how to get the yaw part of the test to work
	Closed
};
const char* pageName(Page page);

// Mirror of ovrmc::AutocalFailure (core/autocal.h); the wizard does not link the core library.
enum class SolveFailure : uint32_t { None = 0, TooFewSamples, NoRigMotion, NoHeadsetMotion, Inconsistent };

struct Line {
	enum Kind { Text, Ok, Pending, Warn, Bad, Bullet } kind = Text;
	std::string text;
	bool operator==(const Line&) const = default;
};
struct Bar {
	std::string label, value;
	double fraction = 0; // 0..1
	bool done = false;
	bool operator==(const Bar&) const = default;
};
struct Choice {
	int id = 0;
	std::string title, detail;
	bool enabled = true;
	bool toggle = false, checked = false;
	bool compact = false; // lower row (pages with many choices)
	bool operator==(const Choice&) const = default;
};
struct Stepper { // a value with - / + buttons ("slider" that also works with gaze dwell)
	int minusId = 0, plusId = 0;
	std::string label, value;
	double fraction = 0;
	bool enabled = true;
	bool operator==(const Stepper&) const = default;
};
struct Chip { // small on/off button; several sit in one row
	int id = 0;
	std::string label;
	bool checked = false;
	bool enabled = true;
	bool operator==(const Chip&) const = default;
};
struct Button {
	int id = 0;
	std::string label;
	bool enabled = true;
	bool primary = false;
	double dwellSeconds = 1.5; // gaze dwell needed to press it
	bool operator==(const Button&) const = default;
};

struct ViewModel {
	Page page = Page::Welcome;
	int serial = 0;              // changes whenever a new page (or a new visit of one) begins
	int step = 0, stepCount = 0; // "step 2 of 6"
	std::string title;
	std::vector<std::string> intro; // one or two plain sentences
	std::vector<Line> lines;
	std::vector<Bar> bars;
	std::vector<Choice> choices;
	std::vector<Stepper> steppers;
	std::vector<Chip> chips;
	std::string big;             // huge centred text (countdown digit)
	std::vector<Button> buttons;
	Line status;                 // one line above the buttons
	bool handsFree = false;      // a recording / verification is running: gaze dwell is disabled
	double progress = -1;        // 0..1 for a progress strip, < 0 = none
	bool operator==(const ViewModel&) const = default;
};

enum Command { // ids of buttons; choices use kChoice + index
	kPrimary = 1, kBack = 2, kSecondary = 3, kClose = 4, kExtra = 5, kChoice = 100
};

struct WizardOptions {
	bool firstRun = false;      // started by the driver: leave at once if the wizard was completed before
	bool force = false;
	bool openXr = false;        // the OpenXR layer is the backend (this program is the OpenXR application hosting it): wording only
	bool dashboard = false;     // persistent companion: starts on the home page, returns there instead of exiting
	bool marker = false;        // dashboard home: start with the pivot marker switched on
	bool autoMode = false;      // test mode: clicks through by itself
	std::string autoSource;     // "", flypt, srs, yaw, rotovr, physical
	std::string autoMotion = "external"; // external, dirt, srs
	bool autoLock = false;
	bool noCountdown = false;   // tests: skip the 3 s countdown before the wizard moves the rig itself
	double countdownSeconds = 3.0;
	std::string autoProbe;      // --auto: "" = use the headset, "auto" = first controller found, else a serial
	uint16_t senderPort = 0;    // 0 = protocol default
	double senderRateHz = 333.0;
	double targetDeg = 5.0;     // size of the built-in sender's test moves, 2..6 degrees per axis
	bool noYawTest = false;     // built-in sender: do not try the yaw channel
	bool startSlow = false;     // built-in sender: start with the slow (50 %) test moves
	int filterChoice = -1;      // vibration filter for the calibration: 1 on, 0 off, -1 = default (on; strength 0.5
	                            // unless the driver already has the filter switched on with another strength)
	// The user's own head movement while recording (driver: AutocalStatus.headMotion, RMS over 2 s).
	double headSteadyMm = 3.0;       // below this the head counts as still
	double headMovingMm = 6.0;       // from this on it counts as moving
	double headWarnSeconds = 3.0;    // ... and after this long without a break the page says so
	double headSlowSeconds = 8.0;    // built-in sender: this much of it in one recording and the moves are slowed down
	double slowNoticeSeconds = 6.0;  // how long the "slowing down" notice stays before the rig moves again
	double verifySeconds = 15.0;
	double recordBothSeconds = 20.0; // solve after this long once pitch and roll are both recorded
	double recordOneSeconds = 45.0;  // ... or after this long with a single axis / with small moves
	double senderRecordSeconds = 26.0; // built-in sender: recording length after its amplitude has settled
	                                   // (any 26 s of its programme hold >= 3 roll and >= 3 pitch cycles)
	double senderWarmupSeconds = 60.0; // ... and how long to wait for that at most
	double senderFullSize = 0.7;       // built-in sender: share of its full swing each axis must show in the recording
	double goodRangeDeg = 3.0;         // external motion: peak-to-peak roll and pitch wanted for an accurate result
	// Live estimate (driver re-solves about once a second while recording): solve as soon as it has settled.
	double settleSeconds = 6.0;        // window the estimate must hold still for (>= 5 live updates)
	double settleCm = 1.0, settleDeg = 0.5;
	double settleMinSeconds = 12.0;    // never solve on convergence before this much is recorded
	double yawWaitSeconds = 60.0;      // own motion software, rig with a yaw axis: time left for the yaw test once roll and pitch are recorded
	bool askYaw = true;                // ask whether the rig has a yaw axis (false: the built-in sender just tries it, nothing else does)
	int autoYaw = -1;                  // --auto: the answer to that question (-1: yes when the wizard moves the rig, 0 no, 1 yes)
	double settleTimeoutSeconds = 40.0;// excitation is fine but the estimate keeps moving: solve anyway after this
};

// What the in-VR pivot marker should show right now. Poses are the driver's, i.e. in the raw
// tracking universe of the headset's driver. Position in metres, quaternion w, x, y, z.
struct MarkerInfo {
	bool show = false;
	bool haveReference = false; // axis triad: the reference (COR) pose
	double reference[7]{0, 0, 0, 1, 0, 0, 0};
	bool havePivot = false;     // second marker: the physical pivot
	double pivot[3]{};
	bool haveTracker = false;   // third marker: where the rig is now (only while compensation is active)
	double tracker[7]{0, 0, 0, 1, 0, 0, 0};
	double eye[3]{};            // raw headset position (labels face it)
};

struct WizardEnv {
	// True if the memory-mapped telemetry file of this (virtual) tracker type currently exists.
	std::function<bool(TrackerType)> probeSource;
	// Which program publishes Local\motionRigPose (tracker.type flypt): "SimHub", "FlyPT Mover", or "" if unknown
	// (then it is shown as "SimHub / FlyPT Mover"). Optional.
	std::function<std::string()> motionRigPosePublisher;
	// The wizard's own small settings store (which axes the vibration filter covers; not in the driver's Status).
	std::function<std::string()> loadFilterAxes;            // "" if never saved
	std::function<void(const std::string&)> saveFilterAxes;
};

struct WizardSummary {
	bool finished = false; // the wizard ran to the end and saved
	bool ok = false;
	std::string source, error, verdict;
	bool solved = false, verified = false;
	int attempts = 0, failedAttempts = 0; // recordings solved in this run of the wizard / how many of them were rejected
	bool slow = false;          // the test moves ran at half speed
	bool filter = false;        // the vibration filter was on for the check
	double rmsBeforeMm = 0, rmsAfterMm = 0;
	double verifyRmsMm = 0, verifyMaxMm = 0, verifyRmsDeg = 0;
	double offsetForward = 0, offsetDown = 0, offsetRight = 0; // telemetry reference point (COR of the model), cm
	double pivotForward = 0, pivotDown = 0, pivotRight = 0;    // physical pivot, cm; valid if pivotValid
	bool pivotValid = false;
	double corWorld[3]{}, pivotWorld[3]{};                     // the same two points in the tracking universe, metres
	bool probe = false;         // a controller on the rig did the measuring instead of the headset
	double verifyProbeRmsMm = 0, verifyProbeMaxMm = 0; // residual of the compensated probe (0 = not measured)
	double latencyMs = 0;
	double gain[6]{1, 1, 1, 1, 1, 1};
	int refinements = 0;
};

class WizardCore {
public:
	WizardCore(DriverLink& link, IMotionSender& sender, const WizardOptions& options, const WizardEnv& env);

	// Call at 10-20 Hz with a monotonic time in seconds.
	void tick(double now);
	void click(int id);           // a button or choice was pressed
	// Esc / window closed: stops everything safely. In dashboard mode a running wizard returns to the home page.
	void requestClose();
	void quit();                  // SteamVR is shutting down: stop everything and close whatever the page
	void startSetup();            // home page -> wizard (also used by a second `--force` launch)
	MarkerInfo marker() const;
	// True while the wizard flow (not the dashboard home page) is on screen.
	bool wizardActive() const {
		return page_ != Page::Home && page_ != Page::Closed && !(page_ == Page::Filters && filtersReturn_ == Page::Home);
	}

	const ViewModel& view() const { return view_; }
	Page page() const { return page_; }
	bool closed() const { return page_ == Page::Closed; }
	// True if the user chose "move the rig for me" (the built-in telemetry sender).
	bool movesRigItself() const { return motion_ != 0; }
	// True once nothing is moving any more and the process may exit.
	bool canExit() const { return closed() && !sender_.busy(); }
	int exitCode() const { return exitCode_; }
	const WizardSummary& summary() const { return summary_; }
	// "WIZARD_RESULT ok=1 rmsBeforeMm=... " (one line, no newline)
	std::string reportLine() const;

	static std::string describeFailure(SolveFailure failure);
	// The numbers behind a failed solve, in a few words ("" if the driver published none):
	// AutocalStatus.failure and .solveInfo.
	static std::string failureDetail(uint32_t failure, uint32_t solveInfo);
	// Milliseconds by which the vibration filter delays slow rig movement at this strength (0 = off or blocking).
	static double filterDelayMs(double strength);
	static const char* verdictFor(double rmsMm);

private:
	struct Source {
		TrackerType type;
		std::string serial; // physical only
		std::string title, detail;
	};

	void go(Page page);
	void problem(const std::string& text, Page retry);
	void close(int code);
	void pollDriver();
	void refreshSources();
	void refreshProbeCandidates();
	void clearProbe();
	void tickProbe();
	bool probeFresh() const { return haveStatus_ && status_.autocal.probeDevice != 0xFFFFFFFFu && status_.autocal.probeFresh != 0; }
	void selectSource(size_t index);
	void beginRecording();
	void stopMotion();
	void initTestOptions();
	void applyTestFilter();
	SenderConfig senderConfig(bool verification) const;
	// Built-in sender in slow mode: every time that counts test moves is stretched like the moves themselves.
	double pace() const { return usingSender() && slow_ ? 2.0 : 1.0; }
	bool telemetryPath() const { return sourceType_ != TrackerType::Physical; }
	bool usingSender() const { return motion_ != 0; }
	bool flag(uint32_t bit) const { return haveStatus_ && (status_.flags & bit) != 0; }
	AutocalState autocalState() const { return static_cast<AutocalState>(status_.autocal.state); }
	double onPage() const { return now_ - pageStart_; }
	double inPhase() const { return now_ - phaseStart_; }
	void setPhase(int phase) { phase_ = phase; phaseStart_ = now_; }

	void abortToHome();
	void tickHome();
	void tickFilters();
	void sendFilterAxes();
	void filterChanged();
	void tickWelcome();
	void tickSource();
	void tickPhysicalRest();
	void tickRecording();
	void tickResult();
	void tickApply();
	void tickVerify();
	void tickFinish();
	void tickAuto();
	void buildView();

	DriverLink& link_;
	IMotionSender& sender_;
	WizardOptions opt_;
	WizardEnv env_;

	double now_ = 0;
	Page page_ = Page::Welcome;
	int serial_ = 0;
	double pageStart_ = 0;
	int phase_ = 0;
	double phaseStart_ = 0;
	int exitCode_ = 1;

	// driver
	Status status_{};
	bool haveStatus_ = false, alive_ = false, everAlive_ = false;
	bool firstRunChecked_ = false;
	std::string flyptName_ = "SimHub / FlyPT Mover";
	double lastPublisherCheck_ = -10;
	const char* sourceName(TrackerType type) const;
	bool markerOn_ = false;     // home page toggle (overlay marker; unused when the driver has a marker device)
	bool markerForced_ = false; // the wizard switched the driver's marker device on and will switch it off again
	double markerSentAt_ = -10;
	void tickMarkerDevice();
	void restoreMarkerDevice();

	// vibration filter page. Axis order as in the ini: roll, pitch, yaw, surge, sway, heave.
	Page filtersReturn_ = Page::Home;
	bool filterAxes_[6]{true, true, true, true, true, true};
	bool filterOn_ = false, filterAdvanced_ = false, filterUnsaved_ = false;
	double filterStrength_ = 0.5, translationStrength_ = 0, rotationStrength_ = 0;
	double filterChangedAt_ = -10;

	// optional calibration probe (controller resting on the rig) and seat-base marker
	struct Candidate {
		std::string serial;
		uint8_t deviceClass;
	};
	std::vector<Candidate> candidates_;
	std::string probeSerial_;   // selected on the probe page
	bool probeUsed_ = false;    // ... and confirmed
	bool probeMoving_ = false;
	double probeWindowStart_ = -1, probeLostSince_ = -1;
	double probeFirst_[3]{};
	bool seatMarked_ = false;
	double seat_[3]{};          // marked seat-base point, tracking universe, metres
	double lastConnectTry_ = -10, lastAlive_ = 0, firstTick_ = -1;

	// choices made
	std::vector<Source> sources_;
	double lastProbe_ = -10;
	TrackerType sourceType_ = TrackerType::Physical;
	std::string sourceSerial_;
	bool sourceChosen_ = false;
	int motion_ = 0;            // 0 external, 1 DiRT sender, 2 SRS sender
	bool lock_ = false;
	bool autoActivate_ = false;
	bool solveNow_ = false;
	// test options (motion page -> options page)
	bool optionsInit_ = false;
	bool calFilterOn_ = true;
	double calFilterStrength_ = 0.5;
	bool filterChosen_ = false; // the user (or the command line, or a filter they already ran) decided: leave it alone
	std::string filterNote_;    // result page: what the wizard did to its default filter, and why
	void fitDefaultFilter();
	double testDeg_ = 5.0;
	bool slow_ = false;         // built-in sender at half speed
	bool slowAuto_ = false;     // ... because the wizard decided so (says so on the next page)
	// attempts in this run of the wizard
	int attempts_ = 0;
	int missingAxisRuns_ = 0;  // results of the wizard's own test moves in which the rig never moved on roll or on pitch
	std::vector<std::string> failureLog_; // one line per rejected recording
	int restFailures_ = 0;      // physical tracker: failed "calibrate at rest" presses
	std::string restFailure_;
	// the user's own head movement while recording
	double headMovingSince_ = -1, headMovingSeconds_ = 0, lastHeadTick_ = 0;
	bool yaw_ = false, yawExplain_ = false; // the rig has a yaw axis (the user said so); showing the how-to part of the yaw page
	double bothSince_ = -1; // own motion software: when roll and pitch were both recorded (the wait for a yaw test starts)
	bool headKnown() const;
	double headMm() const { return (status_.autocal.headMotion - 1) / 10.0; }
	// live estimate history (one entry per driver update)
	struct LiveSample {
		double time;
		double value[7]; // reference point x/y/z, pivot x/y/z (tracking universe, cm), heading (degrees)
	};
	std::vector<LiveSample> live_;
	bool liveSeen_ = false, settled_ = false;
	double liveSpreadCm_ = 0, liveSpreadDeg_ = 0;
	void trackLiveEstimate();
	bool warmup_ = false;       // built-in sender: its amplitude is still ramping up, the real recording has not begun
	double recordStart_ = 0;
	int refinements_ = 0;
	int autoRetries_ = 0;
	bool autoOptionsSeen_ = false;
	bool verifySkipped_ = false;
	std::string verifyNote_;
	bool movementSeen_ = false;
	double rigMin_[3]{}, rigMax_[3]{};
	double rigWindowStart_ = 0;
	double lastVerifySeconds_ = 0, lastVerifyAdvance_ = 0;

	std::string problemText_;
	Page problemRetry_ = Page::Welcome;

	ViewModel view_;
	WizardSummary summary_;
};

} // namespace ovrmc::wizard
