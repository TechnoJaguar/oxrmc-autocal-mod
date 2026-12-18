// Assert-based tests for the automatic COR calibration solver (no external framework).
// Synthetic recordings are generated from the exact model in autocal.h with a known ground truth.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <vector>
#include "../autocal.h"
#include "../compensator.h"
#include "../virtual_tracker.h"

using namespace ovrmc;

namespace {

int g_checks = 0, g_failures = 0;
const char* g_test = "";

void fail(const char* file, int line, const char* expr) {
	++g_failures;
	std::printf("  FAIL [%s] %s:%d: %s\n", g_test, file, line, expr);
}
#define CHECK(cond) do { ++g_checks; if (!(cond)) fail(__FILE__, __LINE__, #cond); } while (0)
#define CHECK_NEAR(a, b, tol) do { ++g_checks; const double a_ = (a), b_ = (b), t_ = (tol); \
	if (!(std::fabs(a_ - b_) <= t_)) { fail(__FILE__, __LINE__, #a " ~= " #b); \
		std::printf("       got %.12g, expected %.12g (tol %g)\n", a_, b_, t_); } } while (0)
#define CHECK_LT(a, b) do { ++g_checks; const double a_ = (a), b_ = (b); \
	if (!(a_ < b_)) { fail(__FILE__, __LINE__, #a " < " #b); \
		std::printf("       got %.12g, limit %.12g\n", a_, b_); } } while (0)

struct TestScope {
	explicit TestScope(const char* name) { g_test = name; std::printf("[test] %s\n", name); }
};
#define TEST(name) TestScope scope_(name)

// ---- deterministic PRNG ----
struct Rng {
	uint64_t s;
	explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
	uint64_t next() {
		uint64_t z = (s += 0x9E3779B97F4A7C15ull);
		z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
		z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
		return z ^ (z >> 31);
	}
	double uniform() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
	double gauss() {
		const double u1 = std::max(uniform(), 1e-300), u2 = uniform();
		return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * kPi * u2);
	}
	Vec3 gauss3() { const double a = gauss(), b = gauss(), c = gauss(); return {a, b, c}; }
};

Quat rotY(double a) { return fromAxisAngle({0, 1, 0}, a); }
double angleBetween(const Quat& a, const Quat& b) { return length(logRot(a * conj(b))); }
double wrapDeg(double a) {
	a = std::fmod(a, 360.0);
	if (a <= -180.0) a += 360.0;
	else if (a > 180.0) a -= 360.0;
	return a;
}
double yawDeg(const Quat& q) {
	const Quat y = yawOnly(q);
	return wrapDeg(2.0 * std::atan2(y.y, y.w) * kRadToDeg);
}
const char* typeName(TrackerType t) {
	switch (t) {
	case TrackerType::Yaw: return "Yaw";
	case TrackerType::Srs: return "Srs";
	case TrackerType::FlyPt: return "FlyPt";
	case TrackerType::RotoVr: return "RotoVr";
	default: return "?";
	}
}
const char* failureName(AutocalFailure f) {
	switch (f) {
	case AutocalFailure::None: return "None";
	case AutocalFailure::TooFewSamples: return "TooFewSamples";
	case AutocalFailure::NoRigMotion: return "NoRigMotion";
	case AutocalFailure::NoHeadsetMotion: return "NoHeadsetMotion";
	case AutocalFailure::Inconsistent: return "Inconsistent";
	}
	return "?";
}
const TrackerType kTypes[] = {TrackerType::Yaw, TrackerType::Srs, TrackerType::FlyPt, TrackerType::RotoVr};

// The Compensator's neutral-case COR mapping, replicated (only used where the real Compensator is not).
Pose corFromOffsets(const Pose& hmd, double fwdCm, double downCm, double rightCm, double yawDegrees) {
	const Quat yh = yawOnly(hmd.q);
	return {hmd.p + rotate(yh, {rightCm / 100.0, -downCm / 100.0, -fwdCm / 100.0}), normalize(yh * rotY(yawDegrees * kDegToRad))};
}

// ---- excitation patterns (telemetry as commanded by the motion software) ----
double chirp(double t, double f0, double f1, double T, double phase) {
	return std::sin(2.0 * kPi * (f0 * t + 0.5 * (f1 - f0) * t * t / T) + phase);
}
double smooth(double u) { u = std::clamp(u, 0.0, 1.0); return u * u * (3.0 - 2.0 * u); }
// SimHub-style test of one axis, 8 s: to +1, hold 2 s, back, to -1, hold 2 s, back.
double stepProfile(double tau) {
	const double ramp = 0.6;
	if (tau < 0.3) return 0;
	if (tau < 0.3 + ramp) return smooth((tau - 0.3) / ramp);
	if (tau < 2.9) return 1;
	if (tau < 2.9 + ramp) return 1 - smooth((tau - 2.9) / ramp);
	if (tau < 4.3) return 0;
	if (tau < 4.3 + ramp) return -smooth((tau - 4.3) / ramp);
	if (tau < 6.9) return -1;
	if (tau < 6.9 + ramp) return -1 + smooth((tau - 6.9) / ramp);
	return 0;
}

struct Excite {
	bool pitch = false, roll = false, yaw = false, trans = false;
	bool steps = false;
	double amp = 4.0;      // degrees
	double yawAmp = 10.0;  // degrees
	double transAmp = 10;  // mm
	Dof bias{};
	double T = 40;
	double f0 = 0.3, f1 = 0.5;
};

Dof command(const Excite& e, double t) {
	Dof d = e.bias;
	if (e.steps) {
		const double ph = std::fmod(std::max(t, 0.0), 16.0);
		const double a = ph < 8 ? stepProfile(ph) : 0.0, b = ph >= 8 ? stepProfile(ph - 8) : 0.0;
		if (e.pitch) d[kPitch] += e.amp * a;
		if (e.roll) d[kRoll] += e.amp * b;
		if (e.yaw) d[kYaw] += e.yawAmp * (e.pitch || e.roll ? 0.0 : a + b);
	} else {
		if (e.pitch) d[kPitch] += e.amp * chirp(t, e.f0, e.f1, e.T, 0.7);
		if (e.roll) d[kRoll] += e.amp * chirp(t, e.f1, e.f0, e.T, 2.1);
		if (e.yaw) d[kYaw] += e.yawAmp * chirp(t, 0.5 * (e.f0 + e.f1), e.f0, e.T, 0.3);
	}
	if (e.trans) {
		d[kSway] += e.transAmp * std::sin(2.0 * kPi * 0.7 * t + 0.4);
		d[kSurge] += e.transAmp * std::sin(2.0 * kPi * 0.55 * t + 1.3);
		d[kHeave] += e.transAmp * std::sin(2.0 * kPi * 0.85 * t + 2.2);
	}
	return d;
}

// Default excitation for a tracker type: pitch + roll, or yaw only for RotoVr.
Excite defaultExcite(TrackerType type) {
	Excite e;
	if (type == TrackerType::RotoVr) e.yaw = true;
	else e.pitch = e.roll = true;
	return e;
}

// ---- scenario / generator ----
struct Scenario {
	TrackerType type = TrackerType::FlyPt;
	double duration = 40, rate = 200;
	double constantPitch = 0;
	// ground truth
	Pose hmdNeutral, cor;
	Dof gain{1, 1, 1, 1, 1, 1};
	double latency = 0;
	// what the motion software commands; `published` (optional) is what it reports as telemetry
	// for a commanded pose (default: the command itself)
	std::function<Dof(double)> cmd;
	std::function<Dof(const Dof&)> published;
	// nuisances
	double telemetryHz = 0;      // 0: telemetry exact at every sample
	double timeJitter = 0;       // s, uniform +-
	double wobblePos = 0;        // m, RMS of the wobble vector's length
	double wobbleRot = 0;        // rad, RMS of the wobble rotation angle
	double wobbleFc = 0.4;       // Hz, one-pole low-pass
	double jitterPos = 0;        // m per axis, white
	double jitterRot = 0;        // rad per axis, white
	double shiftTime = -1;       // posture shift (step in the mount) at this time
	Vec3 shift;
	uint64_t seed = 1;
};

// Headset 1.2 m up, looking 4 degrees right of the rig heading (37 deg) and slightly down;
// COR 0.45 m below, 0.25 m behind, 0.05 m right of the headset.
Scenario baseScenario(TrackerType type) {
	Scenario sc;
	sc.type = type;
	const double headingDeg = 37.0, hmdYawDeg = 33.0;
	sc.hmdNeutral.p = {0.3, 1.2, -0.2};
	sc.hmdNeutral.q = fromEuler({-8.0 * kDegToRad, hmdYawDeg * kDegToRad, 2.0 * kDegToRad});
	sc.cor = corFromOffsets(sc.hmdNeutral, -25.0, 45.0, 5.0, headingDeg - hmdYawDeg);
	const Excite e = defaultExcite(type);
	sc.cmd = [e](double t) { return command(e, t); };
	return sc;
}

void addRealism(Scenario& sc, uint64_t seed) {
	sc.telemetryHz = 60;
	sc.timeJitter = 0.001;
	sc.wobblePos = 0.002;
	sc.wobbleRot = 0.3 * kDegToRad;
	sc.jitterPos = 0.0002;
	sc.jitterRot = 0.01 * kDegToRad;
	sc.seed = seed;
}

std::vector<AutocalSample> generate(const Scenario& sc) {
	Rng rng(sc.seed);
	const Pose rig0 = VirtualTracker::rigPose(sc.type, Dof{}, sc.constantPitch);
	const Pose mount0 = compose(inverse(rig0), compose(inverse(sc.cor), sc.hmdNeutral));
	const double dt = 1.0 / sc.rate;
	const int n = static_cast<int>(sc.duration * sc.rate);
	const double alpha = 1.0 - std::exp(-2.0 * kPi * sc.wobbleFc * dt);
	const double drive = std::sqrt((2.0 - alpha) / alpha); // unit stationary variance
	Vec3 wp = rng.gauss3(), wr = rng.gauss3();
	const double phase = rng.uniform() / 60.0;
	std::vector<AutocalSample> out;
	out.reserve(static_cast<size_t>(n));
	for (int k = 0; k < n; ++k) {
		const double t = k * dt + (sc.timeJitter > 0 ? (rng.uniform() * 2 - 1) * sc.timeJitter : 0.0);
		wp = wp + (rng.gauss3() * drive - wp) * alpha;
		wr = wr + (rng.gauss3() * drive - wr) * alpha;

		AutocalSample s;
		s.time = 100.0 + t;
		double tTel = t;
		if (sc.telemetryHz > 0) tTel = std::floor((t - phase) * sc.telemetryHz) / sc.telemetryHz + phase;
		s.rig = sc.cmd(tTel);
		if (sc.published) s.rig = sc.published(s.rig);

		Dof actual = sc.cmd(t - sc.latency);
		for (int j = 0; j < kDofCount; ++j) actual[j] *= sc.gain[j];
		Pose mount = mount0;
		if (sc.shiftTime >= 0 && t >= sc.shiftTime) mount.p += sc.shift;
		const Pose wobble{wp * (sc.wobblePos / std::sqrt(3.0)), expRot(wr * (sc.wobbleRot / std::sqrt(3.0)))};
		Pose hmd = compose(sc.cor, compose(VirtualTracker::rigPose(sc.type, actual, sc.constantPitch), compose(mount, wobble)));
		hmd.p += rng.gauss3() * sc.jitterPos;
		hmd.q = normalize(expRot(rng.gauss3() * sc.jitterRot) * hmd.q);
		s.hmd = hmd;
		out.push_back(s);
	}
	return out;
}

TrackerSettings trackerSettings(const Scenario& sc) {
	TrackerSettings ts;
	ts.type = sc.type;
	ts.constantPitch = sc.constantPitch;
	// deliberately not the truth: a plausible default the user might have configured
	ts.offsetForward = -20;
	ts.offsetDown = 40;
	ts.offsetRight = 3;
	ts.offsetYaw = 0;
	return ts;
}

AutocalResult run(const Scenario& sc, Autocal* keep = nullptr) {
	Autocal local;
	Autocal& ac = keep ? *keep : local;
	ac.reset(trackerSettings(sc));
	for (const AutocalSample& s : generate(sc)) ac.add(s);
	return ac.solve();
}

struct Errs {
	double cor = 0;       // m (RotoVr: horizontal only, the height is not observable)
	double heading = 0;   // degrees (0 for RotoVr: not observable)
	double gain = 0;      // max relative error over solved DOFs
	double latency = 0;   // s
	double ratio = 0;     // rmsAfter / rmsBefore
	double rmsAfter = 0;
};

Errs errorsOf(const Scenario& sc, const AutocalResult& r) {
	Errs e;
	Vec3 d = r.cor.p - sc.cor.p;
	if (sc.type == TrackerType::RotoVr) d.y = 0;
	else e.heading = std::fabs(wrapDeg(yawDeg(r.cor.q) - yawDeg(sc.cor.q)));
	e.cor = length(d);
	for (int j = 0; j < kDofCount; ++j)
		if (r.solved[j]) e.gain = std::max(e.gain, std::fabs(r.gain[j] - sc.gain[j]) / std::fabs(sc.gain[j]));
	e.latency = std::fabs(r.latency - sc.latency);
	e.ratio = r.rmsBefore > 0 ? r.rmsAfter / r.rmsBefore : 1.0;
	e.rmsAfter = r.rmsAfter;
	return e;
}

struct Stat {
	Errs worst, sum;
	int n = 0, failed = 0;
	void add(const Errs& e) {
		auto acc = [](double& w, double& s, double v) { w = std::max(w, v); s += v; };
		acc(worst.cor, sum.cor, e.cor);
		acc(worst.heading, sum.heading, e.heading);
		acc(worst.gain, sum.gain, e.gain);
		acc(worst.latency, sum.latency, e.latency);
		acc(worst.ratio, sum.ratio, e.ratio);
		acc(worst.rmsAfter, sum.rmsAfter, e.rmsAfter);
		++n;
	}
};

void printHeader() {
	std::printf("  %-22s %-7s %5s | %-15s | %-13s | %-13s | %-13s | %-15s | %-13s\n", "case", "type", "runs",
	            "COR mm wrst/avg", "head deg", "gain %", "latency ms", "after/before", "rmsAfter mm");
}
void printRow(const char* name, TrackerType type, const Stat& st) {
	const double k = st.n ? 1.0 / st.n : 0.0;
	std::printf("  %-22s %-7s %5d | %6.2f / %6.2f | %5.2f / %5.2f | %5.2f / %5.2f | %5.2f / %5.2f | %6.4f / %6.4f | %5.2f / %5.2f%s\n",
	            name, typeName(type), st.n,
	            st.worst.cor * 1e3, st.sum.cor * k * 1e3, st.worst.heading, st.sum.heading * k,
	            st.worst.gain * 100, st.sum.gain * k * 100, st.worst.latency * 1e3, st.sum.latency * k * 1e3,
	            st.worst.ratio, st.sum.ratio * k, st.worst.rmsAfter * 1e3, st.sum.rmsAfter * k * 1e3,
	            st.failed ? "  (FAILED SOLVES)" : "");
}

// Realistic scenario of test b: inverted/scaled gains, latency, rig never exactly at neutral.
Scenario realisticScenario(TrackerType type, uint64_t seed, bool steps, double latency) {
	Scenario sc = baseScenario(type);
	addRealism(sc, seed);
	Excite e = defaultExcite(type);
	e.steps = steps;
	e.bias[kPitch] = type == TrackerType::RotoVr ? 0.0 : 1.2;
	e.bias[kRoll] = type == TrackerType::RotoVr ? 0.0 : -0.8;
	e.bias[kYaw] = type == TrackerType::RotoVr ? 3.0 : 0.0;
	sc.cmd = [e](double t) { return command(e, t); };
	sc.gain[kPitch] = -0.8;
	sc.gain[kRoll] = 1.15;
	sc.gain[kYaw] = type == TrackerType::RotoVr ? -0.8 : 1.0;
	sc.latency = latency;
	return sc;
}

Stat runSeeds(const char* name, TrackerType type, int seeds, const std::function<Scenario(uint64_t)>& make) {
	Stat st;
	for (int s = 1; s <= seeds; ++s) {
		const Scenario sc = make(static_cast<uint64_t>(s));
		const AutocalResult r = run(sc);
		if (!r.ok()) {
			++st.failed;
			std::printf("    seed %d failed: %s\n", s, failureName(r.failure));
		}
		st.add(errorsOf(sc, r));
	}
	printRow(name, type, st);
	return st;
}

void checkRealistic(const Stat& st, TrackerType type) {
	CHECK(st.failed == 0);
	CHECK_LT(st.worst.cor, 0.02);
	CHECK_LT(st.worst.heading, 2.0);
	CHECK_LT(st.worst.gain, 0.05);
	CHECK_LT(st.worst.latency, 0.010);
	CHECK_LT(st.worst.ratio, 0.2);
	(void)type;
}

// ---- tests ----
void testIdeal() {
	TEST("a. ideal data");
	printHeader();
	for (TrackerType type : kTypes) {
		const Scenario sc = baseScenario(type);
		const AutocalResult r = run(sc);
		Stat st;
		st.add(errorsOf(sc, r));
		printRow("a ideal", type, st);
		CHECK(r.ok());
		CHECK_LT(st.worst.cor, 0.001);
		CHECK_LT(st.worst.heading, 0.1);
		CHECK_LT(st.worst.gain, 0.01);
		CHECK_LT(std::fabs(r.latency), 0.001);
		CHECK_LT(r.rmsAfter, 0.0001);
		CHECK_LT(r.rmsRotAfter, 1e-4);
		CHECK_LT(length(r.hmdNeutral.p - sc.hmdNeutral.p), 0.001);
		CHECK_LT(angleBetween(r.hmdNeutral.q, sc.hmdNeutral.q), 0.1 * kDegToRad);
		if (type == TrackerType::RotoVr) {
			CHECK(r.corRightDetermined && r.corForwardDetermined && !r.corUpDetermined);
			CHECK(r.solved[kYaw] && !r.solved[kPitch] && !r.solved[kRoll]);
		} else {
			CHECK(r.corRightDetermined && r.corForwardDetermined && r.corUpDetermined);
			CHECK(r.solved[kPitch] && r.solved[kRoll] && !r.solved[kYaw] && !r.solved[kHeave]);
			CHECK_NEAR(r.offsetForward, -25.0, 0.1);
			CHECK_NEAR(r.offsetDown, 45.0, 0.1);
			CHECK_NEAR(r.offsetRight, 5.0, 0.1);
			CHECK_NEAR(r.offsetYaw, 4.0, 0.1);
		}
	}
	// constant pitch is part of the rig model and must not disturb anything
	{
		Scenario sc = baseScenario(TrackerType::FlyPt);
		sc.constantPitch = 6.0;
		const AutocalResult r = run(sc);
		const Errs e = errorsOf(sc, r);
		CHECK(r.ok());
		CHECK_LT(e.cor, 0.001);
		CHECK_LT(e.heading, 0.1);
		CHECK_LT(r.rmsAfter, 0.0001);
		CHECK_LT(length(r.hmdNeutral.p - sc.hmdNeutral.p), 0.001);
	}
}

void testRealistic() {
	TEST("b. realistic noise, 60 Hz telemetry, latency 60 ms, gains -0.8 / 1.15");
	printHeader();
	for (TrackerType type : kTypes) {
		const Stat st = runSeeds("b sweep", type, 24, [type](uint64_t seed) { return realisticScenario(type, seed, false, 0.060); });
		checkRealistic(st, type);
	}
}

void testSteps() {
	TEST("c. step / hold pattern");
	printHeader();
	for (TrackerType type : kTypes) {
		const Stat st = runSeeds("c steps", type, 24, [type](uint64_t seed) { return realisticScenario(type, seed + 100, true, 0.060); });
		checkRealistic(st, type);
	}
}

void testPitchOnly() {
	TEST("d. only pitch excited");
	for (TrackerType type : {TrackerType::Yaw, TrackerType::Srs, TrackerType::FlyPt}) {
		double worstUp = 0, worstFwd = 0;
		for (uint64_t seed = 1; seed <= 8; ++seed) {
			Scenario sc = baseScenario(type);
			addRealism(sc, seed + 200);
			Excite e;
			e.pitch = true;
			sc.cmd = [e](double t) { return command(e, t); };
			const AutocalResult r = run(sc);
			CHECK(r.ok());
			CHECK(!r.corRightDetermined && r.corUpDetermined && r.corForwardDetermined);
			CHECK(r.solved[kPitch] && !r.solved[kRoll]);
			const TrackerSettings ts = trackerSettings(sc);
			const Pose prior = corFromOffsets(r.hmdNeutral, ts.offsetForward, ts.offsetDown, ts.offsetRight, ts.offsetYaw);
			const Vec3 right = rotate(r.cor.q, {1, 0, 0}), fwd = rotate(sc.cor.q, {0, 0, -1});
			CHECK_NEAR(dot(r.cor.p - prior.p, right), 0.0, 1e-9);
			const Vec3 d = r.cor.p - sc.cor.p;
			worstUp = std::max(worstUp, std::fabs(d.y));
			worstFwd = std::max(worstFwd, std::fabs(dot(d, fwd)));
			CHECK_LT(std::fabs(wrapDeg(yawDeg(r.cor.q) - yawDeg(sc.cor.q))), 2.0);
		}
		std::printf("  d pitch only  %-7s worst up %.2f mm, forward %.2f mm\n", typeName(type), worstUp * 1e3, worstFwd * 1e3);
		CHECK_LT(worstUp, 0.02);
		CHECK_LT(worstFwd, 0.02);
	}
}

void testTranslations() {
	TEST("e. heave / surge / sway added, translation gain 0.9");
	printHeader();
	for (TrackerType type : {TrackerType::Srs, TrackerType::FlyPt}) {
		const Stat st = runSeeds("e 6dof", type, 12, [type](uint64_t seed) {
			Scenario sc = realisticScenario(type, seed + 300, false, 0.060);
			Excite e = defaultExcite(type);
			e.trans = true;
			sc.cmd = [e](double t) { return command(e, t); };
			sc.gain[kHeave] = 0.9;
			sc.gain[kSway] = -1.1;
			return sc;
		});
		CHECK(st.failed == 0);
		CHECK_LT(st.worst.gain, 0.10);
		CHECK_LT(st.worst.cor, 0.02);
		CHECK_LT(st.worst.latency, 0.010);
		// all six gains must have been solved
		Scenario sc = realisticScenario(type, 301, false, 0.060);
		Excite e = defaultExcite(type);
		e.trans = true;
		sc.cmd = [e](double t) { return command(e, t); };
		const AutocalResult r = run(sc);
		CHECK(r.solved[kSway] && r.solved[kSurge] && r.solved[kHeave] && r.solved[kPitch] && r.solved[kRoll]);
	}
}

void testDiagnostics() {
	TEST("f2. diagnostics of a good solve");
	const AutocalResult r = run(realisticScenario(TrackerType::FlyPt, 7, false, 0.06));
	CHECK(r.ok() && r.rejected == 0);
	CHECK(r.explained > 0.9 && r.explained <= 1.0);
	CHECK(r.corDistance > 0.2 && r.corDistance < kAutocalMaxCorDistance);
	CHECK(r.samples > 1000 && r.duration > 10.0);
	CHECK(autocalFailureReason(r).empty());
	const std::string summary = autocalSummary(r);
	std::printf("    log line of a good solve: %s\n", summary.c_str());
	CHECK(summary.rfind("solved | headset movement", 0) == 0 && summary.find("explained 9") != std::string::npos &&
	      summary.find("roll") != std::string::npos && summary.find("pitch") != std::string::npos);
	// a hand-made rejection: every failed check is named
	AutocalResult bad = r;
	bad.failure = AutocalFailure::Inconsistent;
	bad.rejected = kAutocalRejectGain | kAutocalRejectCorDistance | kAutocalRejectNotFinite;
	bad.gain[kRoll] = 7.25;
	bad.solved[kRoll] = true;
	bad.corDistance = 4.2;
	const std::string reason = autocalFailureReason(bad);
	CHECK(reason.find("roll moves 7.25 times what is reported") != std::string::npos && reason.find("4.2 m from the headset") != std::string::npos &&
	      reason.find("no usable numbers") != std::string::npos);
}

void testNegativeLatency() {
	TEST("f. negative latency");
	printHeader();
	for (TrackerType type : kTypes) {
		const Stat st = runSeeds("f latency -40 ms", type, 8, [type](uint64_t seed) { return realisticScenario(type, seed + 400, false, -0.040); });
		CHECK(st.failed == 0);
		CHECK_LT(st.worst.latency, 0.010);
		CHECK_LT(st.worst.cor, 0.02);
	}
}

void testFailures() {
	TEST("g. failure classification");
	const TrackerType type = TrackerType::FlyPt;
	{ // too short
		Scenario sc = realisticScenario(type, 1, false, 0.06);
		sc.duration = 1.5;
		const AutocalResult shortRun = run(sc);
		CHECK(shortRun.failure == AutocalFailure::TooFewSamples);
		// diagnostics: what was recorded is reported even when nothing was fitted
		CHECK(shortRun.samples > 0 && shortRun.duration > 1.0 && shortRun.duration < 2.0 && shortRun.rejected == 0);
		CHECK(autocalFailureReason(shortRun).find("too short") != std::string::npos);
		CHECK(autocalSummary(shortRun).rfind("FAILED - the recording is too short", 0) == 0);
		CHECK(autocalSummary(shortRun).find("explained") == std::string::npos); // no fit, no fit figures
		Autocal ac;
		ac.reset(trackerSettings(sc));
		CHECK(ac.solve().failure == AutocalFailure::TooFewSamples);
		CHECK(!ac.progress().readyToSolve);
	}
	{ // telemetry flat while the headset moves
		Scenario sc = realisticScenario(type, 2, false, 0.06);
		sc.published = [](const Dof&) { return Dof{}; };
		Autocal ac;
		const AutocalResult flat = run(sc, &ac);
		CHECK(flat.failure == AutocalFailure::NoRigMotion);
		CHECK(autocalFailureReason(flat) == "the motion software reported no movement");
		CHECK(!ac.progress().readyToSolve);
	}
	{ // telemetry moving, headset static (only wobble / jitter)
		Scenario sc = realisticScenario(type, 3, false, 0.06);
		sc.gain = Dof{};
		Autocal ac;
		CHECK(run(sc, &ac).failure == AutocalFailure::NoHeadsetMotion);
		CHECK(ac.progress().readyToSolve);
	}
	{ // headset motion unrelated to the telemetry
		for (uint64_t seed = 1; seed <= 6; ++seed) {
			Scenario sc = realisticScenario(type, seed + 500, false, 0.0);
			Excite other;
			other.pitch = other.roll = true;
			other.f0 = 0.23;
			other.f1 = 0.23;
			const Excite e = defaultExcite(type);
			sc.cmd = [other](double t) { Dof d = command(other, t + 3.1); std::swap(d[kPitch], d[kRoll]); d[kRoll] *= 0.7; return d; };
			// telemetry reports an unrelated pattern: published ignores the actual command
			auto samples = generate(sc);
			for (AutocalSample& s : samples) s.rig = command(e, s.time - 100.0);
			Autocal ac;
			ac.reset(trackerSettings(sc));
			for (const AutocalSample& s : samples) ac.add(s);
			const AutocalResult r = ac.solve();
			if (r.failure != AutocalFailure::Inconsistent) std::printf("    unrelated seed %d -> %s\n", static_cast<int>(seed), failureName(r.failure));
			CHECK(r.failure == AutocalFailure::Inconsistent);
			// diagnostics: the rejection names the checks that failed, with the numbers behind them
			CHECK(r.rejected != 0 && r.samples > 1000 && r.duration > 10.0 && r.telemetryRange[kPitch] > 1.5);
			CHECK(r.explained >= 0.0 && r.explained <= 1.0);
			CHECK(((r.rejected & kAutocalRejectExplained) != 0) == (r.explained < kAutocalMinExplained));
			const std::string reason = autocalFailureReason(r), summary = autocalSummary(r);
			CHECK(!reason.empty() && summary.rfind("FAILED - " + reason, 0) == 0);
			if (r.rejected & kAutocalRejectExplained) CHECK(reason.find("% of the headset's movement (needs 50 %)") != std::string::npos);
			CHECK(summary.find("samples in") != std::string::npos && summary.find("telemetry range yaw") != std::string::npos &&
			      summary.find("| gains") != std::string::npos && summary.find("latency") != std::string::npos);
			if (seed == 1) std::printf("    log line of a rejected recording: %s\n", summary.c_str());
		}
	}
	{ // a single posture shift of 3 cm must not fail
		printHeader();
		for (TrackerType t : {TrackerType::Yaw, TrackerType::Srs, TrackerType::FlyPt}) {
			const Stat st = runSeeds("g posture shift 3 cm", t, 12, [t](uint64_t seed) {
				Scenario sc = realisticScenario(t, seed + 600, false, 0.060);
				sc.shiftTime = 17.0 + static_cast<double>(seed % 5);
				sc.shift = Vec3{0.02, -0.01, 0.02} * (0.03 / 0.03);
				return sc;
			});
			CHECK(st.failed == 0);
			CHECK_LT(st.worst.cor, 0.04);
		}
	}
}

void testRoundTrip() {
	TEST("h. offsets round trip through the Compensator");
	for (TrackerType type : kTypes) {
		const Scenario sc = realisticScenario(type, 7, false, 0.06);
		const AutocalResult r = run(sc);
		CHECK(r.ok());
		Settings s;
		s.tracker.type = type;
		s.tracker.nonNeutralCalibration = false;
		s.tracker.offsetForward = r.offsetForward;
		s.tracker.offsetDown = r.offsetDown;
		s.tracker.offsetRight = r.offsetRight;
		s.tracker.offsetYaw = r.offsetYaw;
		s.filter.translationStrength = 0;
		s.filter.rotationStrength = 0;
		Compensator comp;
		comp.configure(s);
		Kinematics k;
		k.pose = r.hmdNeutral;
		comp.noteHmd(k);
		comp.updateVirtual(Dof{}, 0.0);
		CHECK(comp.calibrate() == CalibrationResult::Ok);
		const Pose ref = comp.referencePose();
		const double dp = length(ref.p - r.cor.p), da = angleBetween(ref.q, r.cor.q) * kRadToDeg;
		std::printf("  h round trip  %-7s position %.3g mm, heading %.3g deg\n", typeName(type), dp * 1e3, da);
		CHECK_LT(dp, 0.001);
		CHECK_LT(da, 0.05);
		CHECK(r.offsetYaw > -180.0 && r.offsetYaw <= 180.0);
	}
}

void testEvaluateMemoryTiming() {
	TEST("i. evaluate(), bounded memory, timing");
	{
		const Scenario sc = realisticScenario(TrackerType::FlyPt, 11, false, 0.06);
		Autocal ac;
		const AutocalResult r = run(sc, &ac);
		double p = -1, a = -1;
		ac.evaluate(r, p, a);
		CHECK_NEAR(p, r.rmsAfter, 1e-12);
		CHECK_NEAR(a, r.rmsRotAfter, 1e-12);
		// an identity "result" leaves the raw movement
		AutocalResult none;
		none.gain = Dof{};
		none.hmdNeutral = r.hmdNeutral;
		ac.evaluate(none, p, a);
		CHECK_NEAR(p, r.rmsBefore, 1e-9);
		// progress
		const AutocalProgress pr = ac.progress();
		CHECK(pr.samples == 8000);
		CHECK_NEAR(pr.duration, 40.0, 0.02);
		CHECK(pr.pitchExcited && pr.rollExcited && !pr.yawExcited && pr.readyToSolve);
		CHECK_NEAR(pr.range[kPitch], 8.0, 0.2);
		CHECK(pr.hmdTravel > 0.02 && pr.hmdTravel < 0.5);
		// non-finite and out-of-order samples
		AutocalSample bad;
		bad.time = std::nan("");
		ac.add(bad);
		bad.time = 1.0;
		bad.hmd.p.x = std::numeric_limits<double>::infinity();
		ac.add(bad);
		CHECK(ac.progress().samples == 8000);
	}
	{ // out-of-order input gives the same answer
		const Scenario sc = realisticScenario(TrackerType::Srs, 12, false, 0.06);
		auto samples = generate(sc);
		Autocal a1, a2;
		a1.reset(trackerSettings(sc));
		a2.reset(trackerSettings(sc));
		for (const AutocalSample& s : samples) a1.add(s);
		for (size_t i = 0; i + 1 < samples.size(); i += 2) std::swap(samples[i], samples[i + 1]);
		for (const AutocalSample& s : samples) a2.add(s);
		const AutocalResult r1 = a1.solve(), r2 = a2.solve();
		CHECK(r1.ok() && r2.ok());
		CHECK_LT(length(r1.cor.p - r2.cor.p), 1e-9);
	}
	{ // 20 minutes of add(): bounded, old data thinned but still covered, still solvable
		Scenario sc = realisticScenario(TrackerType::FlyPt, 13, false, 0.06);
		sc.duration = 1200;
		Autocal ac;
		ac.reset(trackerSettings(sc));
		int maxSamples = 0;
		const auto samples = generate(sc);
		for (const AutocalSample& s : samples) {
			ac.add(s);
			maxSamples = std::max(maxSamples, ac.progress().samples);
		}
		std::printf("  i memory: %zu samples added, at most %d kept, duration %.1f s\n", samples.size(), maxSamples, ac.progress().duration);
		CHECK(maxSamples <= 120000);
		CHECK(ac.progress().duration > 1199.0);
		const auto t0 = std::chrono::steady_clock::now();
		const AutocalResult r = ac.solve();
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		const Errs e = errorsOf(sc, r);
		std::printf("  i 20 min recording: solve %.1f ms, %s, COR error %.2f mm, latency error %.2f ms\n", ms, failureName(r.failure), e.cor * 1e3, e.latency * 1e3);
		CHECK(r.ok());
		CHECK_LT(e.cor, 0.02);
	}
	for (double dur : {40.0, 90.0}) {
		for (TrackerType type : {TrackerType::FlyPt, TrackerType::Yaw}) {
			Scenario sc = realisticScenario(type, 14, false, 0.06);
			sc.duration = dur;
			if (type == TrackerType::FlyPt) { // all six DOFs: the largest problem
				Excite e = defaultExcite(type);
				e.trans = true;
				e.yaw = true;
				e.yawAmp = 3;
				e.T = dur;
				sc.cmd = [e](double t) { return command(e, t); };
			}
			Autocal ac;
			ac.reset(trackerSettings(sc));
			for (const AutocalSample& s : generate(sc)) ac.add(s);
			double best = 1e9;
			AutocalResult r;
			for (int rep = 0; rep < 5; ++rep) {
				const auto t0 = std::chrono::steady_clock::now();
				r = ac.solve();
				best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
			}
			int solved = 0;
			for (bool b : r.solved) solved += b ? 1 : 0;
			std::printf("  i timing: %2.0f s recording, %-6s %d gains solved: solve() %.1f ms (best of 5)\n", dur, typeName(type), solved, best);
			CHECK(r.ok());
		}
	}
}

// SimHub publishes FlyPT-format telemetry whose translations are a deterministic function of the
// rotations (lever arm of the seat base), even without translation actuators.
void testCoupledTranslations() {
	TEST("j. translation telemetry coupled to the rotations (SimHub seat-base lever arm)");
	printHeader();
	const Vec3 seat{0.0, 0.35, -0.10}; // 0.35 m above, 0.10 m ahead of the telemetry origin
	// variant 0: displacement published in the fixed rig frame (R s - s)
	// variant 1: displacement published in the rotated frame (s - R^-1 s), which rigPose() applies exactly
	// variant 2: as 0, but the rotation telemetry is also inverted / scaled (pitch -0.8, roll 1.15).
	//            The published translations then contradict the real movement and no per-DOF gain
	//            can repair that: informational only, nothing but "no blow-up" is asserted.
	for (int variant = 0; variant < 3; ++variant) {
		for (TrackerType type : {TrackerType::FlyPt, TrackerType::Srs}) {
			Stat st, base;
			bool gainsUntouched = true, noneSolved = true;
			for (uint64_t seed = 1; seed <= 24; ++seed) {
				Scenario sc = realisticScenario(type, seed, false, 0.060);
				if (variant != 2) sc.gain = Dof{1, 1, 1, 1, 1, 1};
				base.add(errorsOf(sc, run(sc))); // same recording without the coupled translations
				const bool fixedFrame = variant != 1;
				sc.published = [type, seat, fixedFrame](const Dof& d) {
					Dof rot{};
					rot[kYaw] = d[kYaw]; rot[kRoll] = d[kRoll]; rot[kPitch] = d[kPitch];
					const Quat q = VirtualTracker::rigPose(type, rot, 0.0).q;
					const Vec3 disp = fixedFrame ? rotate(q, seat) - seat : seat - rotate(conj(q), seat);
					Dof out = d;
					out[kSway] = disp.x * 1000.0;
					out[kHeave] = disp.y * 1000.0;
					out[kSurge] = disp.z * -1000.0;
					return out;
				};
				Autocal ac;
				const AutocalResult r = run(sc, &ac);
				if (!r.ok()) { ++st.failed; std::printf("    seed %d failed: %s\n", static_cast<int>(seed), failureName(r.failure)); }
				Errs e = errorsOf(sc, r);
				e.cor = 0; // the solved COR is the point consistent with the published telemetry, not the pivot
				st.add(e);
				for (int j : {kSway, kSurge, kHeave}) {
					if (r.solved[j]) noneSolved = false;
					if (r.gain[j] != 1.0) gainsUntouched = false;
				}
				CHECK(isFinite(r.cor.p) && isFinite(r.hmdNeutral.p) && std::isfinite(r.rmsAfter));
				if (seed == 1) {
					const Vec3 d = rotate(conj(sc.cor.q), r.cor.p - sc.cor.p);
					std::printf("    telemetry sway/surge/heave range %.1f / %.1f / %.1f mm; solved COR - pivot (rig frame) = %.3f %.3f %.3f m; gains pitch %.3f roll %.3f\n",
					            ac.progress().range[kSway], ac.progress().range[kSurge], ac.progress().range[kHeave], d.x, d.y, d.z, r.gain[kPitch], r.gain[kRoll]);
				}
			}
			printRow("  (same, uncoupled)", type, base);
			printRow(variant == 0 ? "j coupled, fixed frame" : variant == 1 ? "j coupled, rig frame" : "j coupled+wrong gains", type, st);
			CHECK(noneSolved);
			CHECK(gainsUntouched);
			if (variant == 2) continue;
			CHECK(st.failed == 0);
			CHECK_LT(st.worst.gain, 0.05);
			CHECK_LT(st.worst.heading, 2.0);
			CHECK_LT(st.worst.latency, 0.010);
			CHECK_LT(st.worst.ratio, 0.2);
			// Fixed-frame displacements are only consistent with rigPose() (which rotates the published
			// translation by the rig rotation) to first order: a lever of 0.36 m at 4 degrees leaves
			// ~0.9 mm RMS of second-order mismatch that no COR can absorb, on top of the ~2 mm wobble.
			const double tol = variant == 0 ? 1.15 : 1.05;
			CHECK_LT(st.worst.rmsAfter, base.worst.rmsAfter * tol);
			CHECK_LT(st.sum.rmsAfter, base.sum.rmsAfter * tol);
		}
	}
}

} // namespace

int main() {
	testIdeal();
	testRealistic();
	testSteps();
	testPitchOnly();
	testTranslations();
	testDiagnostics();
	testNegativeLatency();
	testFailures();
	testRoundTrip();
	testEvaluateMemoryTiming();
	testCoupledTranslations();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
