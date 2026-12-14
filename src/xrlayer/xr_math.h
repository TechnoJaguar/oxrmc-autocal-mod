// Conversions between OpenXR poses and the engine's types, and the application of a correction to
// poses expressed in an application's reference space. Pure functions, unit tested.
//
// The engine works in ONE tracking space, the layer's own ("L": STAGE, or LOCAL where the runtime
// has no stage). An application locates things in spaces of its own ("B"). With T_BL = pose of L
// in B, the correction expressed in B is
//     Delta_B = T_BL * Delta * T_BL^-1
// and, exactly as in the SteamVR driver, it is left-multiplied onto the pose of every compensated
// device. Before a frame goes to the runtime the same correction is taken out again
// (xrEndFrame), because the runtime's reprojection needs the poses the headset really had.
#pragma once
#include <openxr/openxr.h>

#include "../core/compensator.h"

namespace ovrmc::xr {

inline Pose toPose(const XrPosef& p) {
	return {{p.position.x, p.position.y, p.position.z},
	        normalize(Quat{p.orientation.w, p.orientation.x, p.orientation.y, p.orientation.z})};
}

inline XrPosef fromPose(const Pose& p) {
	XrPosef out;
	out.position = {static_cast<float>(p.p.x), static_cast<float>(p.p.y), static_cast<float>(p.p.z)};
	out.orientation = {static_cast<float>(p.q.x), static_cast<float>(p.q.y), static_cast<float>(p.q.z), static_cast<float>(p.q.w)};
	return out;
}

inline bool usable(const XrPosef& p) {
	const Quat q{p.orientation.w, p.orientation.x, p.orientation.y, p.orientation.z};
	return isFinite(q) && dot(q, q) > 0.25 && isFinite(Vec3{p.position.x, p.position.y, p.position.z});
}

// The correction as seen from a space B, given the pose of the layer's space in B.
inline Pose deltaInBase(const Pose& baseFromLayer, const Pose& delta) {
	Pose d = compose(compose(baseFromLayer, delta), inverse(baseFromLayer));
	d.q = normalize(d.q);
	return d;
}

// A compensated device located in B: pose' = Delta_B * pose.
inline XrPosef compensate(const Pose& deltaBase, const XrPosef& pose) { return fromPose(compose(deltaBase, toPose(pose))); }

// The way back, for poses an application submits with a frame: pose = Delta_B^-1 * pose'.
inline XrPosef restore(const Pose& deltaBase, const XrPosef& pose) { return fromPose(compose(inverse(deltaBase), toPose(pose))); }

// A world-fixed space located in a compensated device's space (the inverse query):
// pose' = pose * Delta_W^-1, with Delta_W the correction expressed in the located space.
inline XrPosef compensateInverse(const Pose& deltaLocated, const XrPosef& pose) {
	return fromPose(compose(toPose(pose), inverse(deltaLocated)));
}

// Velocities of a compensated device, both expressed in B (as OpenXR reports them). The rig's own
// motion at the device is removed, so an application's (or engine's) prediction does not put it back:
//   v' = R_delta (v - (curVel + curAngVel x (p - curPos))),   w' = R_delta (w - curAngVel)
// `rawPoseInBase` is the device's uncompensated pose.
inline void compensateVelocity(const Pose& baseFromLayer, const Correction& c, const Pose& rawPoseInBase, bool zero, XrVector3f* linear,
                               XrVector3f* angular) {
	const Quat toLayer = conj(baseFromLayer.q);
	const Quat back = normalize(baseFromLayer.q * c.delta.q);
	if (linear) {
		Vec3 v;
		if (!zero) {
			const Vec3 pLayer = transform(inverse(baseFromLayer), rawPoseInBase.p);
			const Vec3 rig = c.curVel + cross(c.curAngVel, pLayer - c.curPos);
			v = rotate(back, rotate(toLayer, Vec3{linear->x, linear->y, linear->z}) - rig);
		}
		*linear = {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
	}
	if (angular) {
		Vec3 w;
		if (!zero) w = rotate(back, rotate(toLayer, Vec3{angular->x, angular->y, angular->z}) - c.curAngVel);
		*angular = {static_cast<float>(w.x), static_cast<float>(w.y), static_cast<float>(w.z)};
	}
}

} // namespace ovrmc::xr
