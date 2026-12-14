// Parts of this file are a port of source code of OpenXR-MotionCompensation
// (https://github.com/BuzzteeBear/OpenXR-MotionCompensation), Copyright (c) 2022 Sebastian Veith, published under
// the GNU LGPL 2.1 and used here under the GNU GPL 3 as that licence permits. See THIRD-PARTY-NOTICES.md.
#include "modifier.h"

// Convention note: OXRMC's Pose::Multiply(a, b) applies a first, then b, i.e. compose(b, a) here.
// XMQuaternionMultiply(q1, q2) is the Hamilton product q2 * q1, and
// XMQuaternionRotationRollPitchYaw(pitch, yaw, roll) equals fromEuler({pitch, yaw, roll}).

namespace ovrmc {

Pose modifyTrackerPose(const Pose& cur, const Pose& ref, const Quat& fwd, const Dof& f) {
	const bool rot = modifierScalesRotation(f), trans = modifierScalesTranslation(f);
	if (!rot && !trans) return cur;

	const Pose fwdToStage{{}, fwd};
	const Pose stageToFwd = inverse(fwdToStage);
	Pose curFwd = compose(stageToFwd, cur);
	const Pose refFwd = compose(stageToFwd, ref);

	if (rot) {
		Euler e = toEuler(curFwd.q * conj(refFwd.q));
		e.pitch *= f[kPitch];
		e.yaw *= f[kYaw];
		e.roll *= f[kRoll];
		curFwd.q = fromEuler(e) * refFwd.q;
	}
	if (trans) {
		const Vec3 t = curFwd.p - refFwd.p;
		curFwd.p = refFwd.p + Vec3{t.x * f[kSway], t.y * f[kHeave], t.z * f[kSurge]};
	}
	Pose out = compose(fwdToStage, curFwd);
	out.q = normalize(out.q);
	return out;
}

Pose modifyHmdDelta(const Pose& delta, const Pose& hmdWorld, const Quat& fwd, const Dof& f) {
	const bool rot = modifierScalesRotation(f), trans = modifierScalesTranslation(f);
	if (!rot && !trans) return delta;

	const Pose fwdToStage{{}, fwd};
	const Pose stageToFwd = inverse(fwdToStage);
	const Pose deltaFwd = compose(stageToFwd, compose(delta, fwdToStage));
	const Pose poseFwd = compose(stageToFwd, hmdWorld);
	Pose compFwd = compose(deltaFwd, poseFwd);

	if (rot) {
		Euler e = toEuler(conj(deltaFwd.q));
		e.pitch *= f[kPitch];
		e.yaw *= f[kYaw];
		e.roll *= f[kRoll];
		compFwd.q = conj(fromEuler(e)) * poseFwd.q;
	}
	if (trans) {
		const Vec3 t = compFwd.p - poseFwd.p;
		compFwd.p = poseFwd.p + Vec3{t.x * f[kSway], t.y * f[kHeave], t.z * f[kSurge]};
	}
	const Pose newDeltaFwd = compose(compFwd, inverse(poseFwd));
	Pose out = compose(fwdToStage, compose(newDeltaFwd, stageToFwd));
	out.q = normalize(out.q);
	return out;
}

} // namespace ovrmc
