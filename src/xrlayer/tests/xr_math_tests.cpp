// Unit tests of xr_math.h: the correction expressed in an application's space, the way back at
// xrEndFrame, the inverse query and the velocity correction.
#include <cmath>
#include <cstdio>

#include "../xr_math.h"

using namespace ovrmc;
using namespace ovrmc::xr;

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
	std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok) ++g_failures;
}
double distance(const Pose& a, const Pose& b) { return length(a.p - b.p) + length(logRot(a.q * conj(b.q))); }
Pose make(double x, double y, double z, double yaw, double pitch, double roll) {
	return {{x, y, z}, fromEuler({pitch * kDegToRad, yaw * kDegToRad, roll * kDegToRad})};
}
} // namespace

int main() {
	// The rig: reference (rest) pose and where it is now, in the layer's space L.
	const Pose ref = make(0.2, 0.4, -0.1, 20, 0, 0);
	const Pose cur = compose(ref, make(0.01, -0.02, 0.015, 1, 4, -3));
	const Pose delta = compose(ref, inverse(cur));
	// A head riding on the rig.
	const Pose mount = make(0.05, 0.8, -0.2, 5, -10, 2);
	const Pose headRest = compose(ref, mount), headNow = compose(cur, mount);
	// The application's space B, somewhere else in the room.
	const Pose layerFromBase = make(1.0, 0.1, 0.5, 30, 0, 0);
	const Pose baseFromLayer = inverse(layerFromBase);

	const Pose deltaB = deltaInBase(baseFromLayer, delta);
	const XrPosef rawB = fromPose(compose(baseFromLayer, headNow));
	const XrPosef compB = compensate(deltaB, rawB);
	check(distance(toPose(compB), compose(baseFromLayer, headRest)) < 1e-5, "compensated head in B is the head at rest");
	check(distance(toPose(restore(deltaB, compB)), toPose(rawB)) < 1e-5, "restore undoes compensate");

	// Inverse query: B located in the head's space.
	const XrPosef baseInHead = fromPose(inverse(toPose(rawB)));
	check(distance(toPose(compensateInverse(deltaB, baseInHead)), inverse(toPose(compB))) < 1e-5,
	      "inverse query is the inverse of the compensated pose");

	// Identity base: Delta_B is Delta.
	check(distance(deltaInBase(Pose{}, delta), delta) < 1e-9, "identity base keeps the correction");

	// Velocity: a head that only moves with the rig has no velocity left.
	const Vec3 rigVel{0.05, -0.02, 0.01}, rigAngVel{0.1, 0.3, -0.2}; // of `cur`, in L
	const Vec3 headVel = rigVel + cross(rigAngVel, headNow.p - cur.p);
	Correction c;
	c.delta = delta;
	c.curPos = cur.p;
	c.curVel = rigVel;
	c.curAngVel = rigAngVel;
	const Vec3 vB = rotate(baseFromLayer.q, headVel), wB = rotate(baseFromLayer.q, rigAngVel);
	XrVector3f lin{static_cast<float>(vB.x), static_cast<float>(vB.y), static_cast<float>(vB.z)};
	XrVector3f ang{static_cast<float>(wB.x), static_cast<float>(wB.y), static_cast<float>(wB.z)};
	compensateVelocity(baseFromLayer, c, toPose(rawB), false, &lin, &ang);
	check(std::fabs(lin.x) + std::fabs(lin.y) + std::fabs(lin.z) < 1e-5, "rig-only linear velocity is removed");
	check(std::fabs(ang.x) + std::fabs(ang.y) + std::fabs(ang.z) < 1e-5, "rig-only angular velocity is removed");

	// The head's own movement survives, turned into the compensated frame.
	const Vec3 own{0.3, 0.0, -0.1};
	const Vec3 v2 = rotate(baseFromLayer.q, headVel + own);
	lin = {static_cast<float>(v2.x), static_cast<float>(v2.y), static_cast<float>(v2.z)};
	compensateVelocity(baseFromLayer, c, toPose(rawB), false, &lin, nullptr);
	const Vec3 expect = rotate(deltaB.q, rotate(baseFromLayer.q, own));
	check(length(Vec3{lin.x, lin.y, lin.z} - expect) < 1e-5, "own head velocity is kept, rotated with the correction");

	lin = {1, 2, 3};
	ang = {1, 2, 3};
	compensateVelocity(baseFromLayer, c, toPose(rawB), true, &lin, &ang);
	check(lin.x == 0 && lin.y == 0 && lin.z == 0 && ang.x == 0 && ang.y == 0 && ang.z == 0, "zero_velocities zeroes both");

	XrPosef bad{};
	check(!usable(bad), "an all-zero quaternion is not usable");
	check(usable(rawB), "a normal pose is usable");

	std::printf("%s\n", g_failures ? "FAILED" : "ALL PASSED");
	return g_failures ? 1 : 0;
}
