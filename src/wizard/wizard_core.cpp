#include "wizard_core.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <cctype>

#include "../client/client_util.h"
#include "../shared/math.h"

namespace ovrmc::wizard {
namespace {

constexpr uint8_t kClassGenericTracker = 3; // vr::TrackedDeviceClass_GenericTracker
constexpr double kExcellentMm = 2.0, kGoodMm = 5.0;
constexpr int kMaxRefinements = 3;
constexpr double kMinVerifyRigDeg = 1.0; // rig movement needed for a meaningful verification
const char* const kDofLower[6] = {"sway", "surge", "heave", "yaw", "roll", "pitch"};

std::string fmt(const char* format, ...) {
	char buffer[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	return buffer;
}

std::string driverMessage(const Status& s) { return std::string(s.message, strnlen(s.message, sizeof(s.message))); }

const char* sourceLabel(TrackerType type) {
	switch (type) {
	case TrackerType::FlyPt: return "SimHub / FlyPT Mover";
	case TrackerType::Srs: return "Sim Racing Studio";
	case TrackerType::Yaw: return "Yaw VR";
	case TrackerType::RotoVr: return "Roto VR";
	case TrackerType::Physical: return "Tracker on the rig";
	}
	return "?";
}

// "2 cm to the right of your head, facing 3 degrees to the left of where <looked>" - lets the user check an
// off-centre looking marker against numbers. yawDeg is counter-clockwise seen from above (positive = left).
std::string lateralWords(double rightCm, double yawDeg, const char* looked) {
	const std::string side = std::fabs(rightCm) < 0.5 ? "centred left-to-right on your head"
	                                                  : fmt("%.0f cm to the %s of your head", std::fabs(rightCm), rightCm > 0 ? "right" : "left");
	const std::string heading = std::fabs(yawDeg) < 0.5 ? fmt("facing exactly where %s", looked)
	                                                    : fmt("facing %.0f\xC2\xB0 to the %s of where %s", std::fabs(yawDeg), yawDeg > 0 ? "left" : "right", looked);
	return side + ", " + heading;
}

// "62 cm below and 20 cm behind" (of the headset). Components that round to 0 cm are left out; the
// left/right part comes last so that "... to the right of your headset" reads correctly.
std::string wherePoint(double down, double forward, double right) {
	std::vector<std::string> parts;
	if (std::fabs(down) >= 0.5) parts.push_back(fmt("%.0f cm %s", std::fabs(down), down > 0 ? "below" : "above"));
	if (std::fabs(forward) >= 0.5) parts.push_back(fmt("%.0f cm %s", std::fabs(forward), forward > 0 ? "in front of" : "behind"));
	if (std::fabs(right) >= 0.5) parts.push_back(fmt("%.0f cm %s", std::fabs(right), right > 0 ? "to the right of" : "to the left of"));
	if (parts.empty()) return "right at";
	std::string out = parts[0];
	for (size_t i = 1; i < parts.size(); ++i) out += (i + 1 == parts.size() ? " and " : ", ") + parts[i];
	return out;
}

// A solved (or rejected) recording: the axis (4 roll, 5 pitch) that was left out because the rig never moved on it while
// it did on the other one; -1 when both or neither were solved.
template <class Autocal> int missingAxis(const Autocal& a) {
	const bool roll = (a.flags & (1u << (kAutocalGainShift + 4))) != 0, pitch = (a.flags & (1u << (kAutocalGainShift + 5))) != 0;
	return roll == pitch ? -1 : (roll ? 5 : 4);
}

} // namespace

const char* pageName(Page page) {
	switch (page) {
	case Page::Welcome: return "welcome";
	case Page::Source: return "source";
	case Page::PhysicalRest: return "physical";
	case Page::Posture: return "posture";
	case Page::Probe: return "probe";
	case Page::Motion: return "motion";
	case Page::Safety: return "safety";
	case Page::Recording: return "recording";
	case Page::Result: return "result";
	case Page::ApplyQuestion: return "apply";
	case Page::Verify: return "verify";
	case Page::VerifyResult: return "verify_result";
	case Page::Finish: return "finish";
	case Page::Credits: return "credits";
	case Page::Problem: return "problem";
	case Page::Home: return "home";
	case Page::Filters: return "filters";
	case Page::Options: return "options";
	case Page::Yaw: return "yaw";
	case Page::Closed: return "closed";
	}
	return "?";
}

std::string WizardCore::describeFailure(SolveFailure failure) {
	switch (failure) {
	case SolveFailure::None: return "";
	case SolveFailure::TooFewSamples:
		return "The recording was too short. Let the rig do its test moves for at least 20 seconds, then try again.";
	case SolveFailure::NoRigMotion:
		return "Your motion software never reported any movement. Check that it is running, that its motion compensation "
		       "output is enabled, and that the test move was actually started.";
	case SolveFailure::NoHeadsetMotion:
		return "The motion software reported movement, but your headset did not move with it. Is the rig really moving "
		       "(motors on, not in a paused or parked state) and are you wearing the headset in the seat?";
	case SolveFailure::Inconsistent:
		return "Your headset did not follow the rig closely enough. Keep your head resting against the seat and still "
		       "during the test, and make sure the selected source belongs to this rig.";
	}
	return "The calibration could not be solved. Please record again.";
}

std::string WizardCore::failureDetail(uint32_t failure, uint32_t solveInfo) {
	if (static_cast<SolveFailure>(failure) != SolveFailure::Inconsistent || solveInfo == 0) return "";
	const uint32_t explained = solveInfo & kSolveInfoExplainedMask;
	const uint32_t rejected = (solveInfo >> kSolveInfoRejectShift) & kSolveInfoRejectMask;
	std::string out;
	auto add = [&out](const std::string& part) { out += (out.empty() ? "" : "; ") + part; };
	if ((rejected & kAutocalRejectExplained) && explained > 0)
		add(fmt("the rig's movement explained only %u %% of your headset's movement (at least 50 %% is needed)", explained - 1));
	if (rejected & kAutocalRejectGain) add("one of the rig's axes came out moving more than 5 times, or less than a fifth of, what is reported");
	if (rejected & kAutocalRejectCorDistance) add("the pivot came out more than 3 m away from your headset");
	if (rejected & kAutocalRejectNotFinite) add("the numbers did not work out at all");
	return out;
}

double WizardCore::filterDelayMs(double strength) {
	// As the driver's filter (core/stabilizer.cpp): cut-off from the strength, then the delay of a second-order
	// Butterworth low-pass for slow movement.
	if (!(strength >= 0.001) || strength > 0.999) return 0.0;
	const double cutoff = 12.5 / (2.0 * strength + 0.1) - 12.5 / 2.1;
	return cutoff > 0 ? 1000.0 * std::sqrt(2.0) / (2.0 * 3.14159265358979323846 * cutoff) : 0.0;
}

const char* WizardCore::verdictFor(double rmsMm) {
	if (rmsMm < kExcellentMm) return "excellent";
	if (rmsMm < kGoodMm) return "good";
	return "needs refinement";
}

WizardCore::WizardCore(DriverLink& link, IMotionSender& sender, const WizardOptions& options, const WizardEnv& env)
	: link_(link), sender_(sender), opt_(options), env_(env) {
	if (opt_.dashboard && !opt_.force) page_ = Page::Home;
	markerOn_ = opt_.marker;
	testDeg_ = opt_.targetDeg < 2.0 ? 2.0 : (opt_.targetDeg > 6.0 ? 6.0 : opt_.targetDeg);
	slow_ = opt_.startSlow;
	if (env_.loadFilterAxes) {
		const std::string saved = env_.loadFilterAxes();
		if (saved.size() == 6)
			for (size_t i = 0; i < 6; ++i) filterAxes_[i] = saved[i] != '0';
	}
	buildView();
}

// ---------------------------------------------------------------- navigation

void WizardCore::go(Page page) {
	page_ = page;
	++serial_;
	pageStart_ = now_;
	setPhase(0);
}

void WizardCore::problem(const std::string& text, Page retry) {
	stopMotion();
	problemText_ = text;
	problemRetry_ = retry;
	summary_.error = text;
	go(Page::Problem);
}

void WizardCore::stopMotion() {
	if (sender_.busy()) sender_.requestStop();
}

void WizardCore::close(int code) {
	if (page_ == Page::Closed) return;
	stopMotion();
	clearProbe();
	restoreMarkerDevice();
	if (haveStatus_) {
		if (autocalState() == AutocalState::Capturing) link_.sendAutocal(AutocalCommand::Cancel);
		else if (autocalState() == AutocalState::Verifying) link_.sendAutocal(AutocalCommand::VerifyStop);
	}
	exitCode_ = code;
	go(Page::Closed);
}

void WizardCore::requestClose() {
	if (opt_.dashboard && wizardActive()) abortToHome();
	else close(summary_.finished || opt_.dashboard ? 0 : 1);
}

void WizardCore::quit() { close(summary_.finished || opt_.dashboard ? 0 : 1); }

void WizardCore::startSetup() {
	if (page_ != Page::Home) return;
	// A second run in the same session starts clean (the dashboard companion lives as long as SteamVR).
	refinements_ = 0;
	autoRetries_ = 0;
	verifySkipped_ = false;
	verifyNote_.clear();
	optionsInit_ = false;
	slow_ = opt_.startSlow;
	slowAuto_ = false;
	attempts_ = 0;
	missingAxisRuns_ = 0;
	failureLog_.clear();
	restFailures_ = 0;
	summary_.attempts = summary_.failedAttempts = 0;
	go(Page::Welcome);
}

// Dashboard mode: leave the wizard flow without leaving the process.
void WizardCore::abortToHome() {
	stopMotion();
	clearProbe();
	restoreMarkerDevice();
	if (haveStatus_) {
		if (autocalState() == AutocalState::Capturing) link_.sendAutocal(AutocalCommand::Cancel);
		else if (autocalState() == AutocalState::Verifying) link_.sendAutocal(AutocalCommand::VerifyStop);
	}
	go(Page::Home);
}

// ---------------------------------------------------------------- driver

// User-facing name of a source; the shared SimHub / FlyPT Mover file is named after whoever is running.
const char* WizardCore::sourceName(TrackerType type) const {
	return type == TrackerType::FlyPt ? flyptName_.c_str() : sourceLabel(type);
}

void WizardCore::pollDriver() {
	if (env_.motionRigPosePublisher && now_ - lastPublisherCheck_ >= 3.0) {
		lastPublisherCheck_ = now_;
		const std::string name = env_.motionRigPosePublisher();
		flyptName_ = name.empty() ? "SimHub / FlyPT Mover" : name;
	}
	if (!link_.connected() && now_ - lastConnectTry_ >= 1.0) {
		lastConnectTry_ = now_;
		if (link_.connect()) lastAlive_ = now_;
	}
	haveStatus_ = link_.connected() && link_.status(status_);
	alive_ = haveStatus_ && link_.alive();
	if (alive_) {
		lastAlive_ = now_;
		everAlive_ = true;
	} else if (link_.connected() && now_ - lastAlive_ > 3.0) {
		link_.disconnect(); // SteamVR was closed; a new driver instance needs a new connection
		haveStatus_ = false;
	}
}

void WizardCore::refreshSources() {
	if (now_ - lastProbe_ < 0.5) return;
	lastProbe_ = now_;
	sources_.clear();
	const TrackerType virtualTypes[] = {TrackerType::FlyPt, TrackerType::Srs, TrackerType::Yaw, TrackerType::RotoVr};
	for (TrackerType type : virtualTypes) {
		if (!env_.probeSource || !env_.probeSource(type)) continue;
		Source s;
		s.type = type;
		s.title = sourceName(type);
		s.detail = type == TrackerType::RotoVr ? "Rig position reported by your motion software (turning only)"
		                                       : "Rig position reported by your motion software - no extra hardware needed";
		sources_.push_back(s);
	}
	if (haveStatus_) {
		for (const DeviceStatus& d : status_.devices) {
			if (!d.present || d.deviceClass != kClassGenericTracker) continue;
			Source s;
			s.type = TrackerType::Physical;
			s.serial = std::string(d.serial, strnlen(d.serial, sizeof(d.serial)));
			s.title = "Tracker mounted on the rig";
			s.detail = "Serial " + s.serial;
			sources_.push_back(s);
		}
	}
}

// Controllers / trackers that could rest on the rig as the calibration probe.
void WizardCore::refreshProbeCandidates() {
	candidates_.clear();
	if (!haveStatus_) return;
	for (const DeviceStatus& d : status_.devices) {
		if (!d.present || (d.deviceClass != 2 && d.deviceClass != kClassGenericTracker)) continue; // controllers and trackers only
		if (d.role == static_cast<uint8_t>(DeviceRole::Reference)) continue;                        // the rig's reference tracker
		std::string serial(d.serial, strnlen(d.serial, sizeof(d.serial)));
		std::string lower = serial;
		for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if (serial.empty() || lower.rfind("lhb-", 0) == 0 || lower.find("virtual") != std::string::npos) continue; // base stations, virtual devices
		candidates_.push_back({serial, d.deviceClass});
	}
}

void WizardCore::clearProbe() {
	if (!probeSerial_.empty() || probeUsed_) link_.setValue("autocal.device", "");
	probeSerial_.clear();
	probeUsed_ = false;
	probeMoving_ = false;
	probeLostSince_ = -1;
}

void WizardCore::tickProbe() {
	refreshProbeCandidates();
	if (probeSerial_.empty()) return;
	bool present = false;
	for (const Candidate& c : candidates_) present = present || c.serial == probeSerial_;
	if (!present) { // switched off
		clearProbe();
		return;
	}
	// "Which controller is this?" - the selected one shows as moving when it is picked up.
	if (probeFresh()) {
		const double* p = status_.autocal.probe.p;
		if (probeWindowStart_ < 0 || now_ - probeWindowStart_ > 1.0) {
			if (probeWindowStart_ >= 0 && now_ - probeWindowStart_ <= 1.5) probeMoving_ = false; // a whole second without movement
			probeWindowStart_ = now_;
			for (int i = 0; i < 3; ++i) probeFirst_[i] = p[i];
		}
		const double dx = p[0] - probeFirst_[0], dy = p[1] - probeFirst_[1], dz = p[2] - probeFirst_[2];
		if (dx * dx + dy * dy + dz * dz > 0.01 * 0.01) {
			probeMoving_ = true;
			probeWindowStart_ = now_;
			for (int i = 0; i < 3; ++i) probeFirst_[i] = p[i];
		}
	} else {
		probeWindowStart_ = -1;
	}
}

void WizardCore::selectSource(size_t index) {
	if (index >= sources_.size()) return;
	const Source& s = sources_[index];
	sourceType_ = s.type;
	sourceSerial_ = s.serial;
	sourceChosen_ = true;
	summary_.source = trackerTypeName(static_cast<uint32_t>(s.type));
	link_.setActive(false);
	link_.setValue("tracker.type", trackerTypeName(static_cast<uint32_t>(s.type)));
	if (s.type == TrackerType::Physical) {
		link_.setValue("tracker.serial", s.serial);
		// A reference pose locked for an earlier (telemetry) setup must not be reused for a tracker.
		link_.setValue("tracker.load_ref_pose_from_file", "0");
	}
	setPhase(1);
}

// ---------------------------------------------------------------- input

void WizardCore::click(int id) {
	if (id == kClose) {
		requestClose();
		return;
	}
	switch (page_) {
	case Page::Home:
		if (id == kChoice && alive_) link_.setActive(!flag(kStatusActive));
		if (id == kChoice + 1 && alive_) link_.sendAction(Action::Calibrate);
		if (id == kChoice + 2) startSetup();
		if (id == kChoice + 3) {
			if (flag(kStatusMarkerDevice)) { // the visible marker is the driver's marker device (RGB arrows): switch that
				link_.setValue("startup.show_marker", flag(kStatusMarkerShown) ? "0" : "1");
				link_.sendAction(Action::SaveConfig);
				markerForced_ = false;
			} else {
				markerOn_ = !markerOn_; // our own overlay marker
			}
		}
		if (id == kChoice + 4 && alive_) {
			filtersReturn_ = Page::Home;
			go(Page::Filters);
		}
		if (id == kSecondary) close(0);
		break;
	case Page::Filters: {
		const char* axisKeys[6] = {"roll", "pitch", "yaw", "surge", "sway", "heave"};
		auto nudge = [](double value, bool up) {
			const double next = std::round((value + (up ? 0.05 : -0.05)) * 20.0) / 20.0;
			return next < 0 ? 0.0 : (next > 1 ? 1.0 : next);
		};
		if (id == kBack) {
			if (filterUnsaved_) link_.sendAction(Action::SaveConfig);
			filterUnsaved_ = false;
			go(filtersReturn_);
			break;
		}
		if (id == kExtra) filterAdvanced_ = !filterAdvanced_;
		if (!alive_) break;
		if (id == kPrimary && filterUnsaved_) {
			link_.sendAction(Action::SaveConfig);
			filterUnsaved_ = false;
		}
		if (id == kChoice) {
			filterOn_ = !filterOn_;
			if (filterOn_) sendFilterAxes(); // the axis choice lives in the wizard: make sure the driver has it
			link_.setValue("input_stabilizer.strength", fmt("%.2f", filterStrength_));
			link_.setValue("input_stabilizer.enabled", filterOn_ ? "1" : "0");
			filterChanged();
		}
		if (id == kChoice + 20 || id == kChoice + 21) {
			filterStrength_ = nudge(filterStrength_, id == kChoice + 21);
			link_.setValue("input_stabilizer.strength", fmt("%.2f", filterStrength_));
			filterChanged();
		}
		if (id == kChoice + 22 || id == kChoice + 23) {
			translationStrength_ = nudge(translationStrength_, id == kChoice + 23);
			link_.setValue("translation_filter.strength", fmt("%.2f", translationStrength_));
			filterChanged();
		}
		if (id == kChoice + 24 || id == kChoice + 25) {
			rotationStrength_ = nudge(rotationStrength_, id == kChoice + 25);
			link_.setValue("rotation_filter.strength", fmt("%.2f", rotationStrength_));
			filterChanged();
		}
		if (id >= kChoice + 10 && id <= kChoice + 17) {
			if (id <= kChoice + 15) {
				const int axis = id - (kChoice + 10);
				filterAxes_[axis] = !filterAxes_[axis];
				link_.setValue(std::string("input_stabilizer.") + axisKeys[axis], filterAxes_[axis] ? "1" : "0");
			} else {
				const bool traction = id == kChoice + 16; // yaw + sway
				for (int i = 0; i < 6; ++i) filterAxes_[i] = !traction || i == 2 || i == 4;
				sendFilterAxes();
			}
			if (env_.saveFilterAxes) {
				std::string axes;
				for (bool on : filterAxes_) axes += on ? '1' : '0';
				env_.saveFilterAxes(axes);
			}
			filterChanged();
		}
		break;
	}
	case Page::Welcome:
		if (id == kBack && opt_.dashboard && phase_ == 0) go(Page::Home);
		if (id == kPrimary && alive_ && flag(kStatusHooked) && flag(kStatusHmdSeen)) go(Page::Source);
		if (id == kSecondary && alive_ && phase_ == 0) { // "skip setup": do not start the wizard again
			link_.setValue("startup.wizard_completed", "1");
			link_.sendAction(Action::SaveConfig);
			setPhase(1);
		}
		break;
	case Page::Source:
		if (id == kBack) go(Page::Welcome);
		if (id >= kChoice && phase_ == 0) selectSource(static_cast<size_t>(id - kChoice));
		break;
	case Page::PhysicalRest:
		if (id == kBack) go(Page::Source);
		if (id == kPrimary && phase_ == 0) {
			link_.sendAction(Action::Calibrate);
			setPhase(1);
		}
		break;
	case Page::Posture:
		if (id == kBack) go(Page::Source);
		if (id == kPrimary) go(Page::Probe);
		break;
	case Page::Probe:
		if (id == kBack) {
			clearProbe();
			go(Page::Posture);
		}
		if (id >= kChoice && static_cast<size_t>(id - kChoice) < candidates_.size()) {
			probeSerial_ = candidates_[static_cast<size_t>(id - kChoice)].serial;
			probeMoving_ = false;
			probeWindowStart_ = -1;
			link_.setValue("autocal.device", probeSerial_);
		}
		if (id == kExtra && probeFresh()) { // "this is the middle of my seat base"
			seatMarked_ = true;
			for (int i = 0; i < 3; ++i) seat_[i] = status_.autocal.probe.p[i];
		}
		if (id == kSecondary) { // use the headset
			clearProbe();
			go(Page::Motion);
		}
		if (id == kPrimary && !probeSerial_.empty() && probeFresh()) {
			probeUsed_ = true;
			go(Page::Motion);
		}
		break;
	case Page::Motion:
		if (id == kBack) go(Page::Probe);
		if (id == kExtra) go(Page::Options);
		if (id == kChoice || id == kChoice + 1 || id == kChoice + 2) {
			motion_ = id - kChoice;
			if (opt_.askYaw && !opt_.noYawTest) {
				yawExplain_ = false;
				go(Page::Yaw);
			} else {
				yaw_ = motion_ != 0 && !opt_.noYawTest; // not asked: the built-in sender simply tries the axis
				if (motion_ == 0) beginRecording();
				else go(Page::Safety);
			}
		}
		break;
	case Page::Yaw: {
		bool proceed = false;
		if (id == kBack) {
			if (yawExplain_) {
				yawExplain_ = false;
				go(Page::Yaw); // back to the question
			} else go(Page::Motion);
		} else if (!yawExplain_ && id == kChoice) {
			yaw_ = false;
			proceed = true;
		} else if (!yawExplain_ && id == kChoice + 1) {
			yaw_ = true;
			yawExplain_ = true; // how to get the yaw part to work, before anything moves
			go(Page::Yaw);
		} else if (yawExplain_ && id == kPrimary) {
			proceed = true;
		}
		if (proceed) {
			if (motion_ == 0) beginRecording();
			else go(Page::Safety);
		}
		break;
	}
	case Page::Options: {
		auto nudge = [](double value, bool up, double step, double lo, double hi) {
			const double next = std::round((value + (up ? step : -step)) / step) * step;
			return next < lo ? lo : (next > hi ? hi : next);
		};
		if (id == kBack) go(Page::Motion);
		if (id == kChoice) {
			calFilterOn_ = !calFilterOn_;
			filterChosen_ = true;
		}
		if (id == kChoice + 20 || id == kChoice + 21) filterChosen_ = true;
		if (id == kChoice + 1) {
			slow_ = !slow_;
			slowAuto_ = false;
		}
		if (id == kChoice + 20 || id == kChoice + 21) calFilterStrength_ = nudge(calFilterStrength_, id == kChoice + 21, 0.05, 0.05, 0.95);
		if (id == kChoice + 22 || id == kChoice + 23) testDeg_ = nudge(testDeg_, id == kChoice + 23, 0.5, 2.0, 6.0);
		break;
	}
	case Page::Safety:
		if (id == kBack) go(Page::Motion);
		if (id == kPrimary) beginRecording();
		break;
	case Page::Recording:
		if (id == kPrimary && phase_ == 1) solveNow_ = true;
		if (id == kBack) {
			stopMotion(); // (during the countdown nothing has been started or sent yet)
			link_.sendAutocal(AutocalCommand::Cancel);
			go(Page::Motion);
		}
		break;
	case Page::Result:
		if (id == kPrimary) {
			if (autocalState() == AutocalState::Solved) go(Page::ApplyQuestion);
			else beginRecording();
		}
		if (id == kSecondary) beginRecording();
		if (id == kBack) go(Page::Motion);
		break;
	case Page::ApplyQuestion:
		if (id == kBack && phase_ == 0) go(Page::Result);
		if ((id == kChoice || id == kChoice + 1) && phase_ == 0) {
			lock_ = id == kChoice;
			link_.sendAutocal(AutocalCommand::Apply, lock_);
			setPhase(1);
		}
		break;
	case Page::Verify:
		if (id == kSecondary) { // skip the check
			if (autocalState() == AutocalState::Verifying) link_.sendAutocal(AutocalCommand::VerifyStop);
			stopMotion();
			verifySkipped_ = true;
			go(Page::Finish);
		}
		break;
	case Page::VerifyResult:
		if (id == kPrimary) go(Page::Finish);
		if (id == kSecondary && telemetryPath() && refinements_ < kMaxRefinements) {
			link_.setActive(false);
			++refinements_;
			summary_.refinements = refinements_;
			beginRecording();
		}
		if (id == kBack) go(Page::Verify);
		break;
	case Page::Finish:
		if (id == kSecondary && phase_ == 0) {
			filtersReturn_ = Page::Finish;
			go(Page::Filters);
		}
		if (id == kChoice && phase_ == 0) autoActivate_ = !autoActivate_;
		if (id == kPrimary && phase_ == 0) {
			link_.setValue("startup.auto_activate", autoActivate_ ? "1" : "0");
			link_.setValue("startup.wizard_completed", "1");
			link_.sendAction(Action::SaveConfig);
			setPhase(1);
		}
		break;
	case Page::Credits:
		if (id == kPrimary) {
			if (opt_.dashboard) go(Page::Home);
			else close(0);
		}
		break;
	case Page::Problem:
		if (id == kPrimary) {
			summary_.error.clear();
			if (problemRetry_ == Page::Recording) beginRecording();
			else go(problemRetry_);
		}
		break;
	case Page::Closed: break;
	}
	buildView();
}

// ---------------------------------------------------------------- page logic

void WizardCore::tick(double now) {
	now_ = now;
	if (firstTick_ < 0) {
		firstTick_ = now;
		pageStart_ = phaseStart_ = now;
		lastAlive_ = now;
	}
	if (page_ == Page::Closed) {
		buildView();
		return;
	}
	pollDriver();
	if (sender_.busy() && haveStatus_) sender_.feed(status_.rig, now_);
	if (opt_.dashboard && everAlive_ && now_ - lastAlive_ > 10.0) { // SteamVR is gone: the companion goes with it
		close(0);
		buildView();
		return;
	}

	// Losing the driver or the headset in the middle of the flow: stop everything that moves.
	const bool midFlow = page_ != Page::Welcome && page_ != Page::Problem && page_ != Page::Home && page_ != Page::Filters &&
	                     page_ != Page::Credits;
	// (Page::Options is part of the flow: it sits between the motion page and the recording.)
	if (midFlow && now_ - lastAlive_ > 2.5) {
		problem(opt_.openXr ? "The connection to the headset was lost. Is its software still running?" : "The connection to the driver was lost. Is SteamVR still running?", Page::Welcome);
	} else if (midFlow && sender_.busy() && haveStatus_ && !flag(kStatusHmdSeen)) {
		problem("The headset is no longer tracked, so the rig was brought back to rest.", Page::Welcome);
	}

	switch (page_) {
	case Page::Home: tickHome(); break;
	case Page::Filters: tickFilters(); break;
	case Page::Welcome: tickWelcome(); break;
	case Page::Source: tickSource(); break;
	case Page::PhysicalRest: tickPhysicalRest(); break;
	case Page::Probe: tickProbe(); break;
	case Page::Motion:
	case Page::Options: initTestOptions(); break;
	case Page::Recording: tickRecording(); break;
	case Page::ApplyQuestion: tickApply(); break;
	case Page::Verify: tickVerify(); break;
	case Page::Finish: tickFinish(); break;
	default: break;
	}
	if (page_ != Page::Closed) tickMarkerDevice();
	if (opt_.autoMode && page_ != Page::Closed) tickAuto();
	buildView();
}

void WizardCore::tickHome() {
	// Started with --first-run: bring up the wizard by itself, once, if setup was never completed.
	if (opt_.firstRun && !firstRunChecked_ && haveStatus_ && alive_) {
		firstRunChecked_ = true;
		if (!flag(kStatusWizardCompleted)) go(Page::Welcome);
	}
}

// The driver's marker device (RGB arrows): make sure it is visible while the wizard records / shows / checks a
// result, and put it back the way the user had it when the wizard is over.
void WizardCore::tickMarkerDevice() {
	const bool wizardPages = page_ == Page::Recording || page_ == Page::Result || page_ == Page::ApplyQuestion || page_ == Page::Verify ||
	                         page_ == Page::VerifyResult;
	if (wizardPages && telemetryPath()) {
		if (flag(kStatusMarkerDevice) && !flag(kStatusMarkerShown) && now_ - markerSentAt_ > 1.0) {
			markerSentAt_ = now_;
			markerForced_ = true;
			link_.setValue("startup.show_marker", "1");
		}
	} else if (page_ == Page::Home || page_ == Page::Finish || page_ == Page::Credits || page_ == Page::Welcome) {
		restoreMarkerDevice();
	}
}

void WizardCore::restoreMarkerDevice() {
	if (!markerForced_) return;
	markerForced_ = false;
	link_.setValue("startup.show_marker", "0");
}

void WizardCore::sendFilterAxes() {
	const char* axisKeys[6] = {"roll", "pitch", "yaw", "surge", "sway", "heave"};
	for (int i = 0; i < 6; ++i) link_.setValue(std::string("input_stabilizer.") + axisKeys[i], filterAxes_[i] ? "1" : "0");
}

void WizardCore::filterChanged() {
	filterChangedAt_ = now_;
	filterUnsaved_ = true;
}

void WizardCore::tickFilters() {
	// Follow the driver unless the user has just changed something (the status lags a command by a moment).
	if (haveStatus_ && now_ - filterChangedAt_ > 1.0) {
		filterOn_ = flag(kStatusStabilizer);
		filterStrength_ = status_.stabilizerStrength;
		translationStrength_ = status_.translationStrength;
		rotationStrength_ = status_.rotationStrength;
	}
	if (filterUnsaved_ && alive_ && now_ - filterChangedAt_ > 2.0) { // auto-save
		link_.sendAction(Action::SaveConfig);
		filterUnsaved_ = false;
	}
}

void WizardCore::tickWelcome() {
	if (opt_.firstRun && !opt_.force && !opt_.dashboard && haveStatus_ && flag(kStatusWizardCompleted) && phase_ == 0) {
		summary_.finished = true; // nothing to do: set up earlier
		close(0);
		return;
	}
	if (phase_ == 1 && (flag(kStatusWizardCompleted) || inPhase() > 2.0)) {
		if (opt_.dashboard) go(Page::Home);
		else close(0);
		return;
	}
	// Started by the driver and the driver is gone again (SteamVR closed): do not linger on the desktop.
	if (opt_.firstRun && everAlive_ && page_ == Page::Welcome && now_ - lastAlive_ > 10.0) close(1);
}

void WizardCore::tickSource() {
	refreshSources();
	if (phase_ != 1) return;
	const bool accepted = haveStatus_ && status_.trackerType == static_cast<uint32_t>(sourceType_);
	if (sourceType_ == TrackerType::Physical) {
		if (accepted && inPhase() > 0.3) {
			restFailures_ = 0;
			go(Page::PhysicalRest);
		}
		else if (inPhase() > 3.0) problem("The driver did not accept the selection: " + driverMessage(status_), Page::Source);
		return;
	}
	if (accepted && flag(kStatusTrackerConnected)) {
		go(Page::Posture);
	} else if (inPhase() > 4.0) {
		problem(accepted ? fmt("No data is arriving from %s. Make sure its motion compensation output is enabled, then try again.",
		                       sourceName(sourceType_))
		                 : "The driver did not accept the selection: " + driverMessage(status_),
		        Page::Source);
	}
}

void WizardCore::tickPhysicalRest() {
	if (phase_ == 1 && inPhase() > 0.4) {
		const std::string message = driverMessage(status_);
		if (message.rfind("Calibration failed", 0) == 0) {
			++restFailures_;
			restFailure_ = message;
			setPhase(0);
		} else if (flag(kStatusCalibrated)) {
			link_.setActive(true);
			setPhase(2);
		} else if (inPhase() > 3.0) {
			++restFailures_;
			restFailure_ = "The driver did not answer the calibration request";
			setPhase(0);
		}
	} else if (phase_ == 2) {
		if (flag(kStatusActive)) go(Page::Verify);
		else if (inPhase() > 3.0) problem("Motion compensation could not be switched on: " + driverMessage(status_), Page::PhysicalRest);
	}
}

void WizardCore::beginRecording() {
	solveNow_ = false;
	initTestOptions();
	applyTestFilter();
	go(Page::Recording);
}

// Defaults of the test options, once per run of the wizard: the vibration filter is on at 50 % unless the
// user already runs it at a strength of their own.
void WizardCore::initTestOptions() {
	if (optionsInit_ || !haveStatus_) return;
	optionsInit_ = true;
	calFilterOn_ = opt_.filterChoice != 0;
	calFilterStrength_ = 0.5;
	filterChosen_ = opt_.filterChoice >= 0;
	filterNote_.clear();
	if (opt_.filterChoice < 0 && flag(kStatusStabilizer) && status_.stabilizerStrength >= 0.05 && status_.stabilizerStrength <= 0.95) {
		calFilterStrength_ = status_.stabilizerStrength;
		filterChosen_ = true; // a filter the user already runs
	}
}

// After a solve: the driver can hide the filter's delay only inside the rig's own reaction time, which is known
// now. The default filter (50 %) is weakened until its delay fits, or switched off for a rig that reacts as fast
// as it is reported, where any filtering would only make the picture trail the rig. A filter the user chose stays.
void WizardCore::fitDefaultFilter() {
	filterNote_.clear();
	if (filterChosen_ || !optionsInit_ || !telemetryPath()) return;
	const double reaction = status_.autocal.latencyMs;
	double strength = 0.5;
	while (strength >= 0.0999 && filterDelayMs(strength) > reaction) strength -= 0.05;
	const bool on = strength >= 0.0999;
	if (on && std::fabs(strength - 0.5) < 1e-9) {
		if (!calFilterOn_ || std::fabs(calFilterStrength_ - 0.5) > 1e-9) { // a refinement found a slower rig than the first try
			calFilterOn_ = true;
			calFilterStrength_ = 0.5;
			applyTestFilter();
		}
		return;
	}
	filterNote_ = on ? fmt("Vibration filter set to %.0f %% instead of 50 %%: your rig reacts %.0f ms after it is reported, and a stronger "
	                       "filter would make the picture trail it.", strength * 100.0, reaction)
	                 : std::string("Vibration filter switched off: your rig moves as soon as it is reported, so the filter's delay would "
	                               "show as the picture trailing the rig. You can switch it on on the last page.");
	if (on != calFilterOn_ || std::fabs(strength - calFilterStrength_) > 1e-9) {
		calFilterOn_ = on;
		if (on) calFilterStrength_ = strength;
		applyTestFilter();
	}
}

// The filter does nothing to the recording (the solver reads what the motion software reports, unfiltered); it is
// set before the test so that the check afterwards measures the compensation the way it will be used.
void WizardCore::applyTestFilter() {
	if (!optionsInit_ || !telemetryPath()) return;
	if (calFilterOn_) {
		sendFilterAxes(); // the axis choice lives in the wizard: make sure the driver has it
		link_.setValue("input_stabilizer.strength", fmt("%.2f", calFilterStrength_));
	}
	link_.setValue("input_stabilizer.enabled", calFilterOn_ ? "1" : "0");
	summary_.filter = calFilterOn_;
}

SenderConfig WizardCore::senderConfig(bool verification) const {
	SenderConfig config;
	config.protocol = motion_ == 2 ? SenderProtocol::Srs : SenderProtocol::Dirt;
	config.port = opt_.senderPort;
	config.targetDeg = testDeg_;
	config.rateHz = opt_.senderRateHz;
	config.speed = slow_ ? 0.5 : 1.0;
	config.yaw = yaw_ && !opt_.noYawTest;
	config.combinedFirst = verification;
	return config;
}

bool WizardCore::headKnown() const {
	const AutocalStatus& a = status_.autocal;
	return haveStatus_ && !probeUsed_ && autocalState() == AutocalState::Capturing && (a.flags & kAutocalLiveEstimate) != 0 && a.headMotion > 0;
}

void WizardCore::tickRecording() {
	const AutocalStatus& a = status_.autocal;
	if (phase_ == 0) { // wait for a previous run of the sender to finish its ramp-down
		if (!sender_.busy()) setPhase(usingSender() && !opt_.noCountdown ? 4 : 5);
		else if (inPhase() > 6.0) problem("The previous test moves did not stop in time.", Page::Motion);
		return;
	}
	if (phase_ == 4) { // "I'm about to begin moving - 3 ... 2 ... 1": nothing is sent before this has run out
		if (inPhase() >= opt_.countdownSeconds) setPhase(5);
		return;
	}
	if (phase_ == 6) { // "I'm going to slow the moves down": the notice stays up while the rig comes to rest
		if (inPhase() >= opt_.slowNoticeSeconds && !sender_.busy()) setPhase(opt_.noCountdown ? 5 : 4);
		else if (inPhase() > opt_.slowNoticeSeconds + 6.0) problem("The previous test moves did not stop in time.", Page::Motion);
		return;
	}
	if (phase_ == 5) {
		{
			link_.sendAutocal(AutocalCommand::Start);
			if (usingSender()) {
				const SenderConfig config = senderConfig(false);
				std::string error;
				if (!sender_.start(config, &error)) {
					link_.sendAutocal(AutocalCommand::Cancel);
					problem("The test moves could not be started: " + error, Page::Motion);
					return;
				}
			}
			warmup_ = usingSender();
			recordStart_ = now_;
			bothSince_ = -1;
			live_.clear();
			liveSeen_ = settled_ = false;
			headMovingSince_ = -1;
			headMovingSeconds_ = 0;
			lastHeadTick_ = now_;
			setPhase(1);
		}
		return;
	}
	if (phase_ == 1) {
		SenderSnapshot s;
		if (usingSender()) {
			s = sender_.snapshot();
			if (s.state == SenderState::Failed) {
				link_.sendAutocal(AutocalCommand::Cancel);
				problem(s.message, Page::Motion);
				return;
			}
		}
		if (inPhase() > 2.0 && autocalState() != AutocalState::Capturing) {
			problem("The driver did not start recording: " + driverMessage(status_), Page::Motion);
			return;
		}
		if (autocalState() != AutocalState::Capturing) return;
		if (probeUsed_) { // the driver pauses the recording by itself while the probe is not tracked; tell the user after 2 s
			if (probeFresh()) probeLostSince_ = -1;
			else if (probeLostSince_ < 0) probeLostSince_ = now_;
		}
		const bool ready = (a.flags & kAutocalReady) != 0;
		const bool both = (a.flags & kAutocalPitchExcited) && (a.flags & kAutocalRollExcited);
		const double pace = this->pace();
		// The user's own head movement: how long it has been going on (for the page) and how much of it this
		// recording has seen (for slowing the moves down).
		{
			const double step = now_ - lastHeadTick_ > 0.5 ? 0.5 : (now_ - lastHeadTick_ < 0 ? 0.0 : now_ - lastHeadTick_);
			lastHeadTick_ = now_;
			if (!warmup_ && headKnown() && headMm() >= opt_.headMovingMm) {
				if (headMovingSince_ < 0) headMovingSince_ = now_;
				headMovingSeconds_ += step;
			} else {
				headMovingSince_ = -1;
			}
		}
		if (usingSender() && !slow_ && !solveNow_ && headMovingSeconds_ >= opt_.headSlowSeconds) {
			// The head keeps getting thrown about: stop, say what happens next, and start again at half speed.
			stopMotion();
			link_.sendAutocal(AutocalCommand::Cancel);
			slow_ = slowAuto_ = true;
			setPhase(6);
			return;
		}
		bool enough = false;
		if (usingSender()) {
			// The sender starts with tiny moves and grows them slowly. A pivot solved from tiny angles is
			// noise-limited (error ~ noise / angle), so the ramp-up is not used: once the amplitude has
			// settled the recording is started afresh and only full-size moves are solved.
			if (warmup_ && (s.settled || inPhase() > opt_.senderWarmupSeconds * pace) && !solveNow_) {
				warmup_ = false;
				recordStart_ = now_;
				live_.clear();
				liveSeen_ = settled_ = false;
				headMovingSince_ = -1;
				headMovingSeconds_ = 0;
				link_.sendAutocal(AutocalCommand::Start);
				return;
			}
			// (a.duration still shows the discarded warm-up for a moment after the restart)
			const bool fresh = !warmup_ && now_ - recordStart_ > 0.5 && a.duration <= now_ - recordStart_ + 1.0;
			const bool twoAxes = s.responding[0] && s.responding[1];
			if (fresh) trackLiveEstimate();
			// Yaw: the sender tries it after roll and pitch. A rig that has the axis gets it recorded too; the
			// programme is then one block longer, and so are the time limits.
			// The recording has to hold full-size moves of every axis the sender moves. The ramp-up can end in the
			// middle of the programme, and a recording that only caught the first small moves of an axis gives a
			// gain that is mostly noise (it can even come out with the wrong sign).
			auto fullSize = [&](int c) {
				const int dof = s.respondingDof[c] >= 3 && s.respondingDof[c] <= 5 ? s.respondingDof[c] : (c == 2 ? 3 : 4 + c);
				return a.range[dof] >= opt_.senderFullSize * 2.0 * s.responseDeg[c];
			};
			const bool yawOk = s.yawTried && (!s.yawAxis || ((a.flags & kAutocalYawExcited) != 0 && fullSize(2)));
			const double longer = pace * (s.yawAxis || !s.yawTried ? 1.35 : 1.0);
			const bool gate = fresh && ready && twoAxes && both && fullSize(0) && fullSize(1) && yawOk;
			// Main criterion: the driver's running estimate has stopped moving. Fallbacks: fixed times.
			const bool done = liveSeen_ ? (settled_ && a.duration >= opt_.settleMinSeconds * pace) || a.duration >= opt_.settleTimeoutSeconds * longer
			                            : a.duration >= opt_.senderRecordSeconds * longer;
			enough = (gate && done) || (fresh && ready && a.duration >= opt_.recordOneSeconds * longer);
		} else {
			// External motion: wait for decent-size moves on both axes; small ones are accepted after the longer time-out.
			trackLiveEstimate();
			const bool big = a.range[4] >= opt_.goodRangeDeg && a.range[5] >= opt_.goodRangeDeg;
			const bool gate = ready && both && big;
			const bool done = liveSeen_ ? (settled_ && a.duration >= opt_.settleMinSeconds) || a.duration >= opt_.settleTimeoutSeconds
			                            : a.duration >= opt_.recordBothSeconds;
			// Yaw is the second step on a rig that has the axis: the user runs a yaw test after roll and pitch. Wait
			// for it; "Solve now" leaves yaw out.
			if (both && bothSince_ < 0) bothSince_ = now_;
			const bool yawWait = yaw_ && both && !(a.flags & kAutocalYawExcited) && now_ - bothSince_ < opt_.yawWaitSeconds;
			enough = !yawWait && ((gate && done) || (ready && a.duration >= opt_.recordOneSeconds));
		}
		if (enough || (solveNow_ && a.samples > 0)) {
			stopMotion();
			link_.sendAutocal(AutocalCommand::Solve);
			setPhase(2);
		} else if (usingSender() && inPhase() > (opt_.senderWarmupSeconds + opt_.recordOneSeconds * 1.35) * pace + 20.0) {
			// Everything above counts recorded seconds. If the driver stops recording (headset or probe no longer
			// tracked, telemetry gone) that clock stands still - and the wizard must not keep moving the rig.
			link_.sendAutocal(AutocalCommand::Cancel);
			problem("The recording did not get enough usable data in time, so the test moves were stopped. Check that "
			        "the headset (or the controller on the rig) stays tracked and that the motion software is running.",
			        Page::Motion);
		}
		return;
	}
	// phase 2: solving
	const AutocalState state = autocalState();
	if (state == AutocalState::Solved || state == AutocalState::Failed) {
		++attempts_;
		summary_.attempts = attempts_;
		summary_.slow = usingSender() && slow_;
		slowAuto_ = false;
		if (usingSender() && missingAxis(a) >= 0) ++missingAxisRuns_;
		if (state == AutocalState::Failed) {
			const SolveFailure failure = static_cast<SolveFailure>(a.failure);
			const std::string detail = failureDetail(a.failure, a.solveInfo);
			const char* shortText = failure == SolveFailure::TooFewSamples ? "the recording was too short"
			                        : (failure == SolveFailure::NoRigMotion ? "the motion software reported no movement"
			                        : (failure == SolveFailure::NoHeadsetMotion ? "the headset did not move with the rig"
			                                                                    : "the headset did not follow the rig closely enough"));
			failureLog_.push_back(fmt("Attempt %d: %s", attempts_, detail.empty() ? shortText : detail.c_str()));
			summary_.failedAttempts = static_cast<int>(failureLog_.size());
			// The usual cause is the head being moved about by the rig: the next try is gentler.
			if (failure == SolveFailure::Inconsistent && usingSender() && !probeUsed_ && !slow_) slow_ = slowAuto_ = true;
		}
		if (state == AutocalState::Solved) {
			fitDefaultFilter();
			summary_.solved = true;
			summary_.rmsBeforeMm = a.rmsBeforeMm;
			summary_.rmsAfterMm = a.rmsAfterMm;
			summary_.offsetForward = a.offsetForward;
			summary_.offsetDown = a.offsetDown;
			summary_.offsetRight = a.offsetRight;
			summary_.latencyMs = a.latencyMs;
			summary_.probe = probeUsed_;
			summary_.pivotValid = a.pivotValid != 0;
			for (int i = 0; i < 3; ++i) {
				summary_.corWorld[i] = a.cor.p[i];
				summary_.pivotWorld[i] = a.pivotValid ? a.pivotWorld[i] : 0.0;
			}
			summary_.pivotForward = a.pivotForward;
			summary_.pivotDown = a.pivotDown;
			summary_.pivotRight = a.pivotRight;
			for (int i = 0; i < 6; ++i) summary_.gain[i] = a.gain[i];
		}
		go(Page::Result);
	} else if (inPhase() > 10.0) {
		problem("The driver did not answer the solve request: " + driverMessage(status_), Page::Motion);
	}
}

// Follows the driver's running estimate and decides whether it has settled.
void WizardCore::trackLiveEstimate() {
	const AutocalStatus& a = status_.autocal;
	if (!(a.flags & kAutocalLiveEstimate)) return;
	liveSeen_ = true;
	// World-space values: the headset-relative offsets wobble with the head (and, with a controller as the
	// probe, with the rig's tilt), which says nothing about whether the solution has settled.
	const double heading = toEuler(normalize(Quat{a.cor.q[0], a.cor.q[1], a.cor.q[2], a.cor.q[3]})).yaw * kRadToDeg;
	LiveSample sample{now_, {a.cor.p[0] * 100.0, a.cor.p[1] * 100.0, a.cor.p[2] * 100.0, a.pivotValid ? a.pivotWorld[0] * 100.0 : 0.0,
	                         a.pivotValid ? a.pivotWorld[1] * 100.0 : 0.0, a.pivotValid ? a.pivotWorld[2] * 100.0 : 0.0, heading}};
	if (!live_.empty() && std::memcmp(live_.back().value, sample.value, sizeof(sample.value)) == 0) return; // no new update yet
	live_.push_back(sample);
	while (live_.size() > 2 && live_[1].time <= now_ - opt_.settleSeconds) live_.erase(live_.begin()); // keep one sample older than the window
	double spreadCm = 0, spreadDeg = 0;
	for (int i = 0; i < 7; ++i) {
		double lo = sample.value[i], hi = sample.value[i];
		for (const LiveSample& s : live_) {
			lo = std::fmin(lo, s.value[i]);
			hi = std::fmax(hi, s.value[i]);
		}
		if (i < 6) spreadCm = std::fmax(spreadCm, hi - lo);
		else spreadDeg = hi - lo;
	}
	liveSpreadCm_ = spreadCm;
	liveSpreadDeg_ = spreadDeg;
	const bool spansWindow = live_.size() >= 5 && now_ - live_.front().time >= opt_.settleSeconds - 1.0;
	settled_ = spansWindow && spreadCm < opt_.settleCm && spreadDeg < opt_.settleDeg;
}

void WizardCore::tickApply() {
	if (phase_ != 1) return;
	// Applied but not active after a moment (a telemetry gap at that instant): the calibration is in and saved,
	// and the verification step switches compensation on again by itself.
	if (autocalState() == AutocalState::Applied && (flag(kStatusActive) || inPhase() > 2.0)) {
		autoActivate_ = lock_; // sensible default for the finish page: only a fixed pivot is safe to activate unattended
		go(Page::Verify);
	} else if (inPhase() > 4.0) {
		problem("The result could not be applied: " + driverMessage(status_), Page::Result);
	}
}

void WizardCore::tickVerify() {
	const AutocalStatus& a = status_.autocal;
	if (usingSender() && telemetryPath() && phase_ >= 1 && phase_ <= 3) {
		const SenderSnapshot s = sender_.snapshot();
		if (s.state == SenderState::Failed) {
			if (autocalState() == AutocalState::Verifying) link_.sendAutocal(AutocalCommand::VerifyStop);
			problem(s.message, Page::Verify);
			return;
		}
	}
	switch (phase_) {
	case 0: // get the rig moving again
		if (haveStatus_ && !flag(kStatusActive)) link_.setActive(true); // e.g. after the watchdog switched it off
		if (telemetryPath() && usingSender()) {
			if (sender_.busy()) {
				if (inPhase() > 6.0) problem("The previous test moves did not stop in time.", Page::Verify);
				return;
			}
			if (!opt_.noCountdown) { // the rig is at rest and about to be moved again: count down first
				setPhase(5);
				return;
			}
		}
		[[fallthrough]];
	case 6: // start the motion
		if (telemetryPath() && usingSender()) {
			const SenderConfig config = senderConfig(true);
			std::string error;
			if (!sender_.start(config, &error)) {
				problem("The test moves could not be started: " + error, Page::Verify);
				return;
			}
		}
		movementSeen_ = false;
		rigWindowStart_ = -1;
		setPhase(1);
		break;
	case 1: { // wait until the rig is moving (telemetry) so the measurement means something
		bool moving = !telemetryPath();
		if (telemetryPath() && haveStatus_) {
			if (rigWindowStart_ < 0 || now_ - rigWindowStart_ > 3.0) {
				rigWindowStart_ = now_;
				for (int d = 0; d < 3; ++d) rigMin_[d] = rigMax_[d] = status_.rig[3 + d];
			}
			for (int d = 0; d < 3; ++d) {
				const double v = status_.rig[3 + d];
				if (v < rigMin_[d]) rigMin_[d] = v;
				if (v > rigMax_[d]) rigMax_[d] = v;
				if (rigMax_[d] - rigMin_[d] >= 0.5) moving = true;
			}
		}
		if (moving) {
			movementSeen_ = true;
			link_.sendAutocal(AutocalCommand::VerifyStart);
			lastVerifySeconds_ = 0;
			lastVerifyAdvance_ = now_;
			setPhase(2);
		}
		break;
	}
	case 5: // countdown before the wizard moves the rig for the check
		if (inPhase() >= opt_.countdownSeconds) setPhase(6);
		break;
	case 2: // measuring
		if (autocalState() == AutocalState::Verifying && a.verifySeconds > lastVerifySeconds_) {
			lastVerifySeconds_ = a.verifySeconds;
			lastVerifyAdvance_ = now_;
		}
		if (autocalState() == AutocalState::Verifying && a.verifySeconds >= opt_.verifySeconds * pace()) {
			link_.sendAutocal(AutocalCommand::VerifyStop);
			setPhase(3);
		} else if (now_ - lastVerifyAdvance_ > 3.0) {
			if (autocalState() == AutocalState::Verifying) link_.sendAutocal(AutocalCommand::VerifyStop);
			stopMotion();
			if (!telemetryPath()) {
				// The driver measures the residual from rig telemetry ticks; without telemetry there is nothing to show.
				verifySkipped_ = true;
				verifyNote_ = "The automatic check is not available with a tracker on the rig. Drive a little and look "
				              "at the cockpit: it should stay put while the rig moves.";
				go(Page::Finish);
			} else if (!flag(kStatusActive)) {
				problem("Motion compensation switched itself off during the check: " + driverMessage(status_), Page::Verify);
			} else {
				problem("The driver did not deliver a measurement: " + driverMessage(status_), Page::Verify);
			}
		}
		break;
	case 3:
		if (autocalState() == AutocalState::Verified || inPhase() > 2.0) {
			stopMotion();
			summary_.verified = autocalState() == AutocalState::Verified;
			summary_.verifyRmsMm = a.verifyRmsMm;
			summary_.verifyMaxMm = a.verifyMaxMm;
			summary_.verifyRmsDeg = a.verifyRmsDeg;
			summary_.verifyProbeRmsMm = a.verifyProbeSamples > 0 ? a.verifyProbeRmsMm : 0.0;
			summary_.verifyProbeMaxMm = a.verifyProbeSamples > 0 ? a.verifyProbeMaxMm : 0.0;
			summary_.verdict = verdictFor(a.verifyProbeSamples > 0 ? a.verifyProbeRmsMm : a.verifyRmsMm);
			go(Page::VerifyResult);
		}
		break;
	default: break;
	}
}

void WizardCore::tickFinish() {
	if (phase_ != 1) return;
	if (flag(kStatusWizardCompleted) && inPhase() > 0.3) {
		summary_.finished = true;
		summary_.ok = true;
		summary_.error.clear();
		clearProbe(); // later calibrations measure with the headset again unless a controller is chosen again
		go(Page::Credits); // the end card; its button closes (or returns to the dashboard home page)
	} else if (inPhase() > 3.0) {
		problem("The settings could not be saved: " + driverMessage(status_), Page::Finish);
	}
}

// Test mode: press what a user would press.
void WizardCore::tickAuto() {
	auto failAuto = [this](const std::string& why) {
		summary_.error = why;
		close(2);
	};
	if (phase_ != 0 || onPage() < 0.4 || page_ == Page::Recording || page_ == Page::Verify) return;
	switch (page_) {
	case Page::Welcome:
		if (alive_ && flag(kStatusHooked) && flag(kStatusHmdSeen)) click(kPrimary);
		else if (onPage() > 30.0) failAuto("driver not reachable, not hooked or no headset");
		break;
	case Page::Source: {
		for (size_t i = 0; i < sources_.size(); ++i) {
			const bool physical = sources_[i].type == TrackerType::Physical;
			const bool match = opt_.autoSource.empty() ? !physical
			                                           : opt_.autoSource == trackerTypeName(static_cast<uint32_t>(sources_[i].type));
			if (match) {
				click(kChoice + static_cast<int>(i));
				return;
			}
		}
		if (onPage() > 30.0) failAuto("requested source not detected");
		break;
	}
	case Page::PhysicalRest:
		if (onPage() > 20.0) failAuto("calibration with the physical tracker failed: " + driverMessage(status_));
		else click(kPrimary);
		break;
	case Page::Posture: click(kPrimary); break;
	case Page::Probe:
		if (opt_.autoProbe.empty()) {
			click(kSecondary);
		} else if (probeSerial_.empty()) {
			for (size_t i = 0; i < candidates_.size(); ++i)
				if (opt_.autoProbe == "auto" || opt_.autoProbe == candidates_[i].serial) {
					click(kChoice + static_cast<int>(i));
					return;
				}
			if (onPage() > 15.0) failAuto("requested probe device not found");
		} else if (probeFresh() && onPage() > 1.5) {
			click(kPrimary);
		} else if (onPage() > 15.0) {
			failAuto("probe device is not tracking");
		}
		break;
	case Page::Motion:
		if (!autoOptionsSeen_) { // look at the options page once, like a curious user
			autoOptionsSeen_ = true;
			click(kExtra);
		} else {
			click(kChoice + (opt_.autoMotion == "dirt" ? 1 : (opt_.autoMotion == "srs" ? 2 : 0)));
		}
		break;
	case Page::Options: click(kBack); break;
	case Page::Yaw:
		if (yawExplain_) click(kPrimary);
		else click(kChoice + ((opt_.autoYaw < 0 ? motion_ != 0 : opt_.autoYaw > 0) ? 1 : 0));
		break;
	case Page::Safety: click(kPrimary); break;
	case Page::Result:
		if (autocalState() == AutocalState::Solved) click(kPrimary);
		else if (autoRetries_++ < 1) click(kPrimary);
		else failAuto("solve failed: " + describeFailure(static_cast<SolveFailure>(status_.autocal.failure)));
		break;
	case Page::ApplyQuestion: click(opt_.autoLock ? kChoice : kChoice + 1); break;
	case Page::VerifyResult: {
		const AutocalStatus& av = status_.autocal;
		const bool poor = (av.verifyProbeSamples > 0 ? av.verifyProbeRmsMm : av.verifyRmsMm) >= kGoodMm;
		if (poor && telemetryPath() && refinements_ < kMaxRefinements) click(kSecondary);
		else click(kPrimary);
		break;
	}
	case Page::Finish: click(kPrimary); break;
	case Page::Credits: click(kPrimary); break;
	case Page::Problem: failAuto(problemText_); break;
	default: break;
	}
}

MarkerInfo WizardCore::marker() const {
	MarkerInfo m;
	if (!haveStatus_ || page_ == Page::Closed) return m;
	const AutocalStatus& a = status_.autocal;
	const bool resultPages = page_ == Page::Result || page_ == Page::ApplyQuestion || page_ == Page::Verify || page_ == Page::VerifyResult;
	const bool solved = static_cast<uint32_t>(autocalState()) >= static_cast<uint32_t>(AutocalState::Solved) && autocalState() != AutocalState::Failed;
	const bool live = page_ == Page::Recording && phase_ == 1 && !warmup_ && autocalState() == AutocalState::Capturing &&
	                  (a.flags & kAutocalLiveEstimate) != 0;
	// A virtual marker device of another driver ("MotionPoseVirtualController ...") is placed at the reference pose
	// by our driver itself: do not draw a second marker by default (the home-page toggle still works).
	bool otherMarker = false;
	for (const DeviceStatus& d : status_.devices)
		if (d.present && std::strncmp(d.serial, "MotionPoseVirtualController", 27) == 0) otherMarker = true;
	// The driver drives a marker device itself (its RGB arrows are the marker): no overlay triads on top of it.
	if (flag(kStatusMarkerDevice)) return m;
	m.show = page_ == Page::Home ? markerOn_ : (telemetryPath() && !otherMarker && ((resultPages && solved) || live));
	if (!m.show) return m;
	auto copy = [](const PoseStatus& from, double to[7]) {
		for (int i = 0; i < 3; ++i) to[i] = from.p[i];
		for (int i = 0; i < 4; ++i) to[3 + i] = from.q[i];
	};
	if ((resultPages && solved) || live) { // what was just solved (or the running estimate), also before it is applied
		m.haveReference = true;
		copy(a.cor, m.reference);
	} else if (flag(kStatusCalibrated)) {
		m.haveReference = true;
		copy(status_.reference, m.reference);
	}
	if ((solved || live) && a.pivotValid) {
		m.havePivot = true;
		for (int i = 0; i < 3; ++i) m.pivot[i] = a.pivotWorld[i];
	}
	if (flag(kStatusActive) && flag(kStatusCalibrated)) { // the rig's current pose against the reference
		m.haveTracker = true;
		copy(status_.tracker, m.tracker);
	}
	for (int i = 0; i < 3; ++i) m.eye[i] = status_.hmd.p[i];
	return m;
}

// ---------------------------------------------------------------- presentation

void WizardCore::buildView() {
	ViewModel v;
	v.page = page_;
	v.serial = serial_;
	const bool tele = !sourceChosen_ || telemetryPath();
	v.stepCount = tele ? 8 : 5;
	const AutocalStatus& a = status_.autocal;
	auto text = [&v](const std::string& s) { v.intro.push_back(s); };
	auto line = [&v](Line::Kind kind, const std::string& s) { v.lines.push_back({kind, s}); };
	auto button = [&v](int id, const std::string& label, bool primary = false, bool enabled = true, double dwell = 1.5) {
		Button b;
		b.id = id;
		b.label = label;
		b.primary = primary;
		b.enabled = enabled;
		b.dwellSeconds = dwell;
		v.buttons.push_back(b);
	};
	auto choice = [&v](int id, const std::string& title, const std::string& detail) {
		Choice c;
		c.id = id;
		c.title = title;
		c.detail = detail;
		v.choices.push_back(c);
	};

	switch (page_) {
	case Page::Welcome: {
		v.step = 1;
		v.title = "Motion compensation setup";
		text("This takes about two minutes. The rig will make a few small test moves and everything is measured "
		     "automatically - no numbers to type in.");
		text("You can press buttons with the laser pointer, with Enter on the keyboard, or simply by looking at them.");
		const bool driver = alive_;
		line(driver ? Line::Ok : Line::Pending, driver ? (opt_.openXr ? "Motion compensation layer is running" : "Driver is running") : (opt_.openXr ? "Waiting for the headset - switch it on and start its software (OpenXR runtime)" : "Waiting for the driver - start SteamVR"));
		if (driver) {
			const bool enabled = flag(kStatusEnabled);
			if (!enabled) line(Line::Bad, "The driver is switched off in its configuration file (enabled = 0)");
			else line(flag(kStatusHooked) ? Line::Ok : Line::Bad,
			          flag(kStatusHooked) ? (opt_.openXr ? "Connected to the headset's tracking (OpenXR)" : "Connected to SteamVR's tracking") : (opt_.openXr ? "Motion compensation is switched off for this program" : "The driver could not attach to SteamVR - restart SteamVR"));
			line(flag(kStatusHmdSeen) ? Line::Ok : Line::Pending,
			     flag(kStatusHmdSeen) ? "Headset found" : "Waiting for the headset - switch it on and put it on");
		}
		const bool ready = driver && flag(kStatusHooked) && flag(kStatusHmdSeen);
		if (phase_ == 1) v.status = {Line::Text, "Saving..."};
		if (opt_.dashboard) button(kBack, "Back", false, phase_ == 0);
		button(kSecondary, "Skip setup", false, driver && phase_ == 0);
		button(kPrimary, "Start", true, ready && phase_ == 0);
		break;
	}
	case Page::Source: {
		v.step = 2;
		v.title = "How does the rig report its position?";
		if (sources_.empty()) {
			text("Nothing was found yet. This page updates by itself as soon as something appears.");
			line(Line::Bullet, "SimHub: open \"Motion compensation settings\" and switch on \"Enable motion compensation\".");
			line(Line::Bullet, "FlyPT Mover: add the output \"Motion compensation for OVRMC\" and make sure it is running.");
			line(Line::Bullet, "Sim Racing Studio / Yaw VR / Roto VR: start the software and connect the rig.");
			line(Line::Bullet, "Or switch on a Vive / Tundra tracker that is fixed to the moving part of the rig.");
			v.status = {Line::Pending, "Looking for your motion software and trackers..."};
		} else {
			text(sources_.size() > 4 ? "Pick what belongs to your rig."
			                         : "Pick what belongs to your rig. Motion software is the easy choice: it needs no extra hardware.");
			for (size_t i = 0; i < sources_.size() && i < 5; ++i) {
				choice(kChoice + static_cast<int>(i), sources_[i].title, sources_[i].detail);
				v.choices.back().compact = sources_.size() > 3;
			}
			if (phase_ == 1) {
				for (Choice& c : v.choices) c.enabled = false;
				v.status = {Line::Pending, "Checking the connection..."};
			}
		}
		button(kBack, "Back", false, phase_ == 0);
		break;
	}
	case Page::PhysicalRest:
		v.step = 3;
		v.title = "Sit still for a moment";
		text("Sit in the rig as you normally do, with the rig switched on and at rest. Do not move it yet.");
		text("Pressing the button stores the tracker's current position as the rig's resting position.");
		if (phase_ != 0) v.status = {Line::Pending, "Calibrating..."};
		else if (restFailures_ > 0)
			v.status = {Line::Bad, fmt("Attempt %d did not work: %s. Is the tracker switched on and visible?", restFailures_, restFailure_.c_str())};
		button(kBack, "Back", false, phase_ == 0);
		button(kPrimary, "I'm sitting still - calibrate", true, phase_ == 0);
		break;
	case Page::Posture:
		v.step = 3;
		v.title = "Get comfortable";
		text("Sit normally, rest your head against the seat and look straight ahead.");
		text("During the test the rig will tilt a little. Keep your head still against the seat until it is over - "
		     "the screens advance by themselves, you do not have to press anything.");
		button(kBack, "Back");
		button(kPrimary, "I'm ready", true);
		break;
	case Page::Probe: {
		v.step = 3;
		v.title = "Want extra precision? (optional)";
		text("Best: fix a controller or tracker to your headrest for this one test - it comes off again afterwards. On the seat "
		     "is less accurate: it swings less there.");
		text("Next best: your headset. It follows how the rig's motion really reaches your head, if you keep your head still.");
		const bool fresh = probeFresh();
		for (size_t i = 0; i < candidates_.size() && i < 3; ++i) {
			const Candidate& c = candidates_[i];
			const bool selected = c.serial == probeSerial_;
			Choice ch;
			ch.compact = true;
			ch.id = kChoice + static_cast<int>(i);
			ch.title = std::string(c.deviceClass == 2 ? "Controller " : "Tracker ") + c.serial + (selected ? "  (selected)" : "");
			ch.detail = !selected ? "Press to select it. Not sure which one it is? Select it, then pick it up."
			                      : (!fresh ? "Not tracking - make sure it is switched on and the base stations can see it"
			                                : (probeMoving_ ? "Tracking \xE2\x9C\x93 - moving: this is the one in your hand. Put it in its place on the rig."
			                                                : "Tracking \xE2\x9C\x93 - holding still"));
			v.choices.push_back(ch);
		}
		if (candidates_.empty()) v.status = {Line::Pending, "No controller or tracker found. Switch one on, or skip this step."};
		else if (seatMarked_) v.status = {Line::Ok, "Seat base marked. Now put the controller where it will stay during the test."};
		if (!probeSerial_.empty()) {
			Choice mark;
			mark.id = kExtra;
			mark.compact = true;
			mark.enabled = fresh;
			mark.title = seatMarked_ ? "Seat base marked \xE2\x9C\x93 (press to mark again)" : "Mark my seat base (optional check)";
			mark.detail = "Touch the controller to the middle of your seat base, then press. The result is compared with it.";
			v.choices.push_back(mark);
		}
		button(kBack, "Back");
		// Most people have no spare controller: the headset is the highlighted choice until a device has been selected here.
		button(kSecondary, "Use my headset", probeSerial_.empty());
		button(kPrimary, "Use this controller", !probeSerial_.empty(), !probeSerial_.empty() && fresh && !probeMoving_);
		break;
	}
	case Page::Motion:
		v.step = 4;
		v.title = "How should the rig be moved?";
		text("The rig has to tilt left/right and forward/back a few times, a few degrees is enough.");
		choice(kChoice, "I'll start the test in my motion software",
		       "SimHub: \"VR MC Monitor\", press \"Start roll test\", then \"Start pitch test\". Slowly moving the sliders by hand "
		       "works too.");
		choice(kChoice + 1, "Move the rig for me (as DiRT Rally 2.0)",
		       "The wizard pretends to be the game. Select \"DiRT Rally 2.0\" as the game in SimHub or FlyPT Mover first.");
		choice(kChoice + 2, "Move the rig for me (Sim Racing Studio)", "Uses the Sim Racing Studio telemetry API.");
		v.status = {Line::Text, fmt("Test options: vibration filter %s \xC2\xB7 test moves of %.1f\xC2\xB0 at %s speed",
		                            calFilterOn_ ? fmt("on (%.0f %%)", calFilterStrength_ * 100.0).c_str() : "off", testDeg_, slow_ ? "half" : "normal")};
		button(kBack, "Back");
		button(kExtra, "Test options");
		break;
	case Page::Yaw:
		v.step = 4;
		if (!yawExplain_) {
			v.title = "Can your rig turn (yaw)?";
			text("Some rigs turn left and right as well as tilting: a yaw axis, or a traction-loss axis that swings the rear sideways. "
			     "If yours does, yaw is calibrated as a second step after roll and pitch.");
			choice(kChoice, "No - my rig only tilts", "Roll and pitch only. Yaw is left out of the test.");
			choice(kChoice + 1, "Yes - it has a yaw or traction-loss axis", "Next: how to make sure the rig accepts the yaw move.");
			button(kBack, "Back");
		} else if (motion_ == 0) {
			v.title = "Yaw: step 2 of your test";
			text("You run the test in two steps. The page tells you when it is time for the second one.");
			line(Line::Bullet, "Step 1: run your roll and pitch tests as usual.");
			line(Line::Bullet, "Step 2: turn the rig slowly left and right. SimHub's tests cover roll and pitch only: for yaw use its "
			                   "manual control (the simulated state dialog).");
			line(Line::Bullet, "Aim for 3\xC2\xB0 or more of turning, several times. The Yaw row on the page shows what arrives.");
			line(Line::Bullet, "Yaw row stays at \"not yet\" while the rig turns? Then yaw is not in the motion compensation output: "
			                   "check the \"Yaw\" items in SimHub's motion compensation filter settings.");
			v.status = {Line::Text, "The wizard waits a minute for the yaw test. Solve now leaves yaw out."};
			button(kBack, "Back");
			button(kPrimary, "Continue", true);
		} else {
			v.title = "Yaw: get your motion profile ready";
			text("After roll and pitch the wizard slides its pretend car sideways, by up to 10\xC2\xB0. The rig only turns if your motion "
			     "profile uses that.");
			if (motion_ == 1) {
				line(Line::Bullet, "SimHub: in the Motion profile used for DiRT Rally 2.0, enable \"Rear Traction loss to yaw\" (or \"Yaw\") "
				                   "with its Gain above zero. Both only exist if the rig's geometry has a yaw axis.");
				line(Line::Bullet, "The test is about 10\xC2\xB0 of slip. With SimHub's default \"Motion scaling\" (30\xC2\xB0 > 10\xC2\xB0) the rig "
				                   "turns about 3\xC2\xB0: raise the output if the Yaw row stays small.");
				line(Line::Bullet, "Gentle \"Washout\" is fine. We recommend turning it off on those effects for the test (and back on "
				                   "afterwards) if the Yaw row stays small: it pulls the rig back towards centre.");
			} else {
				line(Line::Bullet, "In Sim Racing Studio, open the profile that the telemetry API drives.");
				line(Line::Bullet, "The yaw or traction-loss axis must be switched on, and driven by traction loss (the car's sideways "
				                   "slip / yaw angle) with a gain above zero.");
				line(Line::Bullet, "Loosen limits, dead zones and heavy smoothing on that axis: the test move needs 3\xC2\xB0 or more of travel.");
			}
			line(Line::Bullet, "If the Yaw row ends at \"none found\", go back and choose \"I'll start the test in my motion software\" "
			                   "to run the yaw test yourself.");
			v.status = {Line::Text, "Roll and pitch are measured either way. Yaw is tried three times, then left out."};
			button(kBack, "Back");
			button(kPrimary, "Continue", true);
		}
		break;
	case Page::Options: {
		v.step = 4;
		v.title = "Test options";
		Choice filter;
		filter.id = kChoice;
		filter.compact = true;
		filter.toggle = true;
		filter.checked = calFilterOn_;
		filter.title = calFilterOn_ ? "Vibration filter is ON" : "Vibration filter is OFF";
		filter.detail = "Takes fast shaking (haptic effects, traction loss) out of the rig position before it is used";
		v.choices.push_back(filter);
		Choice slow;
		slow.id = kChoice + 1;
		slow.compact = true;
		slow.toggle = true;
		slow.checked = slow_;
		slow.title = slow_ ? "Test moves at half speed" : "Test moves at normal speed";
		slow.detail = "Half speed takes twice as long, but is gentler if the rig throws your head about";
		v.choices.push_back(slow);
		auto stepper = [&v](int id, const char* label, const std::string& value, double fraction, bool enabled) {
			Stepper st;
			st.minusId = id;
			st.plusId = id + 1;
			st.label = label;
			st.value = value;
			st.fraction = fraction;
			st.enabled = enabled;
			v.steppers.push_back(st);
		};
		stepper(kChoice + 20, "Filter strength", fmt("%.0f %%", calFilterStrength_ * 100.0), calFilterStrength_, calFilterOn_);
		stepper(kChoice + 22, "Size of the test moves", fmt("%.1f\xC2\xB0", testDeg_), (testDeg_ - 2.0) / 4.0, true);
		if (calFilterOn_) {
			v.status = {Line::Text, fmt("The filter delays the rig position by about %.0f ms at this strength. The driver takes that out of "
			                            "your rig's own reaction time where it can.", filterDelayMs(calFilterStrength_))};
			line(Line::Bullet, "Picture trails behind fast rig moves? Lower the strength. Still judders? Raise it.");
		} else {
			v.status = {Line::Text, "Without the filter the picture can judder when haptic effects or traction loss shake the rig."};
		}
		line(Line::Bullet, "The filter does not change the test itself, only what you get afterwards.");
		line(Line::Bullet, "Bigger moves measure more accurately. Size and speed apply when the wizard moves the rig.");
		button(kBack, "Back", true);
		break;
	}
	case Page::Safety:
		v.step = 4;
		v.title = "The rig is about to move";
		text("The wizard will now tilt the rig gently, starting with very small moves and never more than a few degrees.");
		line(Line::Warn, "Make sure nobody and nothing is near the rig, and that you are seated and belted as usual.");
		line(Line::Warn, "Keep your motion software's emergency stop within reach.");
		line(Line::Bullet, "To stop at any time press Esc or close this window: the rig returns smoothly to rest.");
		button(kBack, "Back");
		button(kPrimary, "All clear - start moving", true, true, 3.0);
		break;
	case Page::Recording: {
		v.step = 5;
		const bool warming = phase_ == 1 && usingSender() && warmup_;
		const char* still = probeUsed_ ? "" : " - keep your head still";
		// (with the head-movement bar on the page the reminder is in the title and in that bar)
		const bool headShown = phase_ == 1 && headKnown() && !(usingSender() && (warmup_ || a.duration > now_ - recordStart_ + 1.0));
		const char* rest = probeUsed_ ? " The controller is measuring - you do not need to hold your head still."
		                              : (headShown ? "" : " Rest your head against the seat and keep it still.");
		v.title = phase_ == 2 ? "Working it out..." : std::string(warming ? "Warming up" : "Recording") + still;
		v.handsFree = true;
		const bool pitch = (a.flags & kAutocalPitchExcited) != 0, roll = (a.flags & kAutocalRollExcited) != 0;
		const bool capturing = phase_ == 1 && autocalState() == AutocalState::Capturing;
		const bool stale = usingSender() && !warmup_ && a.duration > now_ - recordStart_ + 1.0; // restart not published yet
		const double duration = capturing && !warming && !stale ? a.duration : 0.0;
		double maxRange = 0;
		for (int d = 3; d < 6; ++d)
			if (capturing && a.range[d] > maxRange) maxRange = a.range[d];
		if (phase_ == 0 || phase_ == 5) {
			text("Getting ready...");
		} else if (phase_ == 6) {
			v.title = "Slowing the test moves down";
			text("Your head has been moving a lot against the seat, so I'm going to slow the rig's test moves down to 50 %.");
			text("The test will take longer, but the moves should be less jerky and easier to sit through. Rest your head against "
			     "the seat - the rig starts again in a moment.");
			v.status = {Line::Pending, sender_.busy() ? "Bringing the rig back to rest..." : "Starting again in a moment..."};
		} else if (phase_ == 4) {
			const int left = static_cast<int>(std::ceil(opt_.countdownSeconds - inPhase()));
			v.title = "The rig is about to move";
			text(slow_ ? "I'm about to begin moving the rig, at half speed. Press Cancel (or Esc) to stop."
			           : "I'm about to begin moving the rig. Press Cancel (or Esc) to stop.");
			v.big = std::to_string(left < 1 ? 1 : left);
		} else if (phase_ == 2) {
			text("Calculating where your rig pivots.");
		} else if (usingSender()) {
			const SenderSnapshot s = sender_.snapshot();
			if (warming) text(std::string("The rig starts with very small moves and slowly makes them bigger. The measurement begins by itself once "
			                  "they are big enough.") + rest);
			else text(std::string(slow_ ? "The rig is doing its test moves by itself, at half speed." : "The rig is doing its test moves by itself.") + rest);
			if (!s.responding[0] && !s.responding[1]) v.status = {Line::Pending, "Starting with very small moves and waiting for the rig to answer..."};
			else if (warming) v.status = {Line::Pending, fmt("Making the moves bigger (%s: %.1f\xC2\xB0 so far)...", s.phase,
			                                                 s.responseDeg[0] > s.responseDeg[1] ? s.responseDeg[0] : s.responseDeg[1])};
			else v.status = {Line::Text, fmt("Measuring - moving: %s", s.phase)};
			// One of the two never answered (the motion profile does not pass that movement on): say so while it happens.
			if (s.gaveUp[0] != s.gaveUp[1])
				v.status = {Line::Warn, fmt("The rig does not answer the %s moves - check your motion profile. The test goes on without %s.",
				                            s.gaveUp[0] ? "roll" : "pitch", s.gaveUp[0] ? "roll" : "pitch")};
		} else if (!pitch && !roll) {
			text(std::string("Start the roll test in your motion software now.") + rest);
			if (inPhase() > 5.0 && a.samples == 0)
				v.status = {Line::Bad, fmt("No data is arriving from %s. Is its motion compensation output still enabled?", sourceName(sourceType_))};
			else if (inPhase() > 20.0 && maxRange < 0.3)
				v.status = {Line::Warn, "The rig has not moved yet. In SimHub open \"VR MC Monitor\" and press \"Start roll test\" - or "
				                        "go back and let the wizard move the rig."};
			else v.status = {Line::Pending, "Waiting for the rig to move..."};
		} else if (roll && !pitch) {
			text(std::string("Roll is recorded. Now run the pitch test.") + rest);
			v.status = {Line::Pending, "Waiting for the pitch test..."};
		} else if (pitch && !roll) {
			text(std::string("Pitch is recorded. Now run the roll test.") + rest);
			v.status = {Line::Pending, "Waiting for the roll test..."};
		} else if (a.range[4] < opt_.goodRangeDeg || a.range[5] < opt_.goodRangeDeg) {
			text(std::string("Both directions are recorded, but the moves are small.") + rest);
			v.status = {Line::Warn, fmt("Bigger moves give a more accurate result: %.0f\xC2\xB0 or more of roll and pitch is ideal. "
			                            "Run the tests again with a larger amplitude, or simply wait - it continues by itself.", opt_.goodRangeDeg)};
		} else if (yaw_ && !(a.flags & kAutocalYawExcited)) {
			const double left = bothSince_ < 0 ? 0.0 : opt_.yawWaitSeconds - (now_ - bothSince_);
			text(std::string("Step 2 of 2: now run the yaw test.") +
			     (left > 0.5 ? fmt(" Solve now leaves yaw out (waiting %.0f s).", left) : std::string()) + rest);
		} else {
			text(std::string(yaw_ ? "Roll, pitch and yaw are recorded. Collecting a little more data."
			                      : "Both directions are recorded. Collecting a little more data.") + rest);
		}
		const bool counting = phase_ == 4 || phase_ == 6;
		const char* names[3] = {"Yaw (turning)", "Roll (left / right tilt)", "Pitch (forward / back tilt)"};
		const uint32_t bits[3] = {kAutocalYawExcited, kAutocalRollExcited, kAutocalPitchExcited};
		for (int order : {2, 1, 0}) {
			if (counting) break;
			if (order == 0 && !yaw_ && !(capturing && a.range[3] >= 0.5)) continue; // no yaw axis: only shown if the rig turns anyway
			Bar b;
			b.label = names[order];
			const double range = capturing ? a.range[3 + order] : 0.0;
			b.value = fmt("%.1f\xC2\xB0", range);
			if (order == 0 && range < 0.5) {
				// A rig with a yaw axis: the row is there from the start, so that nobody has to wonder whether yaw is part of the test.
				const SenderSnapshot s = usingSender() ? sender_.snapshot() : SenderSnapshot{};
				b.value = usingSender() && s.yawTried && !s.yawAxis ? "none found" : "not yet";
			}
			b.fraction = range / 4.0;
			b.done = capturing && (a.flags & bits[order]) != 0;
			v.bars.push_back(b);
		}
		if (probeUsed_ && phase_ == 1) {
			// The controller on the rig measures: the head is free.
			if (probeLostSince_ >= 0 && now_ - probeLostSince_ > 2.0)
				v.status = {Line::Warn, "The controller is not being tracked (hidden from the base stations?). The recording is paused until it is visible again."};
		}
		const bool live = capturing && !warming && !stale && (a.flags & kAutocalLiveEstimate) != 0;
		if (live) {
			// The running estimate, so the user can watch it settle.
			std::string estimate = (a.pivotValid ? "Pivot so far: " + wherePoint(a.pivotDown, a.pivotForward, a.pivotRight)
			                                     : "Reference point so far: " + wherePoint(a.offsetDown, a.offsetForward, a.offsetRight)) + " your headset";
			for (int i = 3; i < 6; ++i)
				if ((a.flags & (1u << (kAutocalGainShift + i))) && a.gain[i] < 0) estimate += fmt(" \xC2\xB7 %s inverted", kDofLower[i]);
			estimate += fmt(" \xC2\xB7 delay %.0f ms", a.latencyMs);
			line(settled_ ? Line::Ok : Line::Pending, estimate);
			if (v.status.text.empty() || v.status.kind == Line::Text || v.status.kind == Line::Pending) {
				const bool excited = pitch && roll && (usingSender() || (a.range[4] >= opt_.goodRangeDeg && a.range[5] >= opt_.goodRangeDeg));
				if (settled_ && excited) v.status = {Line::Ok, "The estimate has settled."};
				else if (settled_) v.status = {Line::Pending, "Settled so far - waiting for the other direction to be recorded..."};
				else if (liveSpreadCm_ >= opt_.settleCm) v.status = {Line::Pending, fmt("Settling... the estimate is still moving by %.1f cm", liveSpreadCm_)};
				else v.status = {Line::Pending, "Settling... checking that the estimate holds still"};
			}
		}
		if (live && headKnown()) {
			// The user's own head movement against the seat, as the driver measures it against the running estimate.
			const double mm = headMm();
			Bar head;
			head.label = "Your own head movement";
			head.value = fmt("%.0f mm - %s", mm, mm < opt_.headSteadyMm ? "still" : (mm < opt_.headMovingMm ? "a little" : "moving"));
			head.fraction = mm / (2.0 * opt_.headMovingMm);
			head.done = mm < opt_.headSteadyMm;
			v.bars.push_back(head);
			if (headMovingSince_ >= 0 && now_ - headMovingSince_ >= opt_.headWarnSeconds)
				v.status = {Line::Warn, fmt("Hold your head still: it is moving about %.0f mm against the seat. Rest it firmly against the "
				                            "headrest - the measurement follows your headset.", mm)};
		}
		Bar travel;
		travel.label = probeUsed_ ? "Controller travel" : "Headset travel";
		travel.value = fmt("%.0f mm", capturing ? a.hmdTravel * 1000.0 : 0.0);
		travel.fraction = capturing ? a.hmdTravel / 0.03 : 0.0;
		travel.done = travel.fraction >= 1.0;
		if (!counting && !(yaw_ && live && headKnown())) v.bars.push_back(travel);
		Bar time;
		const bool smallMoves = !usingSender() && pitch && roll && (a.range[4] < opt_.goodRangeDeg || a.range[5] < opt_.goodRangeDeg);
		const double need = pace() * (liveSeen_ && !smallMoves && pitch && roll ? opt_.settleTimeoutSeconds
		                    : (usingSender() ? opt_.senderRecordSeconds
		                    : (((pitch && roll && !smallMoves) || duration < opt_.recordBothSeconds) ? opt_.recordBothSeconds : opt_.recordOneSeconds)));
		time.label = liveSeen_ ? "Recorded (at most)" : "Recorded";
		time.value = fmt("%.0f s", duration);
		time.fraction = duration / need;
		time.done = duration >= need;
		if (!counting) v.bars.push_back(time);
		v.progress = phase_ == 2 ? 1.0 : duration / need;
		button(kBack, "Cancel", counting, phase_ != 2);
		if (phase_ == 6) v.progress = -1;
		if (!counting) button(kPrimary, "Solve now", true, capturing && ((a.flags & kAutocalReady) != 0 || duration >= 10.0));
		break;
	}
	case Page::Result: {
		v.step = 6;
		// The wizard moved the rig and one of roll / pitch never moved: the motion profile does not pass that movement
		// on. First the profile; if that did not help, the motion software's own tests, which do not go through it.
		const int missing = usingSender() ? missingAxis(a) : -1;
		const auto missingAdvice = [&]() -> std::string {
			const char* axis = missing == 4 ? "roll" : "pitch";
			if (missingAxisRuns_ <= 1)
				return fmt("%s was not measured: the rig did not answer the %s moves. Your motion profile for this game must turn %s "
				           "acceleration into %s - switch that on, then record again.",
				           missing == 4 ? "Roll" : "Pitch", axis, missing == 4 ? "sideways" : "forward / back", axis);
			return fmt("%s was not measured again. Use your motion software's own tests instead: press \"Change how the rig is moved\" "
			           "and choose \"I'll start the test in my motion software\". %s",
			           missing == 4 ? "Roll" : "Pitch",
			           std::string(sourceName(sourceType_)).find("SimHub") != std::string::npos ? "In SimHub: \"VR MC Monitor\", then \"Start roll test\" and \"Start pitch test\"."
			                                             : "Then run its roll test and its pitch test.");
		};
		if (autocalState() == AutocalState::Solved) {
			v.title = "Found it";
			const std::string reference = wherePoint(a.offsetDown, a.offsetForward, a.offsetRight);
			if (a.pivotValid) {
				text("Your rig pivots about a point " + wherePoint(a.pivotDown, a.pivotForward, a.pivotRight) + " your headset.");
				// Motion software that publishes translations together with its rotations (SimHub) describes the
				// movement about a different point; that is what the model uses and nothing to worry about.
				const bool differs = std::fabs(a.offsetDown - a.pivotDown) > 5.0 || std::fabs(a.offsetForward - a.pivotForward) > 5.0 ||
				                     std::fabs(a.offsetRight - a.pivotRight) > 5.0;
				if (differs && !probeUsed_) // (with a controller as the probe the driver's offsets are not headset-relative yet)
					line(Line::Bullet, "Your motion software reports movement relative to a point " + reference +
					                   " your headset - that is normal, and it is what the compensation uses.");
			} else {
				text("Your motion software reports the rig's movement relative to a point " + reference +
				     " your headset. That is what the compensation uses.");
			}
			line(Line::Ok, fmt("Headset movement caused by the rig in this recording: %.1f mm, predicted with compensation: %.1f mm",
			                   a.rmsBeforeMm, a.rmsAfterMm));
			// Rotation only. Translation gains (sway / surge / heave) often cannot be told apart from the rotation when
			// the motion software moves them together with roll and pitch; that is normal and nothing to report.
			for (int i = 3; i < 6; ++i) {
				if (!(a.flags & (1u << (kAutocalGainShift + i)))) continue;
				const double g = a.gain[i], size = std::fabs(g);
				const bool scaled = std::fabs(size - 1.0) > 0.10;
				if (g < 0 && scaled)
					line(Line::Ok, fmt("Your motion software reports %s inverted and %.0f %% %s than the rig really moves - corrected automatically",
					                   kDofLower[i], std::fabs(1.0 / size - 1.0) * 100.0, size < 1.0 ? "larger" : "smaller"));
				else if (g < 0) line(Line::Ok, fmt("Your motion software reports %s inverted - corrected automatically", kDofLower[i]));
				else if (scaled)
					line(Line::Ok, fmt("Your motion software reports %s %.0f %% %s than the rig really moves - corrected automatically", kDofLower[i],
					                   std::fabs(1.0 / size - 1.0) * 100.0, size < 1.0 ? "larger" : "smaller"));
			}
			if (probeUsed_ && a.rmsAfterMm > 3.0)
				line(Line::Warn, fmt("The controller seems to have shifted on the rig during the test (%.0f mm not explained by the rig's movement). "
				                     "Fix it more firmly and record again for the best result.", a.rmsAfterMm));
			if (seatMarked_) {
				// Telemetry reference point (COR of the model) versus the seat base the user marked, in the rig's own axes.
				const Vec3 d{a.cor.p[0] - seat_[0], a.cor.p[1] - seat_[1], a.cor.p[2] - seat_[2]};
				const Vec3 local = rotate(conj(normalize(Quat{a.cor.q[0], a.cor.q[1], a.cor.q[2], a.cor.q[3]})), d);
				const double distance = length(d) * 100.0;
				if (distance <= 15.0)
					line(Line::Ok, fmt("Your motion software's reference point is %.0f cm from the seat base you marked", distance));
				else
					line(Line::Bullet, fmt("For information: your motion software's reference point is %.0f cm from the seat base you marked (%s your mark)",
					                       distance, wherePoint(-local.y * 100.0, -local.z * 100.0, local.x * 100.0).c_str()));
			}
			if (!probeUsed_ && missing != 4) // (without roll the left / right position is not measured: nothing to check)
				line(Line::Bullet, "Left / right check: the reference point is " + lateralWords(a.offsetRight, a.offsetYaw, "you looked during the test"));
			if (a.flags & (kAutocalYawExcited | (1u << (kAutocalGainShift + 3))))
				line(Line::Ok, a.range[3] >= 0.5 ? fmt("Yaw was measured too: the rig turned %.1f\xC2\xB0 in the test", a.range[3])
				                                 : std::string("Yaw was measured too"));
			else if (yaw_ && usingSender())
				line(Line::Warn, "Yaw was not measured: the rig did not turn on the yaw move. Check the yaw axis in your motion profile "
				                 "(Record again > Cancel shows how), or run a yaw test in your motion software.");
			else if (yaw_)
				line(Line::Warn, "Yaw was not measured: the rig did not turn. Press Record again and run the yaw test after roll and pitch.");
			if (missing >= 0) line(Line::Warn, missingAdvice());
			if (!filterNote_.empty()) line(Line::Bullet, filterNote_);
			if (a.latencyMs > 5.0) line(Line::Ok, fmt("The rig reacts %.0f ms after it is reported - the compensation waits for it", a.latencyMs));
			else if (a.latencyMs < -5.0) line(Line::Ok, fmt("The rig position is reported %.0f ms late - the compensation predicts ahead", -a.latencyMs));
			else line(Line::Ok, "No noticeable delay between the report and the rig");
			if (!(a.flags & kAutocalCorRight) && missing != 4) line(Line::Warn, "Left / right position of the pivot could not be measured - record a roll test to pin it down");
			if (!(a.flags & kAutocalCorUp)) line(Line::Warn, "Height of the pivot could not be measured - record a roll or pitch test to pin it down");
			if (!(a.flags & kAutocalCorForward) && missing != 5) line(Line::Warn, "Front / back position of the pivot could not be measured - record a pitch test to pin it down");
			if (missing >= 0) button(kBack, "Change how the rig is moved");
			button(kSecondary, "Record again");
			button(kPrimary, "Apply", true);
		} else {
			const SolveFailure failure = static_cast<SolveFailure>(a.failure);
			v.title = attempts_ > 1 ? fmt("That did not work yet (attempt %d)", attempts_) : std::string("That did not work yet");
			if (probeUsed_ && failure == SolveFailure::Inconsistent)
				text("The controller did not move with the rig closely enough - it probably slid or was not tracked all the time. "
				     "Fix it more firmly where the base stations can see it and record again, or go back and use your headset instead.");
			else text(describeFailure(failure));
			// What exactly was wrong, this time and before: nobody should have to guess after the tenth try.
			const std::string detail = failureDetail(a.failure, a.solveInfo);
			if (!detail.empty()) line(Line::Bad, "Measured: " + detail + ".");
			const size_t earlier = failureLog_.empty() ? 0 : failureLog_.size() - 1; // the last entry is this attempt
			for (size_t i = earlier > 2 ? earlier - 2 : 0; i < earlier && missing < 0; ++i) line(Line::Bullet, failureLog_[i]); // (no room next to the missing-axis advice)
			// One piece of advice, the one that fits best (the page has room for no more).
			if (missing >= 0) line(Line::Warn, missingAdvice());
			if (slowAuto_)
				line(Line::Warn, "The next try moves the rig at half speed. It takes longer, but the moves are gentler and it is easier "
				                 "to keep your head still.");
			else if (failure == SolveFailure::Inconsistent && !probeUsed_ && failureLog_.size() >= 2)
				line(Line::Bullet, "Still not working? A controller fixed to the headrest can do the measuring instead of your head: press "
				                   "\"Change how the rig is moved\", then Back.");
			else if (failure == SolveFailure::Inconsistent && !usingSender() && !probeUsed_)
				line(Line::Bullet, "If the rig throws your head about, run the test more slowly or with smaller moves in your motion software.");
			button(kBack, "Change how the rig is moved");
			button(kPrimary, "Record again", true);
		}
		break;
	}
	case Page::ApplyQuestion:
		v.step = 6;
		v.title = "One question";
		text("Does your play space stay exactly the same between sessions?");
		choice(kChoice, "Yes - I use base stations (Lighthouse)",
		       "Index, Vive, Pimax, Bigscreen Beyond... The pivot is stored as a fixed place in the room.");
		choice(kChoice + 1, "No, or not sure - inside-out tracking",
		       "Quest, Pico, Windows Mixed Reality... The pivot is found again from your head position each time.");
		if (phase_ == 1) {
			for (Choice& c : v.choices) c.enabled = false;
			v.status = {Line::Pending, "Applying..."};
		}
		button(kBack, "Back", false, phase_ == 0);
		break;
	case Page::Verify: {
		v.step = tele ? 7 : 4;
		v.title = "Checking the result";
		v.handsFree = true;
		if (phase_ == 5) {
			const int left = static_cast<int>(std::ceil(opt_.countdownSeconds - inPhase()));
			v.title = "The rig is about to move";
			text("I'm about to begin moving the rig again for the check. Press \"Skip the check\" (or Esc) to stop.");
			v.big = std::to_string(left < 1 ? 1 : left);
		} else if (phase_ <= 1 || phase_ == 6) {
			if (!telemetryPath()) text("Starting the check...");
			else if (usingSender()) text("The rig starts moving again in a moment. Keep your head still against the seat.");
			else text("Start a test move again in your motion software (roll or pitch test). Keep your head still against the seat.");
			v.status = {Line::Pending, telemetryPath() ? "Waiting for the rig to move..." : ""};
		} else {
			text(telemetryPath() ? "Measuring how still the picture stays while the rig moves. Keep your head still."
			                     : "Move the rig now (any test move) and keep your head still against the seat.");
			Bar b;
			b.label = "Measuring";
			b.value = fmt("%.0f s", a.verifySeconds);
			b.fraction = a.verifySeconds / (opt_.verifySeconds * pace());
			b.done = b.fraction >= 1.0;
			v.bars.push_back(b);
			Bar r;
			r.label = "Remaining movement";
			r.value = fmt("%.1f mm", a.verifyRmsMm);
			r.fraction = a.verifyRmsMm / 10.0;
			v.bars.push_back(r);
			v.progress = b.fraction;
		}
		button(kSecondary, "Skip the check");
		break;
	}
	case Page::VerifyResult: {
		v.step = tele ? 7 : 4;
		double rigRange = 0;
		for (int d = 3; d < 6; ++d)
			if (a.verifyRigRange[d] > rigRange) rigRange = a.verifyRigRange[d];
		const bool moved = !telemetryPath() || rigRange >= kMinVerifyRigDeg;
		const bool canRefine = telemetryPath() && refinements_ < kMaxRefinements;
		// With a controller on the rig the driver also measures what is left of the RIG's movement on that
		// rigid controller: the true compensation error. The headset figure additionally contains the
		// user's own movement in the seat, which is meant to stay.
		const bool probeJudged = a.verifyProbeSamples > 0;
		const double judged = probeJudged ? a.verifyProbeRmsMm : a.verifyRmsMm;
		const std::string numbers = probeJudged ? fmt("Rig motion left over: %.1f mm on average (%.1f mm at most) while the rig moved %.1f\xC2\xB0 - %s.",
		                                              a.verifyProbeRmsMm, a.verifyProbeMaxMm, rigRange, verdictFor(judged)) :
			telemetryPath() ? fmt("While the rig moved %.1f\xC2\xB0, your view moved %.1f mm on average (%.1f mm at most) and turned %.2f\xC2\xB0. "
			                      "This includes any movement of your own head in the seat.",
			                      rigRange, a.verifyRmsMm, a.verifyMaxMm, a.verifyRmsDeg)
			                : fmt("During the check your view moved %.1f mm on average (%.1f mm at most) and turned %.2f\xC2\xB0. "
			                      "(This only means something if the rig was moving.)", a.verifyRmsMm, a.verifyMaxMm, a.verifyRmsDeg);
		if (!moved) {
			v.title = "The rig hardly moved";
			text(fmt("The rig only moved %.1f\xC2\xB0 during the check, which is too little to judge the result.", rigRange));
			text("Start a roll or pitch test and check again.");
			button(kPrimary, "Finish anyway");
			button(kBack, "Check again", true);
		} else if (judged < kGoodMm) {
			v.title = judged < kExcellentMm ? "Excellent - rock solid" : "Good";
			text(numbers);
			if (probeJudged)
				line(Line::Bullet, fmt("Your head moved %.1f mm relative to the seat during the test - that is your own movement and is meant to stay.",
				                       a.verifyRmsMm));
			text(judged < kExcellentMm ? (probeJudged ? "The compensation follows your rig as closely as can be measured."
			                                          : "That is as steady as a headset on a seated person gets.")
			                                  : "That is a good result. You can refine it with another recording if you like.");
			button(kBack, "Check again");
			if (canRefine) button(kSecondary, "Refine");
			button(kPrimary, "Finish", true);
		} else {
			v.title = "Not quite there yet";
			text(numbers);
			if (refinements_ > 0 && canRefine) line(Line::Bullet, fmt("Refined %d of %d times so far.", refinements_, kMaxRefinements));
			if (flag(kStatusStabilizer) && status_.latencyMs < filterDelayMs(status_.stabilizerStrength))
				line(Line::Bullet, fmt("The vibration filter (%.0f %%) adds a delay that your rig's reaction time does not cover; part of what "
				                       "is left is that. A lower strength on the last page gives a steadier picture on smooth moves.",
				                       status_.stabilizerStrength * 100.0));
			text(canRefine ? "Another recording usually improves this. Keep your head resting firmly against the seat."
			               : (telemetryPath() ? "It was refined three times already. Check that your head rests firmly against the seat, or fine-tune in the control panel."
			                                  : "Check that the tracker is fixed rigidly to the moving part of the rig and that your head rests against the seat."));
			button(kPrimary, "Keep it anyway", !canRefine);
			if (canRefine) button(kSecondary, "Refine", true);
		}
		break;
	}
	case Page::Finish:
		v.step = v.stepCount;
		v.title = "All set";
		text(verifySkipped_ && verifyNote_.empty() ? "Motion compensation is set up and switched on."
		                                           : (verifyNote_.empty() ? "Motion compensation is set up, checked and switched on." : verifyNote_));
		{
			Choice c;
			c.id = kChoice;
			c.title = opt_.openXr ? "Switch on automatically when a game starts" : "Switch on automatically when SteamVR starts";
			c.detail = autoActivate_ ? "On - compensation starts by itself a few seconds after the headset is found"
			                         : "Off - you switch it on with CTRL + INS when you are seated";
			c.toggle = true;
			c.checked = autoActivate_;
			c.enabled = phase_ == 0;
			v.choices.push_back(c);
		}
		line(Line::Bullet, "CTRL + INS switches motion compensation on and off");
		line(Line::Bullet, "CTRL + DEL re-centres it (press it sitting normally, rig at rest)");
		line(Line::Bullet, "Fine-tuning and this wizard are available in the control panel (ovrmc-panel)");
		line(Line::Bullet, "Using monitors instead of VR? Run ovrmc-screen - it reuses this calibration.");
		if (phase_ == 1) v.status = {Line::Pending, "Saving..."};
		line(Line::Bullet, flag(kStatusStabilizer)
		                       ? fmt("Vibration filter: on (%.0f %%). Picture trails behind fast rig moves? Lower it. Still judders when "
		                             "haptic effects fire (e.g. traction loss)? Raise it.", status_.stabilizerStrength * 100.0)
		                       : std::string("Vibration filter: off. Picture judders when haptic effects fire (e.g. traction loss)? Switch it on."));
		button(kSecondary, "Vibration filter", false, phase_ == 0);
		button(kPrimary, "Save and close", true, phase_ == 0);
		break;
	case Page::Credits:
		v.step = v.stepCount;
		v.title = "Made by Silyn";
		text("Special thanks to the original projects:");
		line(Line::Bullet, "OpenVR-MotionCompensation - the openvrmc project and its contributors");
		line(Line::Bullet, "OpenXR-MotionCompensation - Sebastian Veith (BuzzteeBear)");
		line(Line::Bullet, "opentrack - Stanislaw Halik and contributors");
		line(Line::Text, "If you appreciated this app, please consider a donation to www.ablegamers.org or "
		                 "www.specialeffect.org.uk to help more people play video games!");
		button(kPrimary, "Close", true);
		break;
	case Page::Home: {
		v.title = "Motion compensation";
		const bool driver = alive_;
		const bool active = flag(kStatusActive);
		if (!driver) {
			line(Line::Pending, opt_.openXr ? "Waiting for the headset - is its software running?" : "Waiting for the driver - is SteamVR running?");
		} else {
			const TrackerType type = static_cast<TrackerType>(status_.trackerType);
			if (!flag(kStatusHooked)) line(Line::Bad, "The driver could not attach to SteamVR - restart SteamVR");
			else if (!flag(kStatusTrackerConnected)) line(Line::Warn, fmt("Driver is running, but no rig position is arriving from: %s", sourceName(type)));
			else line(Line::Ok, fmt("Driver is running \xC2\xB7 rig position from: %s \xC2\xB7 %s", sourceName(type),
			                        flag(kStatusCalibrated) ? "calibrated" : "not calibrated yet"));
			if (!flag(kStatusWizardCompleted)) line(Line::Warn, "Setup has not been completed - run it once for an accurate result");
			if (autocalState() == AutocalState::Verified && a.verifyRmsMm > 0)
				line(Line::Bullet, fmt("Last check: view moved %.1f mm on average while the rig moved (%s)", a.verifyRmsMm, verdictFor(a.verifyRmsMm)));
			const std::string message = driverMessage(status_);
			if (!message.empty()) v.status = {Line::Text, message};
		}
		Choice toggle;
		toggle.id = kChoice;
		toggle.title = active ? "Motion compensation is ON" : "Motion compensation is OFF";
		toggle.detail = active ? "Press to switch it off" : "Press to switch it on (sit normally, rig at rest)";
		toggle.toggle = true;
		toggle.checked = active;
		toggle.enabled = driver;
		toggle.compact = true;
		v.choices.push_back(toggle);
		choice(kChoice + 1, "Re-centre", "Sit normally with the rig at rest, then press: takes this as the rig's resting position");
		v.choices.back().enabled = driver;
		v.choices.back().compact = true;

		{
			Choice marker;
			marker.id = kChoice + 3;
			marker.title = "Show pivot marker (RGB arrows)";
			marker.detail = "Shows the reference point as red / green / blue arrows in the headset";
			marker.toggle = true;
			marker.compact = true;
			marker.checked = flag(kStatusMarkerDevice) ? flag(kStatusMarkerShown) : markerOn_;
			v.choices.push_back(marker);
		}
		if (driver && flag(kStatusCalibrated) && static_cast<TrackerType>(status_.trackerType) != TrackerType::Physical)
			line(Line::Bullet, "Reference point: " + lateralWords(status_.offsetRight, status_.offsetYaw, "you looked when it was calibrated"));
		button(kChoice + 4, flag(kStatusStabilizer) ? fmt("Vibration filter: on (%.2f)", status_.stabilizerStrength) : std::string("Vibration filter: off"), false, driver);
		button(kChoice + 2, "Run setup again");
		button(kSecondary, "Quit");
		break;
	}
	case Page::Filters: {
		v.title = "Vibration filter";
		v.status = {Line::Text, "Smooths fast vibrations in what your motion software reports (e.g. haptic effects) before they reach "
		                        "the compensation. More strength = smoother but slightly later."};
		Choice toggle;
		toggle.id = kChoice;
		toggle.compact = true;
		toggle.toggle = true;
		toggle.checked = filterOn_;
		toggle.enabled = alive_;
		toggle.title = filterOn_ ? "Vibration filter is ON" : "Vibration filter is OFF";
		toggle.detail = filterUnsaved_ ? "Changes apply at once and are saved in a moment" : "Changes apply at once";
		v.choices.push_back(toggle);
		auto stepper = [&v, this](int id, const char* label, double value) {
			Stepper s;
			s.minusId = id;
			s.plusId = id + 1;
			s.label = label;
			s.value = fmt("%.2f", value);
			s.fraction = value;
			s.enabled = alive_;
			v.steppers.push_back(s);
		};
		stepper(kChoice + 20, "Strength", filterStrength_);
		const char* axes[6] = {"Roll", "Pitch", "Yaw", "Surge", "Sway", "Heave"};
		for (int i = 0; i < 6; ++i) v.chips.push_back({kChoice + 10 + i, axes[i], filterAxes_[i], alive_});
		const bool traction = !filterAxes_[0] && !filterAxes_[1] && filterAxes_[2] && !filterAxes_[3] && filterAxes_[4] && !filterAxes_[5];
		bool all = true;
		for (bool on : filterAxes_) all = all && on;
		v.chips.push_back({kChoice + 16, "Traction loss (yaw + sway)", traction, alive_});
		v.chips.push_back({kChoice + 17, "All axes", all, alive_});
		if (filterOn_ && !filterAdvanced_) {
			const double delay = filterDelayMs(filterStrength_), covered = haveStatus_ && status_.latencyMs > 0 ? status_.latencyMs : 0.0;
			line(Line::Bullet, delay <= covered
			                       ? fmt("Delay at this strength: about %.0f ms. Your rig reacts %.0f ms after it is reported, so the driver can "
			                             "take all of it out: no extra lag.", delay, covered)
			                       : fmt("Delay at this strength: about %.0f ms, of which the driver can take out %.0f ms (your rig's own reaction "
			                             "time). The rest shows as the picture trailing fast moves - lower the strength if you see that.", delay, covered));
		}
		if (filterAdvanced_) {
			stepper(kChoice + 22, "Position smoothing", translationStrength_);
			stepper(kChoice + 24, "Rotation smoothing", rotationStrength_);
			line(Line::Bullet, "General smoothing of the rig position. The automatic calibration sets both to 0 for motion-software "
			                   "sources, where they are not needed.");
		}
		button(kBack, "Back");
		button(kExtra, filterAdvanced_ ? "Hide advanced" : "Advanced");
		button(kPrimary, filterUnsaved_ ? "Save" : "Saved", true, alive_ && filterUnsaved_);
		break;
	}
	case Page::Problem:
		v.title = "Something needs your attention";
		text(problemText_);
		button(kClose, "Close");
		button(kPrimary, "Try again", true);
		break;
	case Page::Closed:
		v.title = "Closing";
		text(sender_.busy() ? "Bringing the rig back to rest..." : "Goodbye.");
		break;
	}
	view_ = std::move(v);
}

std::string WizardCore::reportLine() const {
	const WizardSummary& s = summary_;
	std::string error = s.error;
	for (char& c : error)
		if (c == '"' || c == '\n' || c == '\r') c = '\'';
	return fmt("WIZARD_RESULT ok=%d rmsBeforeMm=%.3f rmsAfterMm=%.3f verifyRmsMm=%.3f corOffset=%.2f,%.2f,%.2f latencyMs=%.1f "
	           "gains=%.4f,%.4f,%.4f,%.4f,%.4f,%.4f source=%s solved=%d verified=%d verifyMaxMm=%.3f verifyRmsDeg=%.4f "
	           "refinements=%d verdict=\"%s\" pivot=%.2f,%.2f,%.2f pivotValid=%d probe=%d verifyProbeRmsMm=%.3f verifyProbeMaxMm=%.3f corWorld=%.4f,%.4f,%.4f pivotWorld=%.4f,%.4f,%.4f attempts=%d failedAttempts=%d slow=%d filter=%d error=\"%s\"",
	           s.ok ? 1 : 0, s.rmsBeforeMm, s.rmsAfterMm, s.verifyRmsMm, s.offsetForward, s.offsetDown, s.offsetRight, s.latencyMs,
	           s.gain[0], s.gain[1], s.gain[2], s.gain[3], s.gain[4], s.gain[5], s.source.empty() ? "none" : s.source.c_str(),
	           s.solved ? 1 : 0, s.verified ? 1 : 0, s.verifyMaxMm, s.verifyRmsDeg, s.refinements, s.verdict.c_str(), s.pivotForward, s.pivotDown,
	           s.pivotRight, s.pivotValid ? 1 : 0, s.probe ? 1 : 0, s.verifyProbeRmsMm, s.verifyProbeMaxMm, s.corWorld[0], s.corWorld[1],
	           s.corWorld[2], s.pivotWorld[0], s.pivotWorld[1], s.pivotWorld[2], s.attempts, s.failedAttempts, s.slow ? 1 : 0, s.filter ? 1 : 0,
	           error.c_str());
}

} // namespace ovrmc::wizard
