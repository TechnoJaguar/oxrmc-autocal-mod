// Unit tests of the wizard logic: the state machine against a scripted fake driver (DemoLink, in
// virtual time), the telemetry packets, and the real MotionSender in closed loop with a simulated
// rig over UDP on private loopback ports (real time, ~35 s).
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <functional>
#include <vector>
#include <string>
#include <thread>

#include "../demo_link.h"
#include "../marker_math.h"
#include "../motion_packets.h"
#include "../motion_sender.h"
#include "../udp_listener.h"
#include "../wizard_core.h"

#include <windows.h>

using namespace ovrmc;
using namespace ovrmc::wizard;

namespace {

int g_failures = 0, g_passes = 0;

void check(bool ok, const char* format, ...) {
	char text[768];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", text);
	(ok ? g_passes : g_failures)++;
}

double qpc() {
	LARGE_INTEGER f, t;
	QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&t);
	return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

// A sender that moves the simulated rig directly, in the test's virtual time.
class FakeSender final : public IMotionSender {
public:
	FakeSender(RigSim& rig, const double& clock) : rig_(rig), clock_(clock) {}
	double failAfter = -1; // seconds after start; < 0 = never
	double settleAfter = 6.0; // amplitude ramp-up finished
	bool noRoll = false;      // the motion profile does not turn the sideways moves into roll
	double smallRollUntil = -1; // seconds after start: until then the roll moves are only just beginning
	int starts = 0, stops = 0;

	bool start(const SenderConfig& config, std::string*) override {
		config_ = config;
		running_ = true;
		startedAt_ = clock_;
		snap_ = SenderSnapshot{};
		snap_.state = SenderState::Running;
		snap_.phase = "roll";
		++starts;
		return true;
	}
	void requestStop() override {
		if (!running_) return;
		running_ = false;
		stoppedAt_ = clock_;
		++stops;
		if (snap_.state == SenderState::Running) snap_.state = SenderState::Stopped;
	}
	bool busy() const override { return running_ || (stoppedAt_ >= 0 && clock_ - stoppedAt_ < 1.5); }
	void feed(const double*, double) override {
		if (!running_) return;
		const double t = clock_ - startedAt_;
		if (failAfter >= 0 && t > failAfter) {
			snap_.state = SenderState::Failed;
			snap_.message = "The rig did not respond to the test moves.";
			running_ = false;
			stoppedAt_ = clock_;
			return;
		}
		MotionCommand c;
		c.time = t;
		c.lateralG = noRoll ? 0.0 : (t < smallRollUntil ? 0.15 : 0.4) * std::sin(2 * kPi * 0.25 * t);
		c.longitudinalG = 0.4 * std::sin(2 * kPi * 0.33 * t);
		rig_.command(c);
		snap_.responding[0] = snap_.responding[1] = t > 2.0;
		if (noRoll) {
			snap_.responding[0] = false;
			snap_.gaveUp[0] = t > 8.0;
		}
		snap_.yawTried = t > 2.0; // a rig without a yaw axis
		snap_.responseDeg[0] = snap_.responseDeg[1] = t > 2.0 ? 3.6 : 0.0;
		snap_.settled = t > settleAfter;
	}
	SenderSnapshot snapshot() const override { return snap_; }
	const SenderConfig& config() const { return config_; }

private:
	RigSim& rig_;
	const double& clock_;
	SenderConfig config_;
	bool running_ = false;
	double startedAt_ = 0, stoppedAt_ = -1;
	SenderSnapshot snap_;
};

bool g_askYaw = false; // the "Can your rig turn?" page has its own test; the other flows go straight on, as before it existed

struct Harness {
	double t = 0;
	DemoLink link;
	FakeSender sender{link.rig(), t};
	WizardEnv env;
	std::unique_ptr<WizardCore> core;
	bool externalMotion = false; // the "user" runs the roll / pitch tests in the motion software

	explicit Harness(const WizardOptions& options = WizardOptions{}, const RigConfig& rig = RigConfig{}) : link(rig) {
		env.probeSource = [this](TrackerType type) { return link.telemetryLive && type == TrackerType::Srs; };
		WizardOptions o = options;
		o.askYaw = g_askYaw;
		core = std::make_unique<WizardCore>(link, sender, o, env);
	}
	void step() {
		t += 0.05;
		link.rig().setSelfTest(externalMotion && (core->page() == Page::Recording || core->page() == Page::Verify));
		link.advance(t);
		core->tick(t);
	}
	// Runs until pred() or `seconds` of virtual time passed. True if pred() became true.
	bool run(double seconds, const std::function<bool()>& pred) {
		const double end = t + seconds;
		while (t < end) {
			step();
			if (pred()) return true;
		}
		return false;
	}
	bool toPage(Page page, double seconds = 10) {
		return run(seconds, [&] { return core->page() == page; });
	}
	void click(int id) {
		core->click(id);
		step();
	}
	const ViewModel& view() const { return core->view(); }
	bool buttonEnabled(int id) const {
		for (const Button& b : view().buttons)
			if (b.id == id) return b.enabled;
		return false;
	}
	std::string allText() const {
		std::string s = view().title + "|" + view().status.text;
		for (const auto& i : view().intro) s += "|" + i;
		for (const auto& l : view().lines) s += "|" + l.text;
		return s;
	}
};

bool contains(const std::string& haystack, const char* needle) { return haystack.find(needle) != std::string::npos; }

// ------------------------------------------------------------------ packets

void testPackets() {
	// drive the virtual vehicle for a while, then look at one packet
	VehicleModel vehicle;
	const double dt = 0.003;
	for (int i = 0; i < 700; ++i) vehicle.step(dt, 0.3 * std::sin(2 * kPi * 0.25 * i * dt), -0.2 * std::sin(2 * kPi * 0.33 * i * dt));
	const VehicleState& c = vehicle.state();
	uint8_t dirtPacket[kDirtPacketSize];
	buildDirtPacket(c, dirtPacket);
	check(std::fabs(getFloat(dirtPacket, 0) - c.time) < 1e-5 && std::fabs(getFloat(dirtPacket, 28) - c.speed) < 1e-5 &&
	      std::fabs(getFloat(dirtPacket, 136) - c.lateralG) < 1e-6 && std::fabs(getFloat(dirtPacket, 140) - c.longitudinalG) < 1e-6 &&
	      std::fabs(c.lateralG) > 0.05,
	      "DiRT packet: total time @0, speed @28, lateral g @136 (%.3f), longitudinal g @140 (%.3f)", c.lateralG, c.longitudinalG);
	const double lat = std::sqrt(std::pow(getFloat(dirtPacket, 44), 2) + std::pow(getFloat(dirtPacket, 48), 2) + std::pow(getFloat(dirtPacket, 52), 2));
	const double fwd = std::sqrt(std::pow(getFloat(dirtPacket, 56), 2) + std::pow(getFloat(dirtPacket, 60), 2) + std::pow(getFloat(dirtPacket, 64), 2));
	const double dotLF = getFloat(dirtPacket, 44) * getFloat(dirtPacket, 56) + getFloat(dirtPacket, 48) * getFloat(dirtPacket, 60) +
	                     getFloat(dirtPacket, 52) * getFloat(dirtPacket, 64);
	check(std::fabs(lat - 1) < 1e-5 && std::fabs(fwd - 1) < 1e-5 && std::fabs(dotLF) < 1e-5,
	      "DiRT packet: roll / pitch vectors are orthogonal unit vectors (%.6f, %.6f, dot %.6f)", lat, fwd, dotLF);
	MotionCommand back;
	check(parseDirtPacket(dirtPacket, sizeof(dirtPacket), back) && std::fabs(back.rollDeg - c.rollDeg) < 1e-3 && std::fabs(back.pitchDeg - c.pitchDeg) < 1e-3 &&
	      std::fabs(back.lateralG - c.lateralG) < 1e-6 && !back.fromSrs,
	      "DiRT packet round trip (roll %.4f, pitch %.4f, lat %.4f)", back.rollDeg, back.pitchDeg, back.lateralG);
	check(!parseDirtPacket(dirtPacket, 100, back), "DiRT parser rejects a short packet");

	SrsPacket srs;
	buildSrsPacket(c, srs);
	check(sizeof(srs) == 236 && std::memcmp(&srs, "api", 3) == 0 && srs.version == 102 && offsetof(SrsPacket, wheelTerrain) == 220,
	      "SRS packet: 236 bytes, 'api', version 102");
	check(parseSrsPacket(reinterpret_cast<const uint8_t*>(&srs), sizeof(srs), back) && back.fromSrs && std::fabs(back.rollDeg - c.rollDeg) < 1e-5 &&
	      std::fabs(back.pitchDeg - c.pitchDeg) < 1e-5,
	      "SRS packet round trip");
}

// Every field of the emitted packets must describe the same motion: differentiate position / velocity
// numerically over a run and compare with the velocity / g fields that were sent.
void testPacketConsistency() {
	struct Row {
		double time, pos[3], vel[3], lat[3], fwd[3], latG, longG, speed, distance, srsRoll, srsPitch, srsLatV, srsLatA, srsLongA, srsSpeed;
	};
	std::vector<Row> rows;
	VehicleModel vehicle;
	double t = 0;
	for (int i = 0; i < 7000; ++i) {
		const double dt = 0.003 + 0.0006 * std::sin(i * 0.37); // irregular ticks, like a real timer
		t += dt;
		const double amplitude = 0.1 + 0.35 * (0.5 - 0.5 * std::cos(2 * kPi * t / 21.0)); // the adapting gain
		vehicle.step(dt, amplitude * std::sin(2 * kPi * 0.25 * t), amplitude * std::sin(2 * kPi * t / 3.0));
		uint8_t packet[kDirtPacketSize];
		buildDirtPacket(vehicle.state(), packet);
		SrsPacket srs;
		buildSrsPacket(vehicle.state(), srs);
		Row r{};
		r.time = getFloat(packet, 0);
		for (size_t k = 0; k < 3; ++k) {
			r.pos[k] = getFloat(packet, 16 + 4 * k);
			r.vel[k] = getFloat(packet, 32 + 4 * k);
			r.lat[k] = getFloat(packet, 44 + 4 * k);
			r.fwd[k] = getFloat(packet, 56 + 4 * k);
		}
		r.speed = getFloat(packet, 28);
		r.distance = getFloat(packet, 12);
		r.latG = getFloat(packet, 136);
		r.longG = getFloat(packet, 140);
		r.srsRoll = srs.roll;
		r.srsPitch = srs.pitch;
		r.srsLatV = srs.lateralVelocity;
		r.srsLatA = srs.lateralAcceleration;
		r.srsLongA = srs.longitudinalAcceleration;
		r.srsSpeed = srs.speed;
		rows.push_back(r);
	}
	double worstVel = 0, worstG = 0, worstSpeed = 0, worstDistance = 0, worstOrtho = 0, worstLean = 0, worstSrs = 0, minDt = 1, peakG = 0;
	for (size_t i = 1; i + 1 < rows.size(); ++i) {
		const Row& a = rows[i - 1];
		const Row& r = rows[i];
		const Row& b = rows[i + 1];
		const double span = b.time - a.time;
		minDt = std::fmin(minDt, r.time - a.time);
		double accel[3];
		for (size_t k = 0; k < 3; ++k) {
			// (the packet's float32 position resolves ~0.03 mm at a few hundred metres: differentiate over +-10 ticks)
			accel[k] = (b.vel[k] - a.vel[k]) / span;
		}
		if (i >= 10 && i + 10 < rows.size()) {
			const Row& p0 = rows[i - 10];
			const Row& p1 = rows[i + 10];
			for (size_t k = 0; k < 3; ++k) worstVel = std::fmax(worstVel, std::fabs((p1.pos[k] - p0.pos[k]) / (p1.time - p0.time) - r.vel[k]));
			worstDistance = std::fmax(worstDistance, std::fabs((p1.distance - p0.distance) / (p1.time - p0.time) - r.speed));
		}
		const double latG = (accel[0] * r.lat[0] + accel[1] * r.lat[1] + accel[2] * r.lat[2]) / VehicleModel::kGravity;
		const double longG = (accel[0] * r.fwd[0] + accel[1] * r.fwd[1] + accel[2] * r.fwd[2]) / VehicleModel::kGravity;
		worstG = std::fmax(worstG, std::fmax(std::fabs(latG - r.latG), std::fabs(longG - r.longG)));
		peakG = std::fmax(peakG, std::fabs(r.latG));
		worstSpeed = std::fmax(worstSpeed, std::fabs(std::sqrt(r.vel[0] * r.vel[0] + r.vel[1] * r.vel[1] + r.vel[2] * r.vel[2]) - r.speed));
		const double dotLF = r.lat[0] * r.fwd[0] + r.lat[1] * r.fwd[1] + r.lat[2] * r.fwd[2];
		const double lenL = std::sqrt(r.lat[0] * r.lat[0] + r.lat[1] * r.lat[1] + r.lat[2] * r.lat[2]);
		worstOrtho = std::fmax(worstOrtho, std::fmax(std::fabs(dotLF), std::fabs(lenL - 1.0)));
		// body lean follows the acceleration through the fixed gradient (one state, not two independent signals)
		const double pitchDeg = std::asin(r.fwd[1]) * kRadToDeg;
		worstLean = std::fmax(worstLean, std::fabs(pitchDeg - VehicleModel::kBodyDegPerG * accel[2] / VehicleModel::kGravity));
		worstSrs = std::fmax(worstSrs, std::fmax(std::fabs(r.srsLatV - r.vel[0]), std::fmax(std::fabs(r.srsLatA - r.latG), std::fabs(r.srsSpeed - r.speed))));
		worstSrs = std::fmax(worstSrs, std::fabs(r.srsPitch - pitchDeg));
	}
	std::printf("       packet consistency over %.0f s (peak %.2f g): |d(pos)/dt - vel| <= %.4f m/s, |d(vel)/dt - g fields| <= %.5f g, |speed - |vel|| <= %.6f m/s, "
	            "|d(distance)/dt - speed| <= %.4f m/s, vectors off orthonormal by <= %.1e, lean vs gradient <= %.4f deg, SRS fields <= %.5f\n",
	            rows.back().time, peakG, worstVel, worstG, worstSpeed, worstDistance, worstOrtho, worstLean, worstSrs);
	check(minDt > 0.002, "packet time strictly increases by the real tick length (smallest step %.4f s)", minDt);
	check(worstVel < 0.02, "emitted velocity = d(position)/dt (worst %.4f m/s at 20 m/s)", worstVel);
	check(worstG < 0.002 && peakG > 0.3, "emitted lateral / longitudinal g = d(velocity)/dt along the car's axes (worst %.5f g of %.2f g)", worstG, peakG);
	check(worstSpeed < 1e-4 && worstDistance < 0.02, "speed = |velocity|, distance integrates speed");
	check(worstOrtho < 1e-6, "roll / pitch vectors stay orthonormal");
	check(worstLean < 0.05, "body lean and acceleration come from one state (worst %.4f deg)", worstLean);
	check(worstSrs < 1e-3, "SRS packet: angles, lateral velocity, accelerations and speed describe the same state");
}

// ------------------------------------------------------------------ state machine

void testFirstRunCompleted() {
	WizardOptions o;
	o.firstRun = true;
	Harness h(o);
	h.link.setValue("x", "y"); // not connected yet: ignored
	h.link.connect();
	h.link.setValue("startup.wizard_completed", "1");
	h.link.values.clear();
	const bool closed = h.run(3, [&] { return h.core->closed(); });
	check(closed && h.core->exitCode() == 0 && h.link.values.empty() && h.link.saves == 0,
	      "--first-run with the wizard already completed: exits at once with code 0 and changes nothing");

	WizardOptions forced = o;
	forced.force = true;
	Harness f(forced);
	f.link.connect();
	f.link.setValue("startup.wizard_completed", "1");
	f.run(3, [&] { return f.core->closed(); });
	check(!f.core->closed() && f.core->page() == Page::Welcome, "--first-run --force: runs although completed");

	Harness gone(o);
	gone.run(2, [] { return false; });
	gone.link.driverRunning = false; // SteamVR closed while the first-run wizard waits on its welcome page
	const bool left = gone.run(15, [&] { return gone.core->closed(); });
	check(left && gone.t > 10 && gone.core->exitCode() == 1, "--first-run: leaves by itself ~10 s after the driver disappeared (t = %.0f s)", gone.t);
}

void testWelcomeChecks() {
	Harness h;
	h.link.driverRunning = false;
	h.run(3, [] { return false; });
	check(h.core->page() == Page::Welcome && !h.buttonEnabled(kPrimary) && contains(h.allText(), "start SteamVR"),
	      "no driver: welcome page waits and says to start SteamVR");
	h.click(kPrimary);
	check(h.core->page() == Page::Welcome, "no driver: Start does nothing");
	h.link.driverRunning = true;
	h.link.hmdPresent = false;
	h.run(3, [] { return false; });
	check(!h.buttonEnabled(kPrimary) && contains(h.allText(), "Waiting for the headset"), "driver but no headset: asks for the headset");
	h.link.hmdPresent = true;
	h.link.hooked = false;
	h.run(1, [] { return false; });
	check(!h.buttonEnabled(kPrimary) && contains(h.allText(), "could not attach"), "driver not hooked: says so");
	h.link.hooked = true;
	h.run(1, [] { return false; });
	check(h.buttonEnabled(kPrimary), "driver, hook and headset present: Start is enabled");
	h.click(kPrimary);
	check(h.core->page() == Page::Source, "Start leads to the source page");

	h.link.telemetryLive = false;
	h.run(2, [] { return false; });
	check(h.view().choices.empty() && contains(h.allText(), "Enable motion compensation") && contains(h.allText(), "Motion compensation for OVRMC"),
	      "no source found: explains how to enable the output in SimHub and FlyPT Mover");
	h.link.telemetryLive = true;
	h.link.trackerPresent = true;
	h.run(2, [] { return false; });
	check(h.view().choices.size() == 2 && contains(h.view().choices[0].title, "Sim Racing Studio") && contains(h.view().choices[1].detail, "DEMO-TRACKER"),
	      "sources appear by themselves: telemetry first, then the tracker with its serial");
}

void testSkipSetup() {
	Harness h;
	h.run(1, [] { return false; });
	h.click(kSecondary);
	const bool closed = h.run(4, [&] { return h.core->closed(); });
	check(closed && h.core->exitCode() == 0 && h.link.wizardCompleted() && h.link.saves == 1, "Skip setup: marks the wizard completed, saves, exits 0");
}

void testAutoExternal() {
	WizardOptions o;
	o.autoMode = true;
	o.autoSource = "srs";
	Harness h(o);
	h.externalMotion = true;
	bool handsFreeRecording = false, handsFreeVerify = false;
	const bool closed = h.run(150, [&] {
		if (h.core->page() == Page::Recording) handsFreeRecording = h.view().handsFree;
		if (h.core->page() == Page::Verify) handsFreeVerify = h.view().handsFree;
		return h.core->closed();
	});
	const WizardSummary& s = h.core->summary();
	double fwd, down, right;
	h.link.rig().truthOffsets(fwd, down, right);
	check(closed && h.core->exitCode() == 0 && s.ok && s.finished, "auto, external motion: runs to the end (exit %d, page %s, error '%s') in %.0f s of virtual time",
	      h.core->exitCode(), pageName(h.core->page()), s.error.c_str(), h.t);
	check(h.link.values["tracker.type"] == "srs" && h.link.values["startup.wizard_completed"] == "1" && h.link.saves >= 1 && h.link.wizardCompleted(),
	      "auto: tracker.type=srs set, wizard_completed=1 set, configuration saved");
	check(h.link.active() && h.link.autocalState() == AutocalState::Verified && !h.link.lockedReference,
	      "auto: result applied (not locked), compensation active, verification completed");
	check(s.solved && s.verified && std::fabs(s.offsetDown - down) < 1 && std::fabs(s.offsetForward - fwd) < 1 && std::fabs(s.verifyRmsMm - 1.2) < 1e-9,
	      "auto: summary carries the solved offsets (fwd %.1f, down %.1f, right %.1f cm) and the residual (%.1f mm)", s.offsetForward,
	      s.offsetDown, s.offsetRight, s.verifyRmsMm);
	check(handsFreeRecording && handsFreeVerify, "recording and verification pages are hands-free (gaze dwell disabled)");
	check(h.sender.starts == 0, "external motion: the telemetry sender is never started");
	const std::string report = h.core->reportLine();
	check(report.rfind("WIZARD_RESULT ok=1 rmsBeforeMm=", 0) == 0 && contains(report, " rmsAfterMm=") && contains(report, " verifyRmsMm=1.200") &&
	      contains(report, " corOffset=") && contains(report, " latencyMs=") && contains(report, " gains="),
	      "report line: %s", report.c_str());
}

void testManualSenderFlow() {
	Harness h;
	h.link.liveEstimates = false; // a driver without running estimates: the fixed-time rules apply
	h.link.residualMm[0] = 7.0; // first verification is poor, the second good
	h.link.residualMm[1] = 1.4;
	h.run(1, [] { return false; });
	h.click(kPrimary);
	h.run(1, [] { return false; });
	h.click(kChoice); // Sim Racing Studio telemetry
	check(h.toPage(Page::Posture), "telemetry source selected -> posture page (tracker.type=%s)", h.link.values["tracker.type"].c_str());
	check(contains(h.allText(), "rest your head against the seat"), "posture page tells the user how to sit");
	h.click(kPrimary);
	check(h.core->page() == Page::Probe && contains(h.allText(), "No controller or tracker found"), "after the posture page: optional controller page (none found here)");
	h.click(kSecondary);
	check(h.core->page() == Page::Motion && h.view().choices.size() == 3 && contains(h.view().choices[0].detail, "Start roll test"),
	      "motion page offers external motion (with the SimHub instructions) and the built-in sender");
	h.click(kChoice + 1);
	check(h.core->page() == Page::Safety && h.sender.starts == 0 && h.link.autocalState() == AutocalState::Idle,
	      "built-in sender: a safety warning comes first, nothing moves yet");
	bool longDwell = false;
	for (const Button& b : h.view().buttons)
		if (b.id == kPrimary) longDwell = b.dwellSeconds >= 3.0;
	check(longDwell, "the confirmation button needs a longer gaze dwell");
	h.link.failNextSolve = static_cast<uint32_t>(SolveFailure::Inconsistent);
	h.click(kPrimary);
	h.run(0.5, [] { return false; });
	check(h.core->page() == Page::Recording && h.sender.starts == 0 && h.link.recordingStarts == 0 && !h.view().big.empty() &&
	      contains(h.allText(), "about to begin moving") && h.view().handsFree,
	      "confirmed: a 3 s countdown comes first (showing \"%s\"), nothing has been started", h.view().big.c_str());
	std::string digits = h.view().big;
	h.run(1.0, [] { return false; });
	digits += h.view().big;
	h.run(1.0, [] { return false; });
	digits += h.view().big;
	check(digits == "321" && h.sender.starts == 0, "countdown shows 3, 2, 1 and the sender is still not started after 2.5 s");
	check(h.run(2, [&] { return h.sender.starts == 1 && h.link.autocalState() == AutocalState::Capturing; }) && h.view().big.empty(),
	      "countdown over: recording starts and the sender runs (DiRT protocol: %d)", h.sender.config().protocol == SenderProtocol::Dirt);
	check(h.view().handsFree && h.view().bars.size() == 5 && h.view().bars[2].label == "Yaw (turning)" && h.view().bars[2].value == "not yet",
	      "recording page: hands-free, live bars for pitch / roll / yaw / headset / time; yaw is always listed (\"%s\")", h.view().bars.size() > 2 ? h.view().bars[2].value.c_str() : "");
	h.run(3, [] { return false; });
	check(contains(h.view().title, "Warming up") && h.link.recordingStarts == 1, "sender still ramping up: page says warming up, nothing is solved yet");
	const double warmStart = h.t;
	const bool restarted = h.run(10, [&] { return h.link.recordingStarts == 2; }) && contains(h.view().title, "Recording");
	check(restarted, "amplitude settled: the recording is restarted so the ramp-up is not in the data (after %.1f s)", h.t - warmStart);
	const double recordStart = h.t;
	const bool solvedAfter = h.toPage(Page::Result, 60) && h.t - recordStart >= 26.0 && h.t - recordStart < 29.0;
	check(solvedAfter, "solves by itself after 26 s of full-size moves (%.1f s after the restart)", h.t - recordStart);
	check(contains(h.allText(), "Keep your head resting") || contains(h.allText(), "did not follow"),
	      "failed solve (inconsistent): explained in plain words: \"%s\"", h.view().intro.empty() ? "" : h.view().intro[0].c_str());
	check(h.run(3, [&] { return !h.sender.busy(); }) && h.sender.stops == 1, "the sender was ramped down when the recording ended");
	h.click(kPrimary); // record again
	check(h.toPage(Page::Result, 70) && h.link.autocalState() == AutocalState::Solved && h.sender.starts == 2 && h.link.recordingStarts == 4,
	      "record again -> warm-up, restart, solved");
	const std::string result = h.allText();
	check(contains(result, "47 cm below") && contains(result, "23 cm behind") && contains(result, "to the right of") && contains(result, "ms after"),
	      "result in plain words: \"%s\"", h.view().intro.empty() ? "" : h.view().intro[0].c_str());
	h.click(kPrimary); // Apply
	check(h.core->page() == Page::ApplyQuestion && h.view().choices.size() == 2, "Apply asks the one question about the tracking origin");
	h.click(kChoice); // yes: base stations -> lock
	check(h.toPage(Page::Verify, 5) && h.link.lockedReference && h.link.active(), "answer yes: applied with the reference pose locked, compensation active");
	const int startsBeforeVerify = h.sender.starts;
	h.run(2.5, [] { return false; });
	check(h.sender.starts == startsBeforeVerify && !h.view().big.empty() && h.link.verifyRuns == 0,
	      "before the rig is moved again for the check: countdown (\"%s\"), sender not started yet", h.view().big.c_str());
	check(h.toPage(Page::VerifyResult, 40) && h.link.verifyRuns == 1, "verification runs by itself for 15 s");
	check(contains(h.view().title, "Not quite") && contains(h.allText(), "7.0 mm"), "7 mm residual: verdict 'not quite there', offers to refine");
	h.click(kSecondary); // Refine
	check(h.core->page() == Page::Recording && !h.link.active(), "refine: compensation off, recording again");
	check(h.toPage(Page::Result, 70), "refinement solved");
	h.click(kPrimary);
	h.click(kChoice);
	check(h.toPage(Page::VerifyResult, 50) && h.link.verifyRuns == 2, "second verification done");
	check(contains(h.view().title, "Excellent") && h.core->summary().refinements == 1, "1.4 mm residual: verdict excellent after one refinement");
	h.click(kPrimary);
	check(contains(h.allText(), "Run ovrmc-screen"), "finish page points monitor users at ovrmc-screen");
	check(h.core->page() == Page::Finish && h.view().choices.size() == 1 && h.view().choices[0].checked,
	      "finish page: auto-activation offered, preselected because the reference is locked");
	h.click(kChoice);
	check(!h.view().choices[0].checked, "auto-activation can be switched off");
	h.click(kChoice);
	h.click(kPrimary);
	// saving leads to the end card, which names the author, the original projects and the two charities
	const bool card = h.run(5, [&] { return h.core->page() == Page::Credits; });
	const std::string cardText = h.view().title + " " + h.allText();
	check(card && !h.core->closed() && contains(cardText, "Made by Silyn") && contains(cardText, "OpenVR-MotionCompensation") &&
	          contains(cardText, "OpenXR-MotionCompensation") && contains(cardText, "opentrack") && contains(cardText, "www.ablegamers.org") &&
	          contains(cardText, "www.specialeffect.org.uk") && h.view().buttons.size() == 1,
	      "end card after saving: author, original projects, donation hint, one Close button");
	h.click(kPrimary);
	const bool closed = h.run(5, [&] { return h.core->closed(); });
	check(closed && h.core->exitCode() == 0 && h.link.values["startup.auto_activate"] == "1" && h.link.wizardCompleted() && h.link.saves == 1,
	      "finish: auto_activate=1, wizard_completed=1, saved, exit 0");
	check(h.core->canExit() || h.run(3, [&] { return h.core->canExit(); }), "process may exit once the sender is idle");
}

void toMotionPage(Harness& h);

void testCountdownCancel() {
	Harness h;
	h.run(1, [] { return false; });
	h.click(kPrimary);
	h.run(1, [] { return false; });
	h.click(kChoice);
	h.toPage(Page::Posture);
	h.click(kPrimary);
	h.click(kSecondary);
	h.click(kChoice + 1);
	h.click(kPrimary); // confirm the safety page
	h.run(1.5, [] { return false; });
	h.click(kBack); // Cancel during the countdown
	h.run(5, [] { return false; });
	check(h.core->page() == Page::Motion && h.sender.starts == 0 && h.link.recordingStarts == 0,
	      "Cancel during the countdown: back on the motion page, the sender was never started (no packet), nothing recorded");
	h.click(kChoice + 1);
	h.click(kPrimary);
	h.run(1.5, [] { return false; });
	h.core->requestClose(); // Esc during the countdown
	h.run(5, [] { return false; });
	check(h.core->closed() && h.sender.starts == 0 && h.core->canExit(), "Esc during the countdown: closes at once, the sender was never started");

	WizardOptions fast;
	fast.noCountdown = true;
	Harness n(fast);
	n.run(1, [] { return false; });
	n.click(kPrimary);
	n.run(1, [] { return false; });
	n.click(kChoice);
	n.toPage(Page::Posture);
	n.click(kPrimary);
	n.click(kSecondary);
	n.click(kChoice + 1);
	n.click(kPrimary);
	n.run(0.5, [] { return false; });
	check(n.sender.starts == 1, "--no-countdown: the sender starts at once");

	WizardOptions automatic;
	automatic.autoMode = true;
	automatic.autoSource = "srs";
	automatic.autoMotion = "dirt";
	Harness a(automatic);
	double firstStartAt = -1, recordingAt = -1;
	a.run(30, [&] {
		if (a.core->page() == Page::Recording && recordingAt < 0) recordingAt = a.t;
		if (a.sender.starts == 1 && firstStartAt < 0) firstStartAt = a.t;
		return firstStartAt >= 0;
	});
	check(firstStartAt - recordingAt >= 2.9 && firstStartAt - recordingAt < 3.6, "--auto keeps the countdown: sender starts %.1f s after the page appears",
	      firstStartAt - recordingAt);
	a.core->requestClose();
}

void testFilterPage() {
	WizardOptions o;
	o.dashboard = true;
	Harness h(o);
	std::string saved = "001010"; // what the user chose last time: yaw + sway
	h.env.loadFilterAxes = [&saved] { return saved; };
	h.env.saveFilterAxes = [&saved](const std::string& axes) { saved = axes; };
	h.core = std::make_unique<WizardCore>(h.link, h.sender, o, h.env);
	h.link.connect();
	h.link.setValue("startup.wizard_completed", "1");
	h.link.setValue("tracker.type", "srs");
	h.link.values.clear();
	h.run(2, [] { return false; });
	bool entry = false;
	for (const Button& b : h.view().buttons) entry = entry || (b.id == kChoice + 4 && contains(b.label, "Vibration filter: off"));
	check(entry, "home page has the vibration filter entry showing its state");
	h.click(kChoice + 4);
	h.run(1.5, [] { return false; });
	check(h.core->page() == Page::Filters && !h.core->wizardActive() && h.view().steppers.size() == 1 && h.view().chips.size() == 8 &&
	      contains(h.view().status.text, "Smooths fast vibrations") && h.view().chips[6].checked && !h.view().chips[7].checked &&
	      h.view().chips[2].checked && h.view().chips[4].checked && !h.view().chips[0].checked,
	      "vibration filter page: toggle, strength, 6 axis chips + 2 presets; remembered axes (yaw + sway) shown as the traction-loss preset");
	h.click(kChoice); // on
	check(h.link.stabilizerOn && h.link.values["input_stabilizer.enabled"] == "1" && h.link.values["input_stabilizer.yaw"] == "1" &&
	      h.link.values["input_stabilizer.sway"] == "1" && h.link.values["input_stabilizer.roll"] == "0" && h.link.values["input_stabilizer.heave"] == "0",
	      "switching it on applies live and re-sends the remembered per-axis choice");
	h.click(kChoice + 21);
	h.click(kChoice + 21);
	check(std::fabs(h.link.stabilizerStrength - 0.60) < 1e-9 && h.view().steppers[0].value == "0.60", "strength + twice: 0.50 -> 0.60 in 0.05 steps, live");
	for (int i = 0; i < 30; ++i) h.click(kChoice + 20);
	check(h.link.stabilizerStrength == 0.0 && h.view().steppers[0].value == "0.00", "strength stops at 0");
	h.click(kChoice + 21);
	h.click(kChoice + 17); // preset: all axes
	check(saved == "111111" && h.link.values["input_stabilizer.roll"] == "1" && h.view().chips[7].checked && !h.view().chips[6].checked,
	      "preset \"All axes\": sent to the driver and remembered in the wizard's settings");
	h.click(kChoice + 10); // roll off
	check(saved == "011111" && h.link.values["input_stabilizer.roll"] == "0" && !h.view().chips[0].checked && !h.view().chips[7].checked, "single axis chip toggles that axis only");
	const int savesBefore = h.link.saves;
	h.run(1.0, [] { return false; });
	const bool notYet = h.link.saves == savesBefore && h.buttonEnabled(kPrimary);
	h.run(1.6, [] { return false; });
	check(notYet && h.link.saves == savesBefore + 1 && !h.buttonEnabled(kPrimary), "auto-save about 2 s after the last change (and the Save button shows it)");
	h.click(kExtra);
	check(h.view().steppers.size() == 3 && contains(h.allText(), "sets both to 0"), "Advanced: position / rotation smoothing with the note about the automatic calibration");
	h.click(kChoice + 22);
	h.click(kPrimary);
	check(std::fabs(h.link.translationStrength - 0.45) < 1e-9 && h.link.saves == savesBefore + 2, "advanced slider applies live; Save saves at once");
	h.click(kBack);
	check(h.core->page() == Page::Home, "Back returns to the home page");
}

void testMarkerDevice() {
	// the driver drives a marker device (RGB arrows): the toggle switches THAT, no overlay marker is drawn
	WizardOptions o;
	o.dashboard = true;
	Harness h(o);
	h.link.markerDevice = true;
	h.link.connect();
	h.link.setValue("startup.wizard_completed", "1");
	h.link.setValue("tracker.type", "srs");
	h.run(2, [] { return false; });
	check(contains(h.view().choices[2].title, "Show pivot marker (RGB arrows)") && !h.view().choices[2].checked, "home: marker toggle reflects the device (hidden)");
	const int saves = h.link.saves;
	h.click(kChoice + 3);
	h.run(0.5, [] { return false; });
	check(h.link.markerShown && h.link.values["startup.show_marker"] == "1" && h.link.saves == saves + 1 && h.view().choices[2].checked && !h.core->marker().show,
	      "marker device present: the toggle sends startup.show_marker=1 and saves; no overlay triads are drawn");
	h.click(kChoice + 3);
	h.run(0.5, [] { return false; });
	check(!h.link.markerShown && !h.view().choices[2].checked, "... and hides it again");
	// wizard: shown automatically while recording / result / verify, restored afterwards
	h.externalMotion = true;
	toMotionPage(h);
	h.click(kChoice);
	h.run(3, [] { return false; });
	check(h.core->page() == Page::Recording && h.link.markerShown, "wizard recording: the hidden marker device is switched on automatically");
	h.toPage(Page::Result, 60);
	check(h.link.markerShown && !h.core->marker().show, "result page: still shown (by the device, not by overlays)");
	h.core->requestClose(); // cancel -> home
	h.run(0.5, [] { return false; });
	check(h.core->page() == Page::Home && !h.link.markerShown, "wizard cancelled: the user's previous choice (hidden) is restored");
	h.click(kChoice + 3); // the user wants it on
	h.run(0.5, [] { return false; });
	toMotionPage(h);
	h.click(kChoice);
	h.toPage(Page::Result, 60);
	h.core->requestClose();
	h.run(0.5, [] { return false; });
	check(h.link.markerShown, "marker was already visible: the wizard leaves it visible afterwards");

	// no marker device: the same toggle switches the overlay marker
	Harness n(o);
	n.link.connect();
	n.link.setValue("startup.wizard_completed", "1");
	n.run(2, [] { return false; });
	n.click(kChoice + 3);
	check(n.core->marker().show && n.view().choices[2].checked && n.link.values.count("startup.show_marker") == 0, "no marker device: the toggle switches the overlay marker");
}

void testSenderFailure() {
	Harness h;
	h.sender.failAfter = 12.0;
	h.run(1, [] { return false; });
	h.click(kPrimary);
	h.run(1, [] { return false; });
	h.click(kChoice);
	h.toPage(Page::Posture);
	h.click(kPrimary);
	h.click(kSecondary); // probe page: use the headset
	h.click(kChoice + 2); // SRS sender
	h.click(kPrimary);
	const bool problem = h.toPage(Page::Problem, 30);
	check(problem && contains(h.allText(), "did not respond") && h.link.autocalState() == AutocalState::Idle,
	      "rig does not respond to the sender: recording cancelled, problem page with the sender's message");
	check(h.sender.config().protocol == SenderProtocol::Srs, "the SRS choice selects the SRS protocol");
	h.click(kPrimary);
	check(h.core->page() == Page::Motion, "Try again leads back to the motion choice");
}

void testNoMovementHint() {
	Harness h;
	h.run(1, [] { return false; });
	h.click(kPrimary);
	h.run(1, [] { return false; });
	h.click(kChoice);
	h.toPage(Page::Posture);
	h.click(kPrimary);
	h.click(kSecondary); // probe page: use the headset
	h.click(kChoice); // external, but nobody starts a test
	h.run(25, [] { return false; });
	check(h.core->page() == Page::Recording && h.view().status.kind == Line::Warn && contains(h.view().status.text, "has not moved"),
	      "no telemetry movement after 20 s: concrete help (\"%s\")", h.view().status.text.c_str());
	h.click(kBack);
	check(h.core->page() == Page::Motion && h.link.autocalState() == AutocalState::Idle, "Cancel: recording discarded, back to the motion choice");

	// small moves on both axes: not solved at 20 s, a hint is shown, solved at the 45 s time-out
	RigConfig tiny;
	tiny.selfTestRollDeg = 1.3;
	tiny.selfTestPitchDeg = 1.3;
	Harness small(WizardOptions{}, tiny);
	small.externalMotion = true;
	small.run(1, [] { return false; });
	small.click(kPrimary);
	small.run(1, [] { return false; });
	small.click(kChoice);
	small.toPage(Page::Posture);
	small.click(kPrimary);
	small.click(kSecondary); // probe page: use the headset
	small.click(kChoice);
	small.run(32, [] { return false; });
	check(small.core->page() == Page::Recording && small.view().status.kind == Line::Warn && contains(small.view().status.text, "Bigger moves give a more accurate result"),
	      "external motion with small moves (2.6 deg peak-to-peak): no solve at 20 s, hint shown: \"%s\"", small.view().status.text.c_str());
	const bool smallSolved = small.toPage(Page::Result, 30);
	check(smallSolved && small.t > 45 && small.link.autocalState() == AutocalState::Solved, "... and solved at the 45 s time-out (t = %.0f s)", small.t);
	Harness now(WizardOptions{}, tiny);
	now.externalMotion = true;
	now.run(1, [] { return false; });
	now.click(kPrimary);
	now.run(1, [] { return false; });
	now.click(kChoice);
	now.toPage(Page::Posture);
	now.click(kPrimary);
	now.click(kSecondary); // probe page: use the headset
	now.click(kChoice);
	now.run(28, [] { return false; });
	now.click(kPrimary); // Solve now
	check(now.toPage(Page::Result, 3) && now.t < 35, "\"Solve now\" overrides the quality gate (t = %.0f s)", now.t);

	// one axis only: solves after 45 s with a note about what could not be measured
	RigConfig rollOnly;
	rollOnly.selfTestPitchDeg = 0.0;
	Harness one(WizardOptions{}, rollOnly);
	one.externalMotion = true;
	one.run(1, [] { return false; });
	one.click(kPrimary);
	one.run(1, [] { return false; });
	one.click(kChoice);
	one.toPage(Page::Posture);
	one.click(kPrimary);
	one.click(kSecondary); // probe page: use the headset
	one.click(kChoice);
	one.run(30, [] { return false; });
	check(one.core->page() == Page::Recording && contains(one.allText(), "Now run the pitch test"), "roll only: asks for the pitch test");
	const bool solved = one.toPage(Page::Result, 40);
	check(solved && one.t > 45 && contains(one.allText(), "record a pitch test"),
	      "roll only: solves after 45 s and says that front/back needs a pitch test (t = %.0f s)", one.t);
}

void testPhysicalPath() {
	WizardOptions o;
	o.autoMode = true;
	o.autoSource = "physical";
	Harness h(o);
	h.link.trackerPresent = true;
	h.link.verifyWorks = false; // an older driver that does not measure with physical trackers
	h.link.connect();
	h.link.setValue("tracker.load_ref_pose_from_file", "1");
	const bool closed = h.run(60, [&] { return h.core->closed(); });
	check(closed && h.core->exitCode() == 0 && h.core->summary().ok, "physical tracker, auto: runs to the end (page %s, error '%s')",
	      pageName(h.core->page()), h.core->summary().error.c_str());
	check(h.link.values["tracker.type"] == "physical" && h.link.values["tracker.serial"] == "DEMO-TRACKER" &&
	      h.link.values["tracker.load_ref_pose_from_file"] == "0",
	      "physical: tracker.type, tracker.serial set and a stale locked reference pose released");
	check(h.link.active() && h.link.wizardCompleted() && h.link.autocalState() != AutocalState::Capturing && h.sender.starts == 0,
	      "physical: calibrated and active, no automatic calibration, no sender");
	check(!h.core->summary().verified, "physical, driver without verification support: the check is skipped after 3 s instead of hanging");

	Harness v(o);
	v.link.trackerPresent = true;
	v.link.residualMm[0] = 1.8;
	bool sawResult = false;
	std::string resultText;
	const bool done = v.run(60, [&] {
		if (v.core->page() == Page::VerifyResult && !sawResult) {
			sawResult = true;
			resultText = v.allText();
		}
		return v.core->closed();
	});
	check(done && v.core->exitCode() == 0 && sawResult && v.core->summary().verified && std::fabs(v.core->summary().verifyRmsMm - 1.8) < 1e-9 &&
	      v.link.verifyRuns == 1 && v.t > 15,
	      "physical, current driver: the 15 s verification runs and its residual is reported (%.1f mm, t = %.0f s)", v.core->summary().verifyRmsMm, v.t);
	check(contains(resultText, "Excellent") && contains(resultText, "1.8 mm") && !contains(resultText, "rig moved 0.0"),
	      "physical verification result page: \"%s\"", resultText.c_str());
}

void testCloseWhileMoving() {
	Harness h;
	h.run(1, [] { return false; });
	h.click(kPrimary);
	h.run(1, [] { return false; });
	h.click(kChoice);
	h.toPage(Page::Posture);
	h.click(kPrimary);
	h.click(kSecondary); // probe page: use the headset
	h.click(kChoice + 1);
	h.click(kPrimary);
	h.run(8, [] { return false; });
	check(h.sender.busy() && h.link.autocalState() == AutocalState::Capturing, "(sender running, recording)");
	h.core->requestClose(); // Esc
	check(h.core->closed() && !h.core->canExit() && h.sender.stops == 1, "Esc while the rig moves: sender told to ramp down, process must wait");
	h.step();
	check(h.link.autocalState() == AutocalState::Idle, "Esc: recording cancelled in the driver");
	const bool exitable = h.run(5, [&] { return h.core->canExit(); });
	check(exitable && h.core->exitCode() == 1, "exit allowed only after the ramp-down, exit code 1 (not completed)");

	// driver disappears while the sender runs
	Harness d;
	d.run(1, [] { return false; });
	d.click(kPrimary);
	d.run(1, [] { return false; });
	d.click(kChoice);
	d.toPage(Page::Posture);
	d.click(kPrimary);
	d.click(kSecondary); // probe page: use the headset
	d.click(kChoice + 1);
	d.click(kPrimary);
	d.run(6, [] { return false; });
	d.link.driverRunning = false;
	const bool problem = d.toPage(Page::Problem, 6);
	check(problem && d.sender.stops == 1 && contains(d.allText(), "connection to the driver was lost"),
	      "driver lost while the rig moves: sender ramped down, problem page");

	// headset disappears while the sender runs
	Harness g;
	g.run(1, [] { return false; });
	g.click(kPrimary);
	g.run(1, [] { return false; });
	g.click(kChoice);
	g.toPage(Page::Posture);
	g.click(kPrimary);
	g.click(kSecondary); // probe page: use the headset
	g.click(kChoice + 1);
	g.click(kPrimary);
	g.run(6, [] { return false; });
	g.link.hmdPresent = false;
	check(g.toPage(Page::Problem, 3) && g.sender.stops == 1, "headset lost while the rig moves: sender ramped down, problem page");
}

// Clicks from the welcome page to the given page of the telemetry path (headset, not probe).
void toMotionPage(Harness& h) {
	h.run(1, [] { return false; });
	if (h.core->page() == Page::Home) h.click(kChoice + 2);
	h.click(kPrimary);
	h.run(1, [] { return false; });
	h.click(kChoice);
	h.toPage(Page::Posture);
	h.click(kPrimary);
	h.click(kSecondary);
}

void testPivotWording() {
	// SimHub-like: reference point far below the physical pivot
	Harness h;
	h.externalMotion = true;
	h.link.referenceShiftCm[0] = -24.0;
	h.link.referenceShiftCm[1] = 89.0;
	toMotionPage(h);
	h.click(kChoice);
	bool sawLive = false, sawSettling = false;
	h.run(60, [&] {
		if (h.core->page() == Page::Recording && contains(h.allText(), "Pivot so far:")) sawLive = true;
		if (h.core->page() == Page::Recording && contains(h.view().status.text, "Settling")) sawSettling = true;
		return h.core->page() == Page::Result;
	});
	const std::string text = h.allText();
	check(h.core->page() == Page::Result && contains(h.view().intro[0], "Your rig pivots about a point 47 cm below, 23 cm behind and 1 cm to the right of your headset."),
	      "result headline uses the physical pivot: \"%s\"", h.view().intro.empty() ? "" : h.view().intro[0].c_str());
	check(contains(text, "Your motion software reports movement relative to a point 136 cm below, 47 cm behind and 1 cm to the right of your headset - that is normal"),
	      "the telemetry reference point is a secondary, explained line");
	check(contains(text, "Left / right check: the reference point is 1 cm to the right of your head, facing 2\xC2\xB0 to the right of where you looked during the test"),
	      "left / right sanity line in words");
	check(sawLive && sawSettling && h.t > 14 && h.t < 34 && !contains(text, "Yaw was"),
	      "live estimate shown while recording (\"Pivot so far\", \"Settling...\"); solved on convergence at t = %.0f s; no word about yaw on a rig without it", h.t);
	check(h.core->summary().pivotValid && std::fabs(h.core->summary().pivotDown - 46.7) < 0.01 && std::fabs(h.core->summary().offsetDown - 135.7) < 0.01 &&
	      contains(h.core->reportLine(), " pivot=-22.66,46.70,1.20 pivotValid=1"),
	      "summary / report carry both points");
	const MarkerInfo m = h.core->marker();
	check(m.show && m.haveReference && m.havePivot && std::fabs(m.pivot[1] - h.link.rig().config().cor.p.y) < 1e-9, "result page: pivot marker on, at the reference pose and the pivot");

	// physical pivot unknown: only the reference point, worded as such; components below 1 cm are left out
	Harness u;
	u.externalMotion = true;
	u.link.pivotValid = false;
	u.link.referenceShiftCm[2] = -1.0; // right: 1.2 - 1.0 = 0.2 cm -> omitted
	toMotionPage(u);
	u.click(kChoice);
	u.toPage(Page::Result, 60);
	const std::string headline = u.view().intro.empty() ? "" : u.view().intro[0];
	check(contains(headline, "Your motion software reports the rig's movement relative to a point 47 cm below and 23 cm behind your headset.") &&
	      !contains(u.allText(), "pivots about") && !contains(u.allText(), " 0 cm"),
	      "no physical pivot: reference point only, never \"0 cm\": \"%s\"", headline.c_str());
	check(contains(u.allText(), "centred left-to-right on your head"), "a lateral offset below 1 cm reads \"centred left-to-right\"");
	check(!u.core->marker().havePivot && u.core->marker().show, "no pivot marker without a valid pivot");
}

void testProbePage() {
	Harness h;
	h.externalMotion = true;
	h.link.trackerPresent = true;      // generic tracker, not the reference here (telemetry source): a candidate
	h.link.controllerPresent = true;
	h.link.clutterPresent = true;      // base stations and the virtual controller must not be offered
	h.run(1, [] { return false; });
	h.click(kPrimary);
	h.run(1, [] { return false; });
	h.click(kChoice);
	h.toPage(Page::Posture);
	h.click(kPrimary);
	h.run(0.2, [] { return false; });
	bool onlyReal = h.view().choices.size() == 2;
	for (const Choice& c : h.view().choices) onlyReal = onlyReal && !contains(c.title, "LHB-") && !contains(c.title, "Virtual");
	check(h.core->page() == Page::Probe && onlyReal && contains(h.view().choices[0].title, "Tracker DEMO-TRACKER") && contains(h.view().choices[1].title, "Controller DEMO-CTRL"),
	      "probe page lists real controllers / trackers only (%zu), not base stations or virtual devices", h.view().choices.size());
	check(!h.buttonEnabled(kPrimary) && h.buttonEnabled(kSecondary) && contains(h.allText(), "headrest") && contains(h.allText(), "for this one test") && contains(h.allText(), "On the seat is less accurate") && contains(h.allText(), "Next best: your headset"),
	      "nothing selected: only Skip is possible; the text asks for the SEAT");
	h.link.probeHeld = true;
	h.click(kChoice + 1);
	h.run(1.5, [] { return false; });
	check(h.link.probeSerial == "DEMO-CTRL" && contains(h.view().choices[1].detail, "moving") && !h.buttonEnabled(kPrimary),
	      "selected controller is picked up: shown as tracking and moving (\"%s\"), cannot be confirmed while moving", h.view().choices[1].detail.c_str());
	h.link.probeHeld = false;
	h.run(2.5, [] { return false; });
	check(contains(h.view().choices[1].detail, "holding still") && h.buttonEnabled(kPrimary) && h.view().choices.size() == 3 && h.view().choices[2].id == kExtra &&
	      h.view().choices[2].enabled,
	      "put down: holding still, can be used / seat base can be marked");
	h.click(kExtra);
	check(contains(h.view().choices[2].title, "Seat base marked"), "seat base marked from the controller's position");
	h.link.probeTracking = false;
	h.run(1, [] { return false; });
	check(contains(h.view().choices[1].detail, "Not tracking") && !h.buttonEnabled(kPrimary), "controller occluded: not tracking, cannot be confirmed");
	h.link.probeTracking = true;
	h.run(1.5, [] { return false; });
	h.click(kPrimary);
	check(h.core->page() == Page::Motion, "Use this controller -> motion page");
	h.click(kChoice);
	h.run(8, [] { return false; });
	check(h.core->page() == Page::Recording && contains(h.allText(), "you do not need to hold your head still") && !contains(h.view().title, "head still") &&
	      h.view().bars[2].label == "Controller travel",
	      "recording with a probe: the user is told the head is free");
	const double before = h.link.status_duration();
	h.link.probeTracking = false;
	h.run(4, [] { return false; });
	check(h.view().status.kind == Line::Warn && contains(h.view().status.text, "not being tracked") && h.link.status_duration() - before < 0.3,
	      "probe lost for > 2 s: recording pauses and a hint appears (\"%s\")", h.view().status.text.c_str());
	h.link.probeTracking = true;
	check(h.toPage(Page::Result, 60), "probe tracked again: recording resumes and solves");
	check(contains(h.allText(), "from the seat base you marked") && h.core->summary().probe, "result page compares the reference point with the marked seat base: %s",
	      contains(h.allText(), "For information") ? "far (neutral note)" : "close");
	h.click(kPrimary);
	h.click(kChoice + 1);
	check(h.toPage(Page::VerifyResult, 40) && h.link.probeSerial == "DEMO-CTRL", "probe stays selected through the verification");
	const std::string verdict = h.allText();
	check(contains(verdict, "Excellent") && contains(verdict, "Rig motion left over: 0.6 mm") && contains(verdict, "Your head moved 1.2 mm relative to the seat"),
	      "verdict from the probe residual, headset figure explained: \"%s\"", h.view().intro.empty() ? "" : h.view().intro[0].c_str());
	h.click(kPrimary);
	h.click(kPrimary);
	h.run(5, [&] { return h.core->page() == Page::Credits; });
	h.click(kPrimary); // the end card's Close
	h.run(5, [&] { return h.core->closed(); });
	check(h.core->closed() && h.link.probeSerial.empty() && contains(h.core->reportLine(), " probe=1 verifyProbeRmsMm=0.600"), "finished: probe cleared in the driver; report has the probe figures");

	// slid controller: poor fit is called out; cancel clears the probe
	Harness s;
	s.externalMotion = true;
	s.link.controllerPresent = true;
	s.link.failNextSolve = static_cast<uint32_t>(SolveFailure::Inconsistent);
	s.run(1, [] { return false; });
	s.click(kPrimary);
	s.run(1, [] { return false; });
	s.click(kChoice);
	s.toPage(Page::Posture);
	s.click(kPrimary);
	s.run(0.2, [] { return false; });
	s.click(kChoice);
	s.run(2.5, [] { return false; });
	s.click(kPrimary);
	s.click(kChoice);
	s.toPage(Page::Result, 60);
	check(contains(s.allText(), "it probably slid"), "probe + inconsistent recording: says the controller probably slid");
	s.core->requestClose();
	check(s.link.probeSerial.empty(), "cancelled: probe cleared");

	// without a probe the single verification figure carries the caveat
	Harness n;
	n.externalMotion = true;
	toMotionPage(n);
	n.click(kChoice);
	n.toPage(Page::Result, 60);
	n.click(kPrimary);
	n.click(kChoice + 1);
	n.toPage(Page::VerifyResult, 40);
	check(contains(n.allText(), "This includes any movement of your own head in the seat"), "no probe: the verification figure says it includes head movement");
}

void testDashboardHome() {
	WizardOptions o;
	o.dashboard = true;
	Harness h(o);
	h.link.connect();
	h.link.setValue("startup.wizard_completed", "1");
	h.link.setValue("tracker.type", "srs");
	h.run(2, [] { return false; });
	check(h.core->page() == Page::Home && !h.core->wizardActive() && h.view().choices.size() == 3 && contains(h.allText(), "Driver is running") &&
	      contains(h.allText(), "rig position from: Sim Racing Studio"),
	      "--dashboard: starts on the home page with status badges");
	h.click(kChoice);
	h.run(0.5, [] { return false; });
	check(h.link.active() && h.view().choices[0].checked && contains(h.view().choices[0].title, "ON"), "home: Activate switches compensation on");
	h.click(kChoice);
	h.run(0.5, [] { return false; });
	check(!h.link.active() && !h.view().choices[0].checked, "home: ... and off again");
	check(!h.core->marker().show, "pivot marker is off by default");
	h.click(kChoice + 3);
	check(h.core->marker().show && h.view().choices[2].checked, "home: \"Show pivot marker\" toggle");
	h.click(kChoice + 3);
	h.click(kChoice + 2);
	check(h.core->page() == Page::Welcome && h.core->wizardActive(), "home: Run setup again starts the wizard in the same widget");
	h.core->requestClose(); // Esc
	check(h.core->page() == Page::Home && !h.core->closed(), "Esc in the wizard returns to the home page instead of exiting");
	h.externalMotion = true;
	toMotionPage(h);
	h.click(kChoice);
	h.toPage(Page::Result, 60);
	h.click(kPrimary);
	h.click(kChoice + 1);
	h.toPage(Page::VerifyResult, 40);
	h.click(kPrimary);
	h.click(kPrimary);
	h.run(5, [&] { return h.core->page() == Page::Credits; });
	check(h.core->page() == Page::Credits && !h.core->closed(), "dashboard: the end card is shown before going back to the home page");
	h.click(kPrimary);
	const bool home = h.run(5, [&] { return h.core->page() == Page::Home; });
	check(home && !h.core->closed() && h.link.saves == 1 && contains(h.allText(), "Last check: view moved 1.2 mm"),
	      "wizard finished: back on the home page (process stays), last verification shown");
	check(!h.core->marker().show, "marker off again after the wizard");
	h.link.driverRunning = false;
	const bool gone = h.run(14, [&] { return h.core->closed(); });
	check(gone && h.core->exitCode() == 0, "driver gone for > 10 s: the companion exits (code 0)");

	WizardOptions first = o;
	first.firstRun = true;
	Harness f(first);
	const bool wizard = f.run(3, [&] { return f.core->page() == Page::Welcome; });
	check(wizard, "--dashboard --first-run, setup never completed: the wizard comes up by itself");
	f.core->requestClose();
	f.run(3, [] { return false; });
	check(f.core->page() == Page::Home, "... only once: after cancelling it stays on the home page");
	Harness done(first);
	done.link.connect();
	done.link.setValue("startup.wizard_completed", "1");
	done.run(3, [] { return false; });
	check(done.core->page() == Page::Home, "--dashboard --first-run, setup completed: home page, no wizard");
	Harness quit(o);
	quit.run(1, [] { return false; });
	quit.click(kSecondary);
	check(quit.core->closed() && quit.core->exitCode() == 0, "home: Quit closes the companion");

	// another driver's virtual marker device present: our overlay marker is not switched on automatically
	Harness v;
	v.externalMotion = true;
	v.link.clutterPresent = true;
	toMotionPage(v);
	v.click(kChoice);
	v.toPage(Page::Result, 60);
	check(!v.core->marker().show, "MotionPoseVirtualController present: no second marker by default");
}

bool closeTo(const Mat34& m, int row, int column, double value) { return std::fabs(m[static_cast<size_t>(row)][static_cast<size_t>(column)] - value) < 1e-6; }

void testMarkerMath() {
	// identity pose: the right-axis quad lies along +X, its centre half a length out, normal +Z
	Mat34 m = axisQuad(Pose{}, {1, 0, 0}, {0, 1, 0}, 0.25);
	check(closeTo(m, 0, 0, 1) && closeTo(m, 1, 1, 1) && closeTo(m, 2, 2, 1) && closeTo(m, 0, 3, 0.125) && closeTo(m, 1, 3, 0) && closeTo(m, 2, 3, 0) && closeTo(m, 1, 0, 0) && closeTo(m, 0, 1, 0),
	      "marker: identity pose, right axis -> identity rotation, centre (0.125, 0, 0)");
	// forward axis of the identity pose is -Z: quad X = (0,0,-1), Y = up, normal = X x Y = (1,0,0)
	m = axisQuad(Pose{{1, 2, 3}, Quat{}}, {0, 0, -1}, {0, 1, 0}, 0.25);
	check(closeTo(m, 2, 0, -1) && closeTo(m, 1, 1, 1) && closeTo(m, 0, 2, 1) && closeTo(m, 0, 3, 1) && closeTo(m, 1, 3, 2) && closeTo(m, 2, 3, 2.875),
	      "marker: forward axis points along -Z, centre 12.5 cm in front of the origin (1, 2, 2.875)");
	// pose turned 90 degrees to the left (yaw +90 about +Y): forward becomes -X, right becomes -Z
	const Pose left{{0, 1, 0}, fromAxisAngle({0, 1, 0}, kPi / 2)};
	m = axisQuad(left, {0, 0, -1}, {0, 1, 0}, 0.2);
	const Mat34 r = axisQuad(left, {1, 0, 0}, {0, 1, 0}, 0.2);
	check(closeTo(m, 0, 0, -1) && closeTo(m, 0, 3, -0.1) && closeTo(m, 1, 3, 1) && closeTo(r, 2, 0, -1) && closeTo(r, 2, 3, -0.1),
	      "marker: yaw +90 deg -> forward quad along -X, right quad along -Z");
	bool rightHanded = true;
	for (const AxisQuad& q : kTriadQuads) {
		const Mat34 t = axisQuad(Pose{{0.3, 0.2, -0.1}, fromEuler({0.3, -0.7, 0.2})}, q.direction, q.up, 0.25);
		const Vec3 x{t[0][0], t[1][0], t[2][0]}, y{t[0][1], t[1][1], t[2][1]}, z{t[0][2], t[1][2], t[2][2]};
		rightHanded = rightHanded && std::fabs(dot(cross(x, y), z) - 1.0) < 1e-5 && std::fabs(dot(x, y)) < 1e-6 && std::fabs(length(x) - 1.0) < 1e-6;
	}
	check(rightHanded, "marker: all six triad quads are orthonormal and right-handed (determinant +1)");
	check(dot(kTriadQuads[0].up, kTriadQuads[1].up) == 0 && dot(kTriadQuads[2].up, kTriadQuads[3].up) == 0 && dot(kTriadQuads[4].up, kTriadQuads[5].up) == 0,
	      "marker: the two quads of each axis are perpendicular to each other");
	// label 1 m in front (-Z) of an eye at the origin faces back towards +Z, upright, X to the viewer's right
	m = billboard({0, 1.5, -1}, {0, 1.6, 0});
	check(closeTo(m, 2, 2, 1) && closeTo(m, 1, 1, 1) && closeTo(m, 0, 0, 1) && closeTo(m, 1, 3, 1.5), "marker: label faces the eye (+Z towards the viewer), upright");
	m = billboard({1, 0, 0}, {0, 0, 0}); // label to the right of the eye faces -X; its X axis is then -Z... seen from the eye: to the right
	check(closeTo(m, 0, 2, -1) && closeTo(m, 2, 0, 1) && closeTo(m, 1, 1, 1), "marker: label to the right of the eye faces -X, its X axis (+Z) is the viewer's right");
}

void testTexts() {
	bool all = true;
	for (uint32_t f = 1; f <= 4; ++f) all = all && WizardCore::describeFailure(static_cast<SolveFailure>(f)).size() > 40;
	check(all, "every solver failure has a helpful message");
	{
		// the file shared by SimHub and FlyPT Mover is named after whichever program is running
		Harness h;
		std::string running;
		h.env.probeSource = [](TrackerType type) { return type == TrackerType::FlyPt; };
		h.env.motionRigPosePublisher = [&running] { return running; };
		h.core = std::make_unique<WizardCore>(h.link, h.sender, WizardOptions{}, h.env);
		h.run(1, [] { return false; });
		h.click(kPrimary);
		h.run(1, [] { return false; });
		const std::string both = h.view().choices.empty() ? "" : h.view().choices[0].title;
		running = "SimHub";
		h.run(4, [] { return false; });
		const std::string simHub = h.view().choices.empty() ? "" : h.view().choices[0].title;
		check(both == "SimHub / FlyPT Mover" && simHub == "SimHub", "flypt source is shown as \"%s\", or \"%s\" when SimHub is the program running",
		      both.c_str(), simHub.c_str());
	}
	check(std::string(WizardCore::verdictFor(1.9)) == "excellent" && std::string(WizardCore::verdictFor(4.9)) == "good" &&
	      std::string(WizardCore::verdictFor(5.1)) == "needs refinement",
	      "verdict thresholds: < 2 mm excellent, < 5 mm good");
}

// ------------------------------------------------------------------ test options, attempts, head movement

void testTestOptions() {
	Harness h;
	toMotionPage(h);
	h.run(0.2, [] { return false; });
	check(h.core->page() == Page::Motion && h.view().choices.size() == 3 && h.buttonEnabled(kExtra) &&
	      contains(h.view().status.text, "vibration filter on (50 %)") && contains(h.view().status.text, "5.0") &&
	      contains(h.view().status.text, "normal speed"),
	      "motion page shows the test options: filter on at 50 %%, 5 degree moves, normal speed (\"%s\")", h.view().status.text.c_str());
	h.click(kExtra);
	check(h.core->page() == Page::Options && h.view().choices.size() == 2 && h.view().choices[0].checked && !h.view().choices[1].checked &&
	      h.view().steppers.size() == 2 && contains(h.allText(), "delays the rig position by about 42 ms") &&
	      contains(h.allText(), "does not change the test itself"),
	      "options page: filter on, normal speed, two steppers, and the caveats of the filter in plain words");
	h.click(kChoice + 21); // strength +
	h.click(kChoice + 21);
	h.click(kChoice + 22); // size -
	h.click(kChoice + 1);  // slow
	check(contains(h.view().steppers[0].value, "60 %") && contains(h.view().steppers[1].value, "4.5") && h.view().choices[1].checked,
	      "options page: steppers change strength (60 %%) and size (4.5 deg), toggle selects half speed");
	check(h.link.values.count("input_stabilizer.enabled") == 0, "nothing is sent to the driver while the options are being chosen");
	h.click(kBack);
	check(h.core->page() == Page::Motion && contains(h.view().status.text, "on (60 %)") && contains(h.view().status.text, "half speed"),
	      "Back: the motion page shows the new choices");
	h.click(kChoice + 1);
	h.click(kPrimary); // safety page
	check(h.link.values["input_stabilizer.enabled"] == "1" && h.link.values["input_stabilizer.strength"] == "0.60" && h.link.stabilizerOn,
	      "starting the test switches the filter on in the driver at the chosen strength");
	h.run(6, [&] { return h.sender.starts == 1; });
	check(h.sender.starts == 1 && std::fabs(h.sender.config().targetDeg - 4.5) < 1e-9 && std::fabs(h.sender.config().speed - 0.5) < 1e-9 &&
	      h.sender.config().yaw && !h.sender.config().combinedFirst,
	      "the sender gets the chosen size and speed, tries yaw, and starts with single-axis moves");
	const bool result = h.toPage(Page::Result, 200);
	check(result && h.link.autocalState() == AutocalState::Solved, "half speed: the recording still ends in a result (t = %.0f s)", h.t);
	h.click(kPrimary);
	h.click(kChoice);
	h.run(12, [&] { return h.sender.starts == 2; });
	check(h.sender.starts == 2 && h.sender.config().combinedFirst && std::fabs(h.sender.config().speed - 0.5) < 1e-9,
	      "the check moves all axes together from the start, at the same speed");
	const double verifyStart = h.t;
	const bool verified = h.toPage(Page::VerifyResult, 80);
	check(verified && h.t - verifyStart > 28.0, "half speed: the check measures for twice as long (%.0f s)", h.t - verifyStart);
	check(contains(h.core->reportLine(), " slow=1 filter=1 "), "report line carries slow=1 filter=1");

	// filter switched off by the user; the driver's own strength is taken over when the filter is already on
	Harness off;
	toMotionPage(off);
	off.click(kExtra);
	off.click(kChoice);
	check(!off.view().choices[0].checked && !off.view().steppers[0].enabled && contains(off.allText(), "can judder"),
	      "filter off: strength stepper disabled, the page says what that means");
	off.click(kBack);
	off.externalMotion = true;
	off.click(kChoice);
	check(off.link.values["input_stabilizer.enabled"] == "0" && off.link.values.count("input_stabilizer.strength") == 0,
	      "filter off: starting the test switches it off in the driver");
	Harness own;
	own.link.stabilizerOn = true;
	own.link.stabilizerStrength = 0.3;
	toMotionPage(own);
	own.run(0.2, [] { return false; });
	check(contains(own.view().status.text, "on (30 %)"), "a filter the user already runs keeps its strength (30 %%)");
	WizardOptions preset;
	preset.filterChoice = 0;
	preset.startSlow = true;
	preset.targetDeg = 9.0;
	Harness p(preset);
	toMotionPage(p);
	p.run(0.2, [] { return false; });
	check(contains(p.view().status.text, "filter off") && contains(p.view().status.text, "6.0") && contains(p.view().status.text, "half speed"),
	      "--filter off --slow --target-deg 9: off, half speed, size clamped to 6 (\"%s\")", p.view().status.text.c_str());
}

void testDefaultFilterFitsTheRig() {
	// the default filter (50 %, about 42 ms) only stays when the rig's own reaction time can hide its delay
	auto solve = [](Harness& h) {
		h.externalMotion = true;
		toMotionPage(h);
		h.click(kChoice);
		return h.toPage(Page::Result, 80) && h.link.autocalState() == AutocalState::Solved;
	};
	Harness slowRig; // 40 ms + 25 ms: room for the whole delay
	check(solve(slowRig) && slowRig.link.stabilizerOn && std::fabs(slowRig.link.stabilizerStrength - 0.5) < 1e-9 &&
	      !contains(slowRig.allText(), "Vibration filter"),
	      "rig that reacts 65 ms late: the default filter stays on at 50 %% and nothing is said");
	RigConfig quick;
	quick.delay = 0.010;
	quick.tau = 0.005;
	Harness quickRig(WizardOptions{}, quick);
	check(solve(quickRig) && quickRig.link.stabilizerOn && std::fabs(quickRig.link.stabilizerStrength - 0.2) < 1e-9 &&
	      contains(quickRig.allText(), "Vibration filter set to 20 % instead of 50 %") && contains(quickRig.allText(), "reacts 15 ms"),
	      "rig that reacts 15 ms late: the default filter is weakened to 20 %% (delay 12 ms) and the result page says why");
	RigConfig instant;
	instant.delay = 0;
	instant.tau = 0;
	Harness instantRig(WizardOptions{}, instant);
	check(solve(instantRig) && !instantRig.link.stabilizerOn && instantRig.link.values["input_stabilizer.enabled"] == "0" &&
	      contains(instantRig.allText(), "Vibration filter switched off") && contains(instantRig.core->reportLine(), " filter=0 "),
	      "rig that reacts at once: the default filter is switched off, the result page says why, report has filter=0");
	// the user's own choice is never touched
	Harness chosen(WizardOptions{}, instant);
	toMotionPage(chosen);
	chosen.click(kExtra);
	chosen.click(kChoice + 20); // strength -
	chosen.click(kBack);
	chosen.externalMotion = true;
	chosen.click(kChoice);
	chosen.toPage(Page::Result, 80);
	check(chosen.link.stabilizerOn && std::fabs(chosen.link.stabilizerStrength - 0.45) < 1e-9 && !contains(chosen.allText(), "Vibration filter"),
	      "a strength the user set (45 %%) is kept even on a rig that reacts at once");
	WizardOptions forced;
	forced.filterChoice = 1;
	Harness cli(forced, instant);
	check(solve(cli) && cli.link.stabilizerOn, "--filter on is kept as well");
}

void testFailureReport() {
	Harness h;
	h.link.failNextSolve = static_cast<uint32_t>(SolveFailure::Inconsistent);
	h.link.failSolves = 1; // two rejected recordings, then a good one
	toMotionPage(h);
	h.click(kChoice + 1);
	h.click(kPrimary);
	const bool first = h.toPage(Page::Result, 120);
	check(first && h.view().title == "That did not work yet" && contains(h.allText(), "explained only 31 % of your headset's movement") &&
	      contains(h.allText(), "at least 50 % is needed"),
	      "rejected recording: the page says what was measured (\"%s\")", h.view().lines.empty() ? "" : h.view().lines[0].text.c_str());
	check(contains(h.allText(), "next try moves the rig at half speed") && contains(h.allText(), "takes longer"),
	      "headset did not follow the rig: the wizard announces that the next try runs at half speed");
	h.click(kPrimary); // record again
	h.run(8, [&] { return h.sender.starts == 2; });
	check(h.sender.starts == 2 && std::fabs(h.sender.config().speed - 0.5) < 1e-9, "... and the next try does run at half speed");
	const bool second = h.toPage(Page::Result, 200);
	check(second && contains(h.view().title, "(attempt 2)") && contains(h.allText(), "Attempt 1: the rig's movement explained only 31 %") &&
	      contains(h.allText(), "A controller fixed to the headrest") && !contains(h.allText(), "next try moves the rig at half speed"),
	      "second rejection: counted, the earlier attempt is listed with its reason, and the controller is suggested");
	h.click(kPrimary);
	const bool third = h.toPage(Page::Result, 200);
	check(third && h.link.autocalState() == AutocalState::Solved && h.core->summary().attempts == 3 && h.core->summary().failedAttempts == 2 &&
	      contains(h.core->reportLine(), " attempts=3 failedAttempts=2 slow=1 "),
	      "third try solves; the report line counts attempts=3 failedAttempts=2");

	// external motion: nothing to slow down, the advice is about the user's motion software
	Harness e;
	e.externalMotion = true;
	e.link.failNextSolve = static_cast<uint32_t>(SolveFailure::Inconsistent);
	toMotionPage(e);
	e.click(kChoice);
	e.toPage(Page::Result, 80);
	check(contains(e.allText(), "more slowly or with smaller moves in your motion software") && !contains(e.allText(), "half speed"),
	      "external motion: the advice is to slow the test down in the motion software");
	check(WizardCore::failureDetail(4, 0).empty() && WizardCore::failureDetail(1, 5).empty() &&
	      contains(WizardCore::failureDetail(4, (kAutocalRejectGain | kAutocalRejectCorDistance) << kSolveInfoRejectShift), "more than 3 m away"),
	      "failure detail: nothing without driver figures, every failed check named otherwise");

	// physical tracker: failed presses are counted and explained
	Harness ph;
	ph.link.trackerPresent = true;
	ph.run(1, [] { return false; });
	ph.click(kPrimary);
	ph.run(1, [] { return false; });
	ph.click(kChoice + 1); // the tracker (the first entry is the motion software)
	ph.toPage(Page::PhysicalRest);
	ph.link.trackerPresent = false;
	ph.click(kPrimary);
	ph.run(1.5, [] { return false; });
	const bool one = contains(ph.view().status.text, "Attempt 1 did not work: Calibration failed");
	ph.click(kPrimary);
	ph.run(1.5, [] { return false; });
	check(one && contains(ph.view().status.text, "Attempt 2 did not work") && ph.core->page() == Page::PhysicalRest,
	      "physical tracker: each failed calibration is counted with its reason (\"%s\")", ph.view().status.text.c_str());
}

// "Can your rig turn?": asked after the motion choice. No -> yaw is nowhere; yes -> a how-to page, then yaw is step 2.
void testYawQuestion() {
	std::printf("\n-- yaw question --\n");
	g_askYaw = true;
	auto toMotion = [](Harness& h) {
		h.run(1, [] { return false; });
		h.click(kPrimary);
		h.run(1, [] { return false; });
		h.click(kChoice); // Sim Racing Studio telemetry
		h.toPage(Page::Posture);
		h.click(kPrimary);
		if (h.core->page() == Page::Probe) h.click(kSecondary);
		return h.core->page() == Page::Motion;
	};
	{ // own motion software, no yaw axis
		Harness h;
		h.externalMotion = true;
		check(toMotion(h), "reached the motion page");
		h.click(kChoice);
		check(h.core->page() == Page::Yaw && contains(h.view().title, "Can your rig turn") && h.view().choices.size() == 2 && h.link.recordingStarts == 0,
		      "motion choice -> \"%s\", nothing started yet", h.view().title.c_str());
		h.click(kChoice);
		check(h.core->page() == Page::Recording, "No -> recording starts");
		h.run(8, [] { return false; });
		bool yawRow = false;
		for (const Bar& b : h.view().bars) yawRow = yawRow || b.label == "Yaw (turning)";
		check(!yawRow, "no yaw axis: no yaw row on the recording page");
		check(h.toPage(Page::Result, 60) && h.t < 45 && !contains(h.allText(), "Yaw was"), "no yaw axis: solved without waiting for yaw (t = %.0f s), no yaw line", h.t);
	}
	RigConfig yawRig;
	yawRig.yawDegPerDeg = 0.8;
	{ // own motion software, rig with a yaw axis: step 2
		Harness h(WizardOptions{}, yawRig);
		h.externalMotion = true;
		toMotion(h);
		h.click(kChoice);
		h.click(kChoice + 1);
		check(h.core->page() == Page::Yaw && contains(h.view().title, "step 2 of your test") && contains(h.allText(), "Step 2: turn the rig slowly left and right") && h.link.recordingStarts == 0,
		      "Yes -> how the yaw step works with your own motion software (\"%s\")", h.view().title.c_str());
		h.click(kBack);
		check(h.core->page() == Page::Yaw && contains(h.view().title, "Can your rig turn"), "Back returns to the question");
		h.click(kChoice + 1);
		h.click(kPrimary);
		check(h.core->page() == Page::Recording, "Continue -> recording starts");
		h.run(4, [] { return false; });
		check(h.view().bars.size() > 2 && h.view().bars[2].label == "Yaw (turning)" && h.view().bars[2].value == "not yet", "yaw row is there from the start: \"not yet\"");
		bool sawStep2 = false;
		const bool solved = h.run(120, [&] {
			if (h.core->page() == Page::Recording && contains(h.allText(), "Step 2 of 2: now run the yaw test")) sawStep2 = true;
			return h.core->page() == Page::Result;
		});
		check(solved && sawStep2 && contains(h.allText(), "Yaw was measured too"), "step 2 is announced, the yaw test is waited for and the result says so (t = %.0f s)", h.t);
	}
	{ // own motion software, the user says yes but never runs a yaw test
		Harness h;
		h.externalMotion = true;
		toMotion(h);
		h.click(kChoice);
		h.click(kChoice + 1);
		h.click(kPrimary);
		const double start = h.t;
		check(h.toPage(Page::Result, 150) && h.t - start > 60 && contains(h.allText(), "Yaw was not measured: the rig did not turn"),
		      "yaw promised but never run: waits a minute, then solves and says that yaw is missing (%.0f s)", h.t - start);
	}
	{ // the wizard moves the rig: profile advice first, then the safety page
		Harness h(WizardOptions{}, yawRig);
		toMotion(h);
		h.click(kChoice + 1);
		check(h.core->page() == Page::Yaw, "\"Move the rig for me\" -> the yaw question comes before the safety page");
		h.click(kChoice + 1);
		check(contains(h.view().title, "motion profile") && contains(h.allText(), "DiRT Rally 2.0") && contains(h.allText(), "Rear Traction loss to yaw") && contains(h.allText(), "Gentle \"Washout\" is fine") && h.sender.starts == 0,
		      "Yes -> what the motion profile needs for the yaw move; nothing moves yet");
		h.click(kPrimary);
		check(h.core->page() == Page::Safety, "Continue -> safety page");
		h.click(kPrimary);
		h.run(6, [&] { return h.sender.starts == 1; });
		check(h.sender.starts == 1 && h.sender.config().yaw, "the sender is told to try yaw");
	}
	{ // the wizard moves the rig, no yaw axis: the yaw move is not even tried
		Harness h;
		toMotion(h);
		h.click(kChoice + 1);
		h.click(kChoice);
		check(h.core->page() == Page::Safety, "No -> straight to the safety page");
		h.click(kPrimary);
		h.run(6, [&] { return h.sender.starts == 1; });
		check(h.sender.starts == 1 && !h.sender.config().yaw, "no yaw axis: the sender leaves the yaw move out");
	}
	g_askYaw = false;
}

// The wizard moves the rig, but the motion profile passes only one of roll / pitch on (seen on a tester's rig: SimHub
// turned the sideways moves into nothing). Said while it happens and on the result; the second time the advice is to
// use the motion software's own tests.
void testFullSizeMoves() {
	std::printf("\n-- the recording waits for full-size moves --\n");
	// The ramp-up is over, but the fresh recording first catches only the beginning of the roll moves (3 degrees
	// peak to peak, where the sender reaches 7). Solving then would give a roll gain that is mostly noise.
	auto solveTime = [](double fullSize) {
		WizardOptions o;
		o.senderFullSize = fullSize;
		Harness h(o);
		h.sender.smallRollUntil = 40.0;
		toMotionPage(h);
		h.click(kChoice + 1);
		h.click(kPrimary);
		const double started = h.t;
		double solvedAt = -1;
		h.run(200, [&] {
			if (solvedAt < 0 && h.link.autocalState() == AutocalState::Solved) solvedAt = h.t - started;
			return h.core->page() == Page::Result;
		});
		return solvedAt;
	};
	const double without = solveTime(0.0), with = solveTime(WizardOptions{}.senderFullSize);
	std::printf("       solved %.1f s after the start (%.1f s without the check); full-size roll from 40 s\n", with, without);
	check(without > 0 && without < 38.0, "(control) without the check the small first roll moves would have been solved");
	check(with > 41.0 && with < 50.0, "small first roll moves: the wizard waits for full-size ones, then solves well before the time limit");
}

void testMissingAxis() {
	std::printf("\n-- one axis does not answer --\n");
	RigConfig simHub;
	simHub.type = TrackerType::FlyPt;
	Harness h(WizardOptions{}, simHub);
	h.env.probeSource = [](TrackerType type) { return type == TrackerType::FlyPt; };
	h.env.motionRigPosePublisher = [] { return std::string("SimHub"); };
	WizardOptions o;
	o.askYaw = false;
	h.core = std::make_unique<WizardCore>(h.link, h.sender, o, h.env);
	h.sender.noRoll = true;
	toMotionPage(h);
	h.click(kChoice + 1);
	h.click(kPrimary);
	bool live = false;
	const bool first = h.run(150, [&] {
		if (h.core->page() == Page::Recording && contains(h.view().status.text, "does not answer the roll moves")) live = true;
		return h.core->page() == Page::Result;
	});
	check(first && live, "roll never answers: the recording page says so while it happens");
	check(h.link.autocalState() == AutocalState::Solved && contains(h.allText(), "Roll was not measured: the rig did not answer the roll moves") &&
	      contains(h.allText(), "turn sideways acceleration into roll") && !contains(h.allText(), "record a roll test") &&
	      !contains(h.allText(), "VR MC Monitor"),
	      "first result: roll is reported missing, with the motion profile as the thing to check");
	bool change = false;
	for (const Button& b : h.view().buttons) change = change || (b.id == kBack && b.label == "Change how the rig is moved");
	check(change, "... and the page offers \"Change how the rig is moved\"");
	h.click(kSecondary); // record again, nothing changed in the profile
	h.run(3, [] { return false; });
	const bool second = h.toPage(Page::Result, 150);
	check(second && contains(h.allText(), "Roll was not measured again") && contains(h.allText(), "I'll start the test in my motion software") &&
	      contains(h.allText(), "In SimHub: \"VR MC Monitor\", then \"Start roll test\" and \"Start pitch test\""),
	      "second result without roll: SimHub's own tests are recommended, with the buttons to press");
	h.click(kBack);
	check(h.core->page() == Page::Motion, "\"Change how the rig is moved\" leads to the motion choice");

	// both axes answer: none of this appears
	Harness ok;
	toMotionPage(ok);
	ok.click(kChoice + 1);
	ok.click(kPrimary);
	ok.toPage(Page::Result, 150);
	bool back = false;
	for (const Button& b : ok.view().buttons) back = back || b.id == kBack;
	check(ok.link.autocalState() == AutocalState::Solved && !contains(ok.allText(), "Roll was not measured") && !contains(ok.allText(), "Pitch was not measured") && !back,
	      "roll and pitch both answer: no missing-axis line, no extra button");
}

void testHeadMovement() {
	// a steady head: shown, no warning
	Harness h;
	toMotionPage(h);
	h.click(kChoice + 1);
	h.click(kPrimary);
	h.run(60, [&] {
		for (const Bar& b : h.view().bars)
			if (b.label == "Your own head movement") return true;
		return false;
	});
	bool steady = false;
	for (const Bar& b : h.view().bars)
		if (b.label == "Your own head movement") steady = contains(b.value, "1 mm - still") && b.done;
	check(steady && h.view().status.kind != Line::Warn, "recording with a running estimate: the head movement is shown (1 mm - still), no warning");

	// the head starts moving: a warning after 3 s, half speed after 8 s
	h.link.headMotionMm = 9.0;
	const int startsBefore = h.sender.starts, recordingsBefore = h.link.recordingStarts;
	const double movingFrom = h.t;
	const bool warned = h.run(6, [&] { return h.view().status.kind == Line::Warn && contains(h.view().status.text, "Hold your head still"); });
	check(warned && h.t - movingFrom >= 2.9 && contains(h.view().status.text, "9 mm"), "head moving 9 mm: \"Hold your head still\" after %.1f s", h.t - movingFrom);
	const bool notice = h.run(10, [&] { return contains(h.view().title, "Slowing the test moves down"); });
	check(notice && h.t - movingFrom >= 7.9 && h.sender.stops == 1 && h.link.autocalState() == AutocalState::Idle &&
	      contains(h.allText(), "slow the rig's test moves down to 50 %") && contains(h.allText(), "take longer") && h.view().handsFree,
	      "still moving after %.1f s: the rig is stopped and the page says the moves will be slowed to 50 %%", h.t - movingFrom);
	h.link.headMotionMm = 1.0;
	const double noticeAt = h.t;
	const bool again = h.run(20, [&] { return h.sender.starts == startsBefore + 1; });
	check(again && h.t - noticeAt >= 8.5 && std::fabs(h.sender.config().speed - 0.5) < 1e-9 && h.link.recordingStarts == recordingsBefore + 1,
	      "after the notice and a new countdown (%.1f s) the test starts again at half speed", h.t - noticeAt);
	const bool solved = h.toPage(Page::Result, 200);
	check(solved && h.link.autocalState() == AutocalState::Solved && h.core->summary().slow, "... and ends in a result");

	// external motion: the warning only (the wizard does not move the rig)
	Harness e;
	e.externalMotion = true;
	e.link.headMotionMm = 12.0;
	toMotionPage(e);
	e.click(kChoice);
	const bool externalWarned = e.run(40, [&] { return e.view().status.kind == Line::Warn && contains(e.view().status.text, "Hold your head still"); });
	const bool finished = e.toPage(Page::Result, 80);
	check(externalWarned && finished && e.sender.starts == 0, "external motion: warned, never slowed down, still finishes");

	// a controller does the measuring: the head is free, no indicator
	Harness c;
	c.externalMotion = true;
	c.link.controllerPresent = true;
	c.link.headMotionMm = 12.0;
	c.run(1, [] { return false; });
	c.click(kPrimary);
	c.run(1, [] { return false; });
	c.click(kChoice);
	c.toPage(Page::Posture);
	c.click(kPrimary);
	c.run(0.2, [] { return false; });
	c.click(kChoice);
	c.run(2.5, [] { return false; });
	c.click(kPrimary);
	c.click(kChoice);
	bool indicator = false;
	c.run(25, [&] {
		for (const Bar& b : c.view().bars) indicator = indicator || b.label == "Your own head movement";
		return c.core->page() != Page::Recording;
	});
	check(!indicator, "controller on the rig: no head-movement indicator");
}

// ------------------------------------------------------------------ MotionSender (real time, real UDP)

struct SenderRun {
	const char* name;
	uint16_t port;
	bool listen;        // a simulated rig answers on the port
	bool feedRig;       // the "wizard" feeds the rig pose back
	SenderProtocol protocol;
	RigConfig rig;
	double seconds;
	// results
	SenderSnapshot mid, end;
	double maxRoll = 0, maxPitch = 0, lateRoll = 0, latePitch = 0, restRoll = 0, restPitch = 0, stopTook = 0, failedAt = -1, settledAt = -1;
	// optional: every packet as received (smoothness / rate analysis), and a profile that turns hot mid-run
	bool capture = false;
	double hotAfter = -1;
	struct Packet {
		double arrival, time, latG, longG, roll, pitch;
	};
	std::vector<Packet> packets_;
	uint64_t packets = 0;
	double speed = 1.0;  // SenderConfig::speed
	double maxYaw = 0;
	// largest |d(body roll)/dt| in the captured packets, degrees per second
	double rollRate() const {
		double rate = 0;
		for (size_t i = 1; i < packets_.size(); ++i) {
			const double dt = packets_[i].time - packets_[i - 1].time;
			if (dt > 1e-4) rate = std::fmax(rate, std::fabs(packets_[i].roll - packets_[i - 1].roll) / dt);
		}
		return rate;
	}
};

void runSender(SenderRun& r) {
	RigSim rig(r.rig);
	UdpTelemetryListener listener;
	if (r.listen && !listener.start(r.port, [&rig, &r](const MotionCommand& c) {
		    rig.command(c);
		    if (r.capture) r.packets_.push_back({qpc(), c.time, c.lateralG, c.longitudinalG, c.rollDeg, c.pitchDeg});
	    })) {
		r.failedAt = -2; // port taken
		return;
	}
	MotionSender sender;
	SenderConfig config;
	config.protocol = r.protocol;
	config.port = r.port;
	config.targetDeg = 4.0;
	config.speed = r.speed;
	std::string error;
	if (!sender.start(config, &error)) {
		r.failedAt = -3;
		return;
	}
	const double t0 = qpc();
	for (;;) {
		Sleep(20);
		const double t = qpc() - t0;
		rig.step(qpc());
		if (r.hotAfter > 0 && t > r.hotAfter) rig.setProfile(45.0, 45.0); // the rig suddenly answers 4.5 times as strongly
		const SimDof telemetry = rig.telemetry();
		if (r.feedRig) sender.feed(telemetry.data(), t);
		r.maxRoll = std::fmax(r.maxRoll, std::fabs(telemetry[4]));
		r.maxPitch = std::fmax(r.maxPitch, std::fabs(telemetry[5]));
		r.maxYaw = std::fmax(r.maxYaw, std::fabs(telemetry[3]));
		if (t > r.seconds - 8.0) {
			r.lateRoll = std::fmax(r.lateRoll, std::fabs(telemetry[4]));
			r.latePitch = std::fmax(r.latePitch, std::fabs(telemetry[5]));
		}
		const SenderSnapshot s = sender.snapshot();
		if (s.settled && r.settledAt < 0) r.settledAt = t;
		if (s.state == SenderState::Failed || !sender.busy()) {
			r.failedAt = t;
			break;
		}
		if (t >= r.seconds) break;
	}
	r.mid = sender.snapshot();
	const double stopStart = qpc();
	sender.requestStop();
	while (sender.busy() && qpc() - stopStart < 6.0) {
		Sleep(20);
		rig.step(qpc());
		if (r.feedRig) sender.feed(rig.telemetry().data(), qpc() - t0);
	}
	r.stopTook = qpc() - stopStart;
	const double restEnd = qpc() + 1.0;
	while (qpc() < restEnd) {
		Sleep(20);
		rig.step(qpc());
	}
	r.restRoll = std::fabs(rig.telemetry()[4]);
	r.restPitch = std::fabs(rig.telemetry()[5]);
	r.end = sender.snapshot();
	r.packets = listener.packets();
	listener.stop(); // before the captured packets are read
}

void testMotionSender() {
	SenderRun dirt{"DiRT, roll inverted in the profile", 47821, true, true, SenderProtocol::Dirt, RigConfig{}, 40.0};
	dirt.rig.invertRoll = true;
	SenderRun srs{"SRS API", 47822, true, true, SenderProtocol::Srs, RigConfig{}, 40.0};
	SenderRun deaf{"nobody listening", 47823, false, true, SenderProtocol::Dirt, RigConfig{}, 40.0};
	SenderRun unfed{"no feedback from the driver", 47824, true, false, SenderProtocol::Dirt, RigConfig{}, 40.0};
	SenderRun hot{"very strong profile (40 deg/g)", 47825, true, true, SenderProtocol::Dirt, RigConfig{}, 40.0};
	hot.rig.rollDegPerG = 40.0;
	hot.rig.pitchDegPerG = 40.0;
	SenderRun jolt{"profile turns 4.5x stronger at 30 s", 47826, true, true, SenderProtocol::Dirt, RigConfig{}, 40.0};
	jolt.capture = true;
	jolt.hotAfter = 30.0;
	SenderRun yawRig{"rig with a yaw axis", 47827, true, true, SenderProtocol::Dirt, RigConfig{}, 44.0};
	yawRig.rig.yawDegPerDeg = 0.8;
	SenderRun slow{"half speed", 47828, true, true, SenderProtocol::Dirt, RigConfig{}, 44.0};
	slow.speed = 0.5;
	slow.capture = true;
	dirt.capture = true;
	std::printf("       running 8 closed-loop sender scenarios in real time (~50 s)...\n");
	std::thread a([&] { runSender(dirt); }), b([&] { runSender(srs); }), c([&] { runSender(deaf); }), d([&] { runSender(unfed); }),
		e([&] { runSender(hot); }), f([&] { runSender(jolt); }), g([&] { runSender(yawRig); }), s2([&] { runSender(slow); });
	g.join();
	s2.join();
	f.join();
	a.join();
	b.join();
	c.join();
	d.join();
	e.join();

	for (SenderRun* r : {&dirt, &srs, &hot}) {
		std::printf("       %s: response roll %.2f deg, pitch %.2f deg; scale %.2f / %.2f; rig peak roll %.2f, pitch %.2f deg (last 8 s: %.2f / %.2f); "
		            "inverted %d / %d; DOF %d / %d; %llu packets; stop took %.2f s; rest %.3f / %.3f deg\n",
		            r->name, r->mid.responseDeg[0], r->mid.responseDeg[1], r->mid.scale[0], r->mid.scale[1], r->maxRoll, r->maxPitch, r->lateRoll,
		            r->latePitch, r->mid.inverted[0], r->mid.inverted[1], r->mid.respondingDof[0], r->mid.respondingDof[1],
		            static_cast<unsigned long long>(r->packets), r->stopTook, r->restRoll, r->restPitch);
		check(r->failedAt < 0 && r->mid.state == SenderState::Running && r->mid.responding[0] && r->mid.responding[1],
		      "%s: sender keeps running and both channels respond", r->name);
		check(r->settledAt > 5.0 && r->settledAt < 30.0 && r->mid.settled, "%s: reports the end of its amplitude ramp-up (settled after %.1f s)", r->name, r->settledAt);
		check(r->lateRoll > 3.0 && r->lateRoll < 5.2 && r->latePitch > 3.0 && r->latePitch < 5.2,
		      "%s: rig amplitude settles near the 4 deg target (roll %.2f, pitch %.2f deg in the last 8 s)", r->name, r->lateRoll, r->latePitch);
		check(r->maxRoll < 6.5 && r->maxPitch < 6.5, "%s: never far beyond the target (peak roll %.2f, pitch %.2f deg)", r->name, r->maxRoll, r->maxPitch);
		check(r->mid.respondingDof[0] == 4 && r->mid.respondingDof[1] == 5, "%s: lateral channel answers on roll, longitudinal on pitch", r->name);
		check(r->end.state == SenderState::Stopped && r->stopTook > 1.0 && r->stopTook < 2.6 && r->restRoll < 0.1 && r->restPitch < 0.1,
		      "%s: stop ramps down in %.2f s and the rig is back at neutral (%.3f / %.3f deg)", r->name, r->stopTook, r->restRoll, r->restPitch);
		check(r->packets > 300 * 40, "%s: packets arrive at ~333 Hz (%llu in ~42 s)", r->name, static_cast<unsigned long long>(r->packets));
	}
	check(dirt.mid.inverted[0] && !dirt.mid.inverted[1], "inverted profile axis is detected and tolerated (roll inverted, pitch not)");
	// yaw: tried once after roll and pitch; a rig without the axis is left alone, a rig with it gets it moved
	check(dirt.mid.yawTried && !dirt.mid.yawAxis && !dirt.mid.responding[2] && dirt.mid.scale[2] < 0.2 && dirt.maxYaw < 0.01,
	      "rig without a yaw axis: the yaw channel is tried and given up (command scale back to %.2f, rig yaw %.3f deg)", dirt.mid.scale[2], dirt.maxYaw);
	std::printf("       %s: yaw response %.2f deg, scale %.2f, rig peak yaw %.2f / roll %.2f / pitch %.2f deg, DOF %d\n", yawRig.name,
	            yawRig.mid.responseDeg[2], yawRig.mid.scale[2], yawRig.maxYaw, yawRig.maxRoll, yawRig.maxPitch, yawRig.mid.respondingDof[2]);
	check(yawRig.failedAt < 0 && yawRig.mid.yawTried && yawRig.mid.yawAxis && yawRig.mid.respondingDof[2] == 3 && yawRig.mid.responding[0] &&
	      yawRig.mid.responding[1],
	      "%s: the yaw channel answers on yaw, roll and pitch keep answering", yawRig.name);
	check(yawRig.maxYaw > 3.0 && yawRig.maxYaw < 6.5 && yawRig.maxRoll < 6.5 && yawRig.maxPitch < 6.5 && yawRig.restRoll < 0.1 &&
	      yawRig.end.state == SenderState::Stopped,
	      "%s: yaw reaches the 4 deg target without overshooting (peak %.2f deg) and the rig ends at neutral", yawRig.name, yawRig.maxYaw);
	// half speed: same angles, half the rate
	std::printf("       %s: rig peak roll %.2f, pitch %.2f deg; body roll rate at most %.2f deg/s (normal speed: %.2f deg/s)\n", slow.name, slow.maxRoll,
	            slow.maxPitch, slow.rollRate(), dirt.rollRate());
	check(slow.failedAt < 0 && slow.mid.responding[0] && slow.mid.responding[1] && slow.maxRoll > 3.0 && slow.maxRoll < 6.5 && slow.maxPitch > 3.0 &&
	      slow.maxPitch < 6.5,
	      "%s: both channels respond and reach the same angles (roll %.2f, pitch %.2f deg)", slow.name, slow.maxRoll, slow.maxPitch);
	check(slow.rollRate() < 0.65 * dirt.rollRate() && slow.rollRate() > 0.3 * dirt.rollRate(),
	      "%s: the moves are about half as fast (%.2f vs %.2f deg/s)", slow.name, slow.rollRate(), dirt.rollRate());
	check(!srs.mid.inverted[0] && !srs.mid.inverted[1], "SRS: no inversion reported");
	check(hot.mid.scale[0] < 0.3 && hot.mid.scale[1] < 0.3, "strong profile: command stays small (scale %.2f / %.2f of the cap)", hot.mid.scale[0], hot.mid.scale[1]);

	// ---- smoothness and rate, from every packet of a run with an overshoot event and the stop
	{
		const std::vector<SenderRun::Packet>& p = jolt.packets_;
		double sum = 0, sum2 = 0, maxGap = 0, d1Max = 0, d2Max = 0, angleD1Max = 0, angleD2Max = 0, peakBefore = 0, peakAfter = 0;
		std::vector<double> gaps;
		double prevD[4]{};
		bool havePrev = false;
		for (size_t i = 1; i < p.size(); ++i) {
			const double gap = p[i].arrival - p[i - 1].arrival;
			gaps.push_back(gap);
			sum += gap;
			sum2 += gap * gap;
			maxGap = std::fmax(maxGap, gap);
			const double dt = p[i].time - p[i - 1].time; // the packet's own clock
			if (!(dt > 1e-4)) continue;
			const double slope[4] = {(p[i].latG - p[i - 1].latG) / dt, (p[i].longG - p[i - 1].longG) / dt, (p[i].roll - p[i - 1].roll) / dt,
			                     (p[i].pitch - p[i - 1].pitch) / dt};
			d1Max = std::fmax(d1Max, std::fmax(std::fabs(slope[0]), std::fabs(slope[1])));
			angleD1Max = std::fmax(angleD1Max, std::fmax(std::fabs(slope[2]), std::fabs(slope[3])));
			if (havePrev) {
				d2Max = std::fmax(d2Max, std::fmax(std::fabs(slope[0] - prevD[0]), std::fabs(slope[1] - prevD[1])) / dt);
				angleD2Max = std::fmax(angleD2Max, std::fmax(std::fabs(slope[2] - prevD[2]), std::fabs(slope[3] - prevD[3])) / dt);
			}
			for (int k = 0; k < 4; ++k) prevD[k] = slope[k];
			havePrev = true;
			const double sinceStart = p[i].arrival - p.front().arrival;
			if (sinceStart < 30.0) peakBefore = std::fmax(peakBefore, std::fabs(p[i].latG));
			else if (sinceStart > 35.0) peakAfter = std::fmax(peakAfter, std::fabs(p[i].latG));
		}
		const double n = static_cast<double>(gaps.size());
		const double mean = n ? sum / n : 0, sd = n ? std::sqrt(std::fmax(0.0, sum2 / n - mean * mean)) : 0;
		std::sort(gaps.begin(), gaps.end());
		const double p99 = gaps.empty() ? 0 : gaps[static_cast<size_t>(0.99 * (gaps.size() - 1))];
		const double shortest = gaps.empty() ? 0 : gaps.front();
		std::printf("       sender timing at 333 Hz on loopback (%zu packets, 7 other sender threads running): interval mean %.3f ms, std dev %.3f ms, "
		            "99th percentile %.3f ms, shortest %.3f ms, longest %.3f ms\n",
		            p.size(), mean * 1e3, sd * 1e3, p99 * 1e3, shortest * 1e3, maxGap * 1e3);
		std::printf("       commanded signal over the whole run incl. overshoot back-off and stop: |dg/dt| <= %.3f g/s, |d2g/dt2| <= %.2f g/s2, "
		            "|d angle/dt| <= %.2f deg/s, |d2 angle/dt2| <= %.1f deg/s2; rig peak %.1f deg, command peak %.3f g before the jolt, %.3f g after\n",
		            d1Max, d2Max, angleD1Max, angleD2Max, jolt.maxRoll, peakBefore, peakAfter);
		check(p.size() > 12000 && mean > 0.0029 && mean < 0.0031, "333 Hz: mean packet interval %.3f ms (3.003 nominal)", mean * 1e3);
		check(sd < 0.0008 && p99 < 0.006, "333 Hz: jitter std dev %.3f ms, 99 %% of intervals below %.2f ms", sd * 1e3, p99 * 1e3);
		check(shortest > 0.0008, "no catch-up bursts: shortest interval %.3f ms", shortest * 1e3);
		// A clean 0.5 g sine at the fastest programme period (3 s) has 1.05 g/s and 2.2 g/s^2; a step of only 0.01 g
		// in one 3 ms tick would be 3.3 g/s and 1100 g/s^2.
		check(d1Max < 2.0 && d2Max < 25.0, "command has no steps: first derivative %.3f g/s (< 2), second %.2f g/s^2 (< 25)", d1Max, d2Max);
		check(angleD1Max < 32.0 && angleD2Max < 400.0, "body angles have no steps: %.2f deg/s (< 32), %.1f deg/s^2 (< 400)", angleD1Max, angleD2Max);
		// (2 * target + 1.5 = 9.5 degrees is where the sender backs off at once; roll and pitch both move at that moment)
		check(peakAfter < 0.5 * peakBefore && std::fmax(jolt.maxRoll, jolt.maxPitch) > 9.5 && jolt.end.state == SenderState::Stopped && jolt.restRoll < 0.1,
		      "overshoot path was exercised: rig reached %.1f deg, command backed off from %.3f g to %.3f g, then stopped at neutral", std::fmax(jolt.maxRoll, jolt.maxPitch),
		      peakBefore, peakAfter);
	}

	check(deaf.failedAt > 8.0 && deaf.failedAt < 18.0 && deaf.end.state == SenderState::Failed && deaf.end.message.find("DiRT Rally 2.0") != std::string::npos &&
	      deaf.end.message.find("47823") != std::string::npos,
	      "no response: stops by itself after %.1f s with a clear message: \"%s\"", deaf.failedAt, deaf.end.message.c_str());
	check(deaf.mid.scale[0] <= MotionSender::kBlindScale + 1e-9 && deaf.mid.scale[1] <= MotionSender::kBlindScale + 1e-9,
	      "no response: command never exceeded the blind cap (scale %.2f / %.2f)", deaf.mid.scale[0], deaf.mid.scale[1]);
	check(unfed.failedAt > 1.0 && unfed.failedAt < 5.0 && unfed.end.state == SenderState::Failed && unfed.end.message.find("Lost contact") != std::string::npos &&
	      unfed.restRoll < 0.1 && unfed.maxRoll < 1.0,
	      "no feedback (driver gone): ramps down after %.1f s (rig peak %.2f deg, rest %.3f deg)", unfed.failedAt, unfed.maxRoll, unfed.restRoll);
}

} // namespace

int main() {
	setvbuf(stdout, nullptr, _IONBF, 0);
	testPackets();
	testPacketConsistency();
	testTexts();
	testFirstRunCompleted();
	testWelcomeChecks();
	testSkipSetup();
	testAutoExternal();
	testManualSenderFlow();
	testCountdownCancel();
	testFilterPage();
	testMarkerDevice();
	testSenderFailure();
	testTestOptions();
	testDefaultFilterFitsTheRig();
	testFailureReport();
	testHeadMovement();
	testYawQuestion();
	testFullSizeMoves();
	testMissingAxis();
	testNoMovementHint();
	testPhysicalPath();
	testCloseWhileMoving();
	testPivotWording();
	testProbePage();
	testDashboardHome();
	testMarkerMath();
	testMotionSender();
	std::printf("\n%d assertion(s) passed, %d failed\n", g_passes, g_failures);
	return g_failures ? 1 : 0;
}
