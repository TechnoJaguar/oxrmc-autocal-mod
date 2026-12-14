// Parts of this file are a port of source code of OpenXR-MotionCompensation
// (https://github.com/BuzzteeBear/OpenXR-MotionCompensation), Copyright (c) 2022 Sebastian Veith, published under
// the GNU LGPL 2.1 and used here under the GNU GPL 3 as that licence permits. See THIRD-PARTY-NOTICES.md.
#include "compensator.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include "filters.h"
#include "glitch.h"
#include "modifier.h"
#include "stabilizer.h"
#include "virtual_tracker.h"

namespace ovrmc {

namespace {

constexpr double kMaxExtrapolation = 0.05; // s
constexpr double kStaleAfter = 0.1;        // s without samples before velocities are dropped
constexpr bool kOxrmcLiteralPitchRollOrder = false; // see computeCor()
constexpr double kClockRestart = 1.0;      // s; a sample this much older than the last one restarts the pipeline

bool validPose(Pose& p) {
	if (!isFinite(p.p) || !isFinite(p.q)) return false;
	const double n = dot(p.q, p.q);
	if (!(n > 1e-12)) return false;
	p.q = normalize(p.q);
	return true;
}

bool validKinematics(Kinematics& k) {
	return validPose(k.pose) && isFinite(k.vel) && isFinite(k.angVel) && std::isfinite(k.time);
}

Quat rotY(double rad) { return fromAxisAngle({0, 1, 0}, rad); }

// Port of OXRMC VirtualTracker::GetForwardView() + ApplyOffsets(): the centre-of-rotation pose
// derived from the HMD pose, the configured offsets and (optionally) the current rig telemetry.
// OXRMC's Pose::Multiply(a, b) is compose(b, a); XMQuaternionMultiply(a, b) is b * a.
Pose computeCor(TrackerType type, const Pose& hmd, const Dof& dof, const TrackerSettings& ts) {
	const Vec3 configTranslation{ts.offsetRight / 100.0, -ts.offsetDown / 100.0, -ts.offsetForward / 100.0};
	const double offsetYaw = ts.offsetYaw * kDegToRad;
	Pose view = hmd;

	if (!ts.nonNeutralCalibration) {
		view.q = yawOnly(view.q);
		view = compose(view, Pose{configTranslation, rotY(offsetYaw)});
	} else {
		auto rigOf = [type](Dof d) { return VirtualTracker::rigPose(type, d, 0.0); };
		Quat trackerYaw = rigOf({0, 0, 0, dof[kYaw], 0, 0}).q;
		const Quat trackerRoll = rigOf({0, 0, 0, 0, dof[kRoll], 0}).q;
		const Quat trackerPitch = rigOf({0, 0, 0, 0, 0, dof[kPitch]}).q;
		// OXRMC literally computes XMQuaternionMultiply(pitch, roll) = roll * pitch (pitch applied
		// first), which contradicts its own DataToPose() (Ry * Rx * Rz, roll applied first) and puts
		// the COR off by ~pitch*roll radians when both are non-zero. We use the order that matches
		// rigPose(), which makes the calibration exact; the yaw-transfer code below then is a no-op.
		Quat trackerPitchRoll = kOxrmcLiteralPitchRollOrder ? normalize(trackerRoll * trackerPitch)
		                                                    : normalize(trackerPitch * trackerRoll);
		const Vec3 trackerTranslation = rigOf({dof[kSway], dof[kSurge], dof[kHeave], 0, 0, 0}).p;

		const Euler viewAngles = toEuler(view.q);
		const Euler trackerAngles = toEuler(trackerPitchRoll);

		// transfer the yaw component from pitch/roll to yaw to eliminate the positional offset
		trackerPitchRoll = fromEuler({trackerAngles.pitch, 0, trackerAngles.roll});
		trackerYaw = normalize(rotY(trackerAngles.yaw) * trackerYaw);

		// offset the yaw angle of the view to account for the local pitch deviation of the hmd pose
		const double yawCorrection = std::fabs(trackerAngles.pitch) > 1e-3
			? trackerAngles.yaw * (trackerAngles.pitch - viewAngles.pitch) / trackerAngles.pitch
			: 0.0;
		const Quat viewYawCorrected = rotY(viewAngles.yaw + yawCorrection);

		// rig offsets in local space, rotated from local tracker space into 'fwd' space
		const Pose viewLocal{configTranslation - trackerTranslation, rotY(offsetYaw)};
		Pose viewGlobal = compose(Pose{{}, trackerPitchRoll}, viewLocal);
		// apply the yaw rotation without changing the position vector
		viewGlobal.q = normalize(conj(trackerYaw) * viewGlobal.q);
		// rotate according to the hmd yaw angle (including position) and add the view translation
		view = compose(Pose{view.p, viewYawCorrected}, viewGlobal);
	}
	// leveled orientation (parallel to the floor)
	view.q = yawOnly(view.q);
	return view;
}

} // namespace

struct Compensator::Impl {
	mutable std::mutex mtx;

	GeneralSettings general;
	TrackerSettings tracker;
	FilterSettings filter;
	StabilizerSettings stabCfg;
	ModifierSettings modCfg;
	std::atomic<bool> hmdModifierActive{false};

	// inputs
	bool haveHmd = false;
	Kinematics hmd;
	bool haveRaw = false;
	Kinematics raw;          // latest valid physical sample, untouched
	bool haveDof = false;
	Dof dof{};               // latest valid telemetry, untouched
	double dofTime = 0;
	double lastRefTime = 0;

	// calibration
	bool calibrated = false;
	bool active = false;
	Pose ref;
	Quat fwd;                // forward frame (yaw only)
	Pose stabF, stabG;       // chart used to express a physical tracker pose as a Dof

	// Cur
	bool haveCur = false;
	Pose cur;
	Vec3 vel, angVel;
	double curTime = 0;

	// pipeline state
	GlitchAbsorber glitch;
	Stabilizer stab;
	bool seeded = false;
	double lastFilterTime = 0;
	TranslationFilter tf;
	RotationFilter rf;

	// virtual tracker velocity estimation (finite differences between telemetry changes)
	bool haveAnchor = false;
	Dof anchorDof{};
	Pose anchorPose;
	double anchorTime = 0;
	Vec3 rawVel, rawAngVel;

	bool isVirtual() const { return tracker.type != TrackerType::Physical; }

	void resetPipeline() {
		glitch.reset();
		stab.reset();
		seeded = false;
		haveAnchor = false;
		rawVel = {};
		rawAngVel = {};
		haveCur = false;
		vel = {};
		angVel = {};
	}

	Dof poseToDof(const Pose& pose) const {
		const Pose rel = compose(inverse(stabF), compose(pose, stabG));
		const Euler e = toEuler(rel.q);
		Dof d{};
		d[kSway] = rel.p.x * -1000.0;
		d[kSurge] = rel.p.z * 1000.0;
		d[kHeave] = rel.p.y * 1000.0;
		d[kYaw] = e.yaw * kRadToDeg;
		d[kRoll] = e.roll * kRadToDeg;
		d[kPitch] = e.pitch * kRadToDeg;
		return d;
	}

	Pose dofToPose(const Dof& d) const {
		Pose rel;
		rel.q = fromEuler({d[kPitch] * kDegToRad, d[kYaw] * kDegToRad, d[kRoll] * kDegToRad});
		rel.p = {d[kSway] / -1000.0, d[kHeave] / 1000.0, d[kSurge] / 1000.0};
		Pose out = compose(compose(stabF, rel), inverse(stabG));
		out.q = normalize(out.q);
		return out;
	}

	// Translation + rotation filters, tracker-stage modifier, store Cur.
	void runFilters(const Pose& in, const Vec3& inVel, const Vec3& inAngVel, double time) {
		if (!seeded || time < lastFilterTime - kClockRestart) {
			tf.reset(in.p);
			rf.reset(in.q);
			vel = inVel;
			angVel = inAngVel;
			seeded = true;
		} else {
			const double dt = std::clamp(time - lastFilterTime, 0.0, kMaxFilterDt);
			const Vec3 ta = translationAlpha(filter.translationStrength, filter.verticalFactor, dt);
			const double ra = filterAlpha(filter.rotationStrength, dt);
			tf.apply(in.p, ta);
			rf.apply(in.q, ra);
			vel = lerpPerAxis(vel, inVel, ta);
			angVel = lerp(angVel, inAngVel, ra);
		}
		lastFilterTime = time;
		Pose out{tf.output(), normalize(rf.output())};
		if (calibrated && modCfg.enabled) out = modifyTrackerPose(out, ref, fwd, modCfg.tracker);
		cur = out;
		curTime = time;
		haveCur = true;
	}

	void pipelinePhysical(const Kinematics& k) {
		const Kinematics g = glitch.process(k);
		Pose p = g.pose;
		if (calibrated && stabCfg.enabled) p = dofToPose(stab.process(poseToDof(p), k.time));
		runFilters(p, g.vel, g.angVel, k.time);
	}

	void pipelineVirtual(const Dof& in, double time) {
		if (!calibrated) return;
		const Dof d = stabCfg.enabled ? stab.process(in, time) : in;
		Pose p = compose(ref, VirtualTracker::rigPose(tracker.type, d, tracker.constantPitch));
		p.q = normalize(p.q);

		if (!haveAnchor || time < anchorTime - kClockRestart) {
			haveAnchor = true;
			anchorDof = d;
			anchorPose = p;
			anchorTime = time;
			rawVel = {};
			rawAngVel = {};
		} else if (d != anchorDof) {
			const double dt = time - anchorTime;
			if (dt > 1e-6) {
				rawVel = (p.p - anchorPose.p) * (1.0 / dt);
				rawAngVel = logRot(p.q * conj(anchorPose.q)) * (1.0 / dt);
				anchorDof = d;
				anchorPose = p;
				anchorTime = time;
			}
		} else if (time - anchorTime > kStaleAfter) {
			rawVel = {};
			rawAngVel = {};
		}
		runFilters(p, rawVel, rawAngVel, time);
	}
};

Compensator::Compensator() : impl_(std::make_unique<Impl>()) { configure(Settings{}); }
Compensator::~Compensator() = default;

void Compensator::configure(const Settings& settings) {
	Impl& s = *impl_;
	std::lock_guard lock(s.mtx);
	const bool typeChanged = settings.tracker.type != s.tracker.type;
	const bool stabToggled = settings.stabilizer.enabled != s.stabCfg.enabled;

	s.general = settings.general;
	s.tracker = settings.tracker;
	s.filter = settings.filter;
	s.stabCfg = settings.stabilizer;
	s.modCfg = settings.modifier;

	auto unit = [](double v) { return std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0; };
	s.filter.translationStrength = unit(s.filter.translationStrength);
	s.filter.rotationStrength = unit(s.filter.rotationStrength);
	if (!std::isfinite(s.filter.verticalFactor)) s.filter.verticalFactor = 1.0;
	s.filter.translationOrder = std::clamp(s.filter.translationOrder, 1, 3);
	s.filter.rotationOrder = std::clamp(s.filter.rotationOrder, 1, 3);
	for (int i = 0; i < kDofCount; ++i) {
		if (!std::isfinite(s.modCfg.tracker[i])) s.modCfg.tracker[i] = 1.0;
		if (!std::isfinite(s.modCfg.hmd[i])) s.modCfg.hmd[i] = 1.0;
	}

	// filter state survives; an order change collapses the stages onto the current output
	s.tf.setOrder(s.filter.translationOrder);
	s.rf.setOrder(s.filter.rotationOrder);
	s.stab.configure(s.stabCfg.strength, s.stabCfg.factor);
	if (stabToggled) s.stab.reset();
	s.hmdModifierActive.store(s.modCfg.enabled &&
	                          (modifierScalesRotation(s.modCfg.hmd) || modifierScalesTranslation(s.modCfg.hmd)),
	                          std::memory_order_relaxed);

	if (typeChanged) {
		s.calibrated = false;
		s.active = false;
		s.haveRaw = false;
		s.haveDof = false;
		s.lastRefTime = 0;
		s.resetPipeline();
	}
}

void Compensator::noteHmd(const Kinematics& hmdWorld) {
	Kinematics k = hmdWorld;
	if (!validPose(k.pose)) return;
	Impl& s = *impl_;
	std::lock_guard lock(s.mtx);
	s.hmd = k;
	s.haveHmd = true;
}

void Compensator::updatePhysical(const Kinematics& trackerWorld) {
	Kinematics k = trackerWorld;
	if (!validKinematics(k)) return;
	Impl& s = *impl_;
	std::lock_guard lock(s.mtx);
	if (s.isVirtual()) return;
	if (s.haveRaw && k.time < s.raw.time) {
		if (k.time > s.raw.time - kClockRestart) return; // out of order
		s.resetPipeline();                                // clock restarted
	}
	s.raw = k;
	s.haveRaw = true;
	s.lastRefTime = k.time;
	s.pipelinePhysical(k);
}

void Compensator::updateVirtual(const Dof& rig, double time) {
	if (!std::isfinite(time)) return;
	for (double v : rig) if (!std::isfinite(v)) return;
	Impl& s = *impl_;
	std::lock_guard lock(s.mtx);
	if (!s.isVirtual()) return;
	if (s.haveDof && time < s.dofTime) {
		if (time > s.dofTime - kClockRestart) return;
		s.resetPipeline();
	}
	s.dof = rig;
	s.dofTime = time;
	s.haveDof = true;
	s.lastRefTime = time;
	s.pipelineVirtual(rig, time);
}

CalibrationResult Compensator::calibrate() {
	Impl& s = *impl_;
	std::lock_guard lock(s.mtx);
	const bool virt = s.isVirtual();
	Pose newRef;
	Quat newFwd;
	if (s.tracker.loadRefPoseFromFile) {
		const Pose& saved = s.tracker.savedRef;
		const double n = std::sqrt(dot(saved.q, saved.q));
		if (!isFinite(saved.p) || !std::isfinite(n) || std::fabs(n - 1.0) > 1e-3) return CalibrationResult::NoSavedPose;
		newRef = {saved.p, normalize(saved.q)};
		if (virt) newFwd = yawOnly(newRef.q);
		else if (s.haveHmd) newFwd = yawOnly(s.hmd.pose.q);
		else if (s.haveRaw) newFwd = yawOnly(s.raw.pose.q);
		else newFwd = yawOnly(newRef.q);
	} else if (!virt) {
		if (!s.haveRaw) return CalibrationResult::NoTrackerPose;
		newRef = s.raw.pose;
		newFwd = yawOnly(s.haveHmd ? s.hmd.pose.q : s.raw.pose.q);
	} else {
		if (!s.haveHmd) return CalibrationResult::NoHmdPose;
		newRef = computeCor(s.tracker.type, s.hmd.pose, s.haveDof ? s.dof : Dof{}, s.tracker);
		newFwd = newRef.q;
	}

	s.ref = newRef;
	s.fwd = newFwd;
	s.stabF = {newRef.p, newFwd};
	s.stabG = {{}, normalize(conj(newRef.q) * newFwd)};
	s.calibrated = true;

	// re-seed everything from the latest sample so there is no transient
	s.resetPipeline();
	if (!virt && s.haveRaw) s.pipelinePhysical(s.raw);
	if (virt && s.haveDof) s.pipelineVirtual(s.dof, s.dofTime);
	return CalibrationResult::Ok;
}

void Compensator::invalidateCalibration() {
	Impl& s = *impl_;
	std::lock_guard lock(s.mtx);
	s.calibrated = false;
	s.active = false;
}

bool Compensator::calibrated() const {
	std::lock_guard lock(impl_->mtx);
	return impl_->calibrated;
}

void Compensator::setActive(bool active) {
	Impl& s = *impl_;
	std::lock_guard lock(s.mtx);
	if (active && !s.calibrated) return;
	s.active = active;
}

bool Compensator::active() const {
	std::lock_guard lock(impl_->mtx);
	return impl_->active;
}

void Compensator::adjustReference(const Vec3& localTranslation, double yaw) {
	if (!isFinite(localTranslation) || !std::isfinite(yaw)) return;
	Impl& s = *impl_;
	std::lock_guard lock(s.mtx);
	if (!s.calibrated) return;
	Pose newRef = compose(s.ref, Pose{localTranslation, rotY(yaw)});
	newRef.q = normalize(newRef.q);
	if (s.isVirtual()) {
		// Cur = Ref * rig follows the reference: move all pose state rigidly by newRef * Ref^-1
		Pose t = compose(newRef, inverse(s.ref));
		t.q = normalize(t.q);
		s.tf.transformBy(t);
		s.rf.transformBy(t.q);
		s.cur = compose(t, s.cur);
		s.cur.q = normalize(s.cur.q);
		s.vel = rotate(t.q, s.vel);
		s.angVel = rotate(t.q, s.angVel);
		s.anchorPose = compose(t, s.anchorPose);
		s.rawVel = rotate(t.q, s.rawVel);
		s.rawAngVel = rotate(t.q, s.rawAngVel);
		s.fwd = yawOnly(newRef.q);
	}
	s.ref = newRef;
}

Pose Compensator::referencePose() const {
	std::lock_guard lock(impl_->mtx);
	return impl_->calibrated ? impl_->ref : Pose{};
}

Pose Compensator::trackerPose() const {
	std::lock_guard lock(impl_->mtx);
	return impl_->haveCur ? impl_->cur : Pose{};
}

bool Compensator::hmdPose(Pose& out) const {
	std::lock_guard lock(impl_->mtx);
	if (!impl_->haveHmd) return false;
	out = impl_->hmd.pose;
	return true;
}

double Compensator::lastReferenceTime() const {
	std::lock_guard lock(impl_->mtx);
	return impl_->lastRefTime;
}

bool Compensator::correction(double time, Correction& out) const {
	const Impl& s = *impl_;
	Pose cur, ref;
	Vec3 vel, angVel;
	double curTime;
	bool align, rotation;
	{
		std::lock_guard lock(s.mtx);
		if (!s.active || !s.calibrated || !s.haveCur) return false;
		cur = s.cur;
		ref = s.ref;
		vel = s.vel;
		angVel = s.angVel;
		curTime = s.curTime;
		align = s.general.alignTimestamps;
		rotation = s.general.compensateRotation;
	}

	double dt = time - curTime;
	if (!std::isfinite(dt)) dt = 0;
	if (dt > kStaleAfter) {
		// reference dropout: hold the last pose, it is no longer moving as far as we know.
		// Keep the extrapolation that was in effect just before going stale so the pose does not snap back.
		if (align) {
			cur.p += vel * kMaxExtrapolation;
			cur.q = normalize(expRot(angVel * kMaxExtrapolation) * cur.q);
		}
		vel = {};
		angVel = {};
	} else if (align) {
		dt = std::clamp(dt, -kMaxExtrapolation, kMaxExtrapolation);
		cur.p += vel * dt;
		cur.q = normalize(expRot(angVel * dt) * cur.q);
	}

	out.curPos = cur.p;
	out.curVel = vel;
	if (rotation) {
		out.delta = compose(ref, inverse(cur));
		out.curAngVel = angVel;
	} else {
		out.delta = {ref.p - cur.p, Quat{}};
		out.curAngVel = {};
	}
	return true;
}

void Compensator::modifyForHmd(Correction& correction, const Pose& hmdWorld) const {
	const Impl& s = *impl_;
	if (!s.hmdModifierActive.load(std::memory_order_relaxed)) return;
	Quat fwd;
	Dof factor;
	{
		std::lock_guard lock(s.mtx);
		if (!s.modCfg.enabled || !s.calibrated) return;
		fwd = s.fwd;
		factor = s.modCfg.hmd;
	}
	Pose hmd = hmdWorld;
	if (!validPose(hmd)) return;
	correction.delta = modifyHmdDelta(correction.delta, hmd, fwd, factor);
}

} // namespace ovrmc
