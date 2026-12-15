// Spline, model and filter tests (pure math).
#include "test_util.h"

#include <algorithm>
#include <random>
#include <vector>

#include "../../core/compensator.h"
#include "../../core/virtual_tracker.h"
#include "../filters.h"
#include "../model.h"
#include "../profile.h"
#include "../spline.h"

using namespace ovrmc;
using namespace ovrmc::screen;

namespace {

// ============================================================ spline

// Independent reference: uniform Catmull-Rom through `pts` (already including the origin / dead-zone
// start), end points duplicated, evaluated at abscissa X by bisection on x(t).
double catmull(double p0, double p1, double p2, double p3, double t) {
	return 0.5 * ((2 * p1) + (-p0 + p2) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (-p0 + 3 * p1 - 3 * p2 + p3) * t * t * t);
}

double referenceCurve(const std::vector<SplinePoint>& pts, double X) {
	const int n = static_cast<int>(pts.size());
	auto at = [&](int i) -> SplinePoint {
		if (i < 0) return {0, 0};
		if (i >= n) return pts[static_cast<size_t>(n - 1)];
		return pts[static_cast<size_t>(i)];
	};
	if (X >= pts.back().x) return pts.back().y;
	for (int i = 0; i + 1 < n; ++i) {
		if (X < at(i).x || X > at(i + 1).x) continue;
		const SplinePoint a = at(i - 1), b = at(i), c = at(i + 1), d = at(i + 2);
		double lo = 0, hi = 1;
		for (int it = 0; it < 200; ++it) {
			const double mid = 0.5 * (lo + hi);
			if (catmull(a.x, b.x, c.x, d.x, mid) < X) lo = mid;
			else hi = mid;
		}
		return catmull(a.y, b.y, c.y, d.y, 0.5 * (lo + hi));
	}
	return 0;
}

} // namespace

void testSpline() {
	std::printf("spline\n");
	{ // default: straight line 0 -> (max input, max output), odd, flat beyond
		const Spline rot({}, 180, 180);
		const Spline pos({}, 75, 75);
		double worst = 0;
		for (double x = -180; x <= 180; x += 0.37) worst = std::max(worst, std::fabs(rot.value(x) - x));
		for (double x = -75; x <= 75; x += 0.11) worst = std::max(worst, std::fabs(pos.value(x) - x));
		std::printf("  default linear: max |f(x) - x| = %.3g\n", worst);
		CHECK(worst < 1e-9);
		CHECK_NEAR(rot.value(250), 180, 1e-9);
		CHECK_NEAR(rot.value(-250), -180, 1e-9);
		CHECK_NEAR(rot.maxInput(), 180, 0);
		CHECK_NEAR(pos.maxOutput(), 75, 0);
		// a profile's default axes are exactly this
		const Profile p;
		for (int i = 0; i < 6; ++i) {
			const AxisSettings& a = p.axes[static_cast<size_t>(i)];
			CHECK(a.points.empty() && a.maxInput == a.maxOutput);
			const Spline s(a.points, a.maxInput, a.maxOutput);
			CHECK_NEAR(s.value(7.25), 7.25, 1e-9);
			CHECK_NEAR(s.value(-0.013), -0.013, 1e-9);
		}
		// opentrack's own translation default (30 -> 75) is a gain of 2.5; ours must not be that
		CHECK_NEAR(Spline({}, 30, 75).value(10), 25.0, 1e-9);
	}
	{ // one point: line from the origin through it, flat afterwards
		// setting the same curve again is a no-op, a different one still takes effect
		{
			Spline same({{10, 5}, {20, 40}}, 30, 75);
			const double before = same.value(15);
			same.set({{20, 40}, {10, 5}}, 30, 75); // same points, other order
			CHECK(same.value(15) == before);
			same.set({{10, 5}, {20, 20}}, 30, 75);
			CHECK(same.value(15) != before);
			same.set({{10, 5}, {20, 20}}, 30, 40); // only the clamp changed
			CHECK(same.maxOutput() == 40);
		}
		const Spline s({{20, 40}}, 30, 75);
		CHECK_NEAR(s.value(10), 20, 1e-9);
		CHECK_NEAR(s.value(5), 10, 1e-9);
		CHECK_NEAR(s.value(20), 40, 1e-9);
		CHECK_NEAR(s.value(25), 40, 1e-9); // flat tail
		CHECK_NEAR(s.value(1e6), 40, 1e-9);
		CHECK_NEAR(s.value(-10), -20, 1e-9);
	}
	{ // several points: against Catmull-Rom evaluated directly
		const std::vector<SplinePoint> pts{{10, 5}, {20, 30}, {30, 35}};
		const Spline s(pts, 30, 75);
		const std::vector<SplinePoint> ref{{0, 0}, {10, 5}, {20, 30}, {30, 35}};
		double worst = 0;
		for (double x = 0; x <= 30; x += 0.0731) worst = std::max(worst, std::fabs(s.value(x) - referenceCurve(ref, x)));
		std::printf("  3-point curve vs direct Catmull-Rom: max error %.3g\n", worst);
		CHECK(worst < 1e-4);
		CHECK_NEAR(s.value(10), 5, 1e-6);
		CHECK_NEAR(s.value(20), 30, 1e-6);
		CHECK_NEAR(s.value(30), 35, 1e-6);
		// hand value: segment (10,5)-(20,30) with neighbours (0,0) and (30,35); x(t) is linear here
		// (equidistant x), so x = 15 is t = 0.5:
		// y = 0.5*(2*5 + (30-0)*0.5 + (0-25+120-35)*0.25 + (0+15-90+35)*0.125) = 17.5
		CHECK_NEAR(s.value(15), 17.5, 1e-5);
		// odd symmetry
		for (double x = 0; x <= 40; x += 0.9) CHECK_NEAR(s.value(-x), -s.value(x), 1e-12);
		// continuity of a fine monotone input sweep
		double prev = s.value(-36), jump = 0;
		for (double x = -36; x <= 36; x += 0.001) {
			const double y = s.value(x);
			jump = std::max(jump, std::fabs(y - prev));
			prev = y;
		}
		std::printf("  sweep -36..36 step 0.001: largest output step %.4g\n", jump);
		CHECK(jump < 0.01); // the slope of this curve stays below 4
	}
	{ // dead zone: leading points with y = 0
		const std::vector<SplinePoint> pts{{5, 0}, {30, 30}};
		const Spline s(pts, 30, 180);
		for (double x = 0; x <= 4.99; x += 0.25) CHECK_NEAR(s.value(x), 0, 1e-12);
		CHECK_NEAR(s.value(-3), 0, 1e-12);
		CHECK_NEAR(s.value(30), 30, 1e-6);
		double prev = 0;
		bool monotone = true;
		for (double x = 5; x <= 30; x += 0.01) {
			const double y = s.value(x);
			if (y < prev - 1e-9) monotone = false;
			prev = y;
		}
		CHECK(monotone);
		double worst = 0;
		for (double x = 5.01; x <= 30; x += 0.0517) worst = std::max(worst, std::fabs(s.value(x) - referenceCurve(pts, x)));
		std::printf("  dead-zone curve vs direct Catmull-Rom: max error %.3g\n", worst);
		CHECK(worst < 1e-3);
		CHECK(s.value(6) > 0);
	}
	{ // flat tail of a multi-point curve that ends before max input
		const Spline s({{10, 10}, {20, 15}}, 30, 75);
		CHECK_NEAR(s.value(20), 15, 1e-6);
		CHECK_NEAR(s.value(25), 15, 1e-6);
		CHECK_NEAR(s.value(1000), 15, 1e-6);
		CHECK_NEAR(s.value(-29), -15, 1e-6);
	}
	{ // clamp at max output
		const Spline s({{10, 100}}, 30, 90);
		CHECK_NEAR(s.value(5), 50, 1e-9);
		CHECK_NEAR(s.value(9.5), 90, 1e-9);
		CHECK_NEAR(s.value(10), 90, 1e-9);
		CHECK_NEAR(s.value(-30), -90, 1e-9);
		const Spline c({{10, 30}, {20, 170}, {30, 60}}, 30, 90);
		double top = 0;
		for (double x = 0; x <= 40; x += 0.01) top = std::max(top, c.value(x));
		CHECK_NEAR(top, 90, 1e-9);
	}
	{ // points beyond max input are ignored; editing API
		Spline s({{10, 10}, {50, 60}}, 30, 75);
		CHECK_NEAR(s.value(10), 10, 1e-9);
		CHECK_NEAR(s.value(29), 10, 1e-9);
		s.clear();
		s.addPoint({20, 10});
		s.addPoint({10, 2});
		CHECK(s.points().size() == 2 && s.points()[0].x == 10);
		s.movePoint(0, {12, 3});
		CHECK_NEAR(s.value(12), 3, 1e-6);
		s.removePoint(0);
		CHECK(s.points().size() == 1);
		CHECK_NEAR(s.value(10), 5, 1e-9);
		// overlapping points collapse instead of producing a singular segment
		Spline o({{10, 10}, {10, 10}, {20, 20}}, 30, 75);
		CHECK(o.points().size() == 2);
		CHECK(std::isfinite(o.value(15)));
		CHECK_NEAR(Spline({}, 30, 75).value(std::nan("")), 0, 0);
	}
	{ // asymmetric: a separate curve for negative input (through the model's axis chain)
		Profile p;
		AxisSettings& a = p.axes[kYawAxis];
		a.maxInput = 30;
		a.maxOutput = 180;
		a.points = {{30, 30}};
		a.pointsAlt = {{30, 60}};
		a.asymmetric = true;
		Model m;
		m.configure(p);
		// FlyPT yaw telemetry y -> rig Ry(y) -> head yaw output +y
		CHECK_NEAR(m.step(TrackerType::FlyPt, Dof{0, 0, 0, 10, 0, 0}, 0.004).output[kYawAxis], 10, 1e-6);
		CHECK_NEAR(m.step(TrackerType::FlyPt, Dof{0, 0, 0, -10, 0, 0}, 0.004).output[kYawAxis], -20, 1e-6);
		p.axes[kYawAxis].asymmetric = false;
		m.configure(p);
		CHECK_NEAR(m.step(TrackerType::FlyPt, Dof{0, 0, 0, -10, 0, 0}, 0.004).output[kYawAxis], -10, 1e-6);
	}
}

// ============================================================ model

namespace {

struct Mat3 {
	double m[3][3];
};
Mat3 mul(const Mat3& a, const Mat3& b) {
	Mat3 r{};
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			for (int k = 0; k < 3; ++k) r.m[i][j] += a.m[i][k] * b.m[k][j];
	return r;
}
Mat3 rotX(double a) { return {{{1, 0, 0}, {0, std::cos(a), -std::sin(a)}, {0, std::sin(a), std::cos(a)}}}; }
Mat3 rotYm(double a) { return {{{std::cos(a), 0, std::sin(a)}, {0, 1, 0}, {-std::sin(a), 0, std::cos(a)}}}; }
Mat3 rotZ(double a) { return {{{std::cos(a), -std::sin(a), 0}, {std::sin(a), std::cos(a), 0}, {0, 0, 1}}}; }

} // namespace

void testModel() {
	std::printf("model\n");
	{ // lever arm from the VR calibration: inverse of the real Compensator's COR placement
		double worst = 0;
		for (int variant = 0; variant < 4; ++variant) {
			Settings s;
			s.tracker.type = variant < 2 ? TrackerType::FlyPt : TrackerType::Srs;
			s.tracker.offsetForward = 23.0;
			s.tracker.offsetDown = 47.0;
			s.tracker.offsetRight = variant == 1 ? -6.5 : 4.0;
			s.tracker.offsetYaw = variant == 0 ? 0.0 : 12.5;
			s.tracker.nonNeutralCalibration = variant != 3;
			Compensator comp;
			comp.configure(s);
			Kinematics hmd;
			hmd.pose.p = {0.31, 1.27, -0.52};
			hmd.pose.q = fromEuler({0.11, 0.73 + variant, -0.04});
			hmd.time = 1.0;
			comp.noteHmd(hmd);
			comp.updateVirtual(Dof{}, 1.0);
			CHECK(comp.calibrate() == CalibrationResult::Ok);
			const Pose cor = comp.referencePose();
			const Vec3 L = leverArmFromTracker(s.tracker);
			const Vec3 eye = cor.p + rotate(cor.q, L);
			const double err = length(eye - hmd.pose.p);
			worst = std::max(worst, err);
			CHECK(err < 1e-9);
			// and through the profile representation (cm forward / up / right)
			GeometrySettings g;
			setLeverArm(g, L, true);
			CHECK(length(leverArm(g) - L) < 1e-12);
			if (variant == 0) {
				CHECK_NEAR(g.eyeForward, -23.0, 1e-9); // COR 23 cm in front of the eyes
				CHECK_NEAR(g.eyeUp, 47.0, 1e-9);       // COR 47 cm below
				CHECK_NEAR(g.eyeRight, -4.0, 1e-9);    // COR 4 cm to the right
			}
		}
		std::printf("  COR + R_cor * L reproduces the headset position: max error %.3g m (4 variants)\n", worst);
	}
	{ // pure pitch about the COR: eye displacement against hand geometry
		GeometrySettings g;
		g.eyeForward = 23; // eyes 23 cm in front of and 47 cm above the pivot
		g.eyeUp = 47;
		const Vec3 L = leverArm(g);
		CHECK_NEAR(L.x, 0, 0);
		CHECK_NEAR(L.y, 0.47, 1e-15);
		CHECK_NEAR(L.z, -0.23, 1e-15);
		const double th = 5.0 * kDegToRad;
		// FlyPT: telemetry pitch p -> rotation about +X by p (nose up)
		const Pose rig = VirtualTracker::rigPose(TrackerType::FlyPt, Dof{0, 0, 0, 0, 0, 5.0}, 0);
		const HeadPose h = headPoseFor(rig, L);
		// Rx(th) * (0, y, z) = (0, y cos - z sin, y sin + z cos)
		const double dy = 0.47 * (std::cos(th) - 1) - (-0.23) * std::sin(th);
		const double dz = 0.47 * std::sin(th) + (-0.23) * (std::cos(th) - 1);
		CHECK_NEAR(h.eyeDisplacement.x, 0, 1e-15);
		CHECK_NEAR(h.eyeDisplacement.y, dy, 1e-12);
		CHECK_NEAR(h.eyeDisplacement.z, dz, 1e-12);
		const double chord = 2 * std::sqrt(0.47 * 0.47 + 0.23 * 0.23) * std::sin(th / 2);
		CHECK_NEAR(length(h.eyeDisplacement), chord, 1e-12);
		std::printf("  5 deg pitch, eye 47 cm above / 23 cm ahead of the pivot: d = (%.2f, %.2f, %.2f) mm, |d| = %.2f mm\n",
		            h.eyeDisplacement.x * 1000, h.eyeDisplacement.y * 1000, h.eyeDisplacement.z * 1000,
		            length(h.eyeDisplacement) * 1000);
		// head pitch = -rig pitch
		CHECK_NEAR(h.axes[kPitchAxis], -5.0, 1e-9);
		CHECK_NEAR(h.axes[kYawAxis], 0, 1e-9);
		CHECK_NEAR(h.axes[kRollAxis], 0, 1e-9);
	}
	{ // head pose composed with the car pose: the virtual camera stays put in the room
		std::mt19937 rng(7);
		std::uniform_real_distribution<double> u(-1, 1);
		double worstRot = 0, worstPos = 0;
		for (int i = 0; i < 200; ++i) {
			const Dof dof{u(rng) * 80, u(rng) * 80, u(rng) * 80, u(rng) * 25, u(rng) * 20, u(rng) * 20};
			const TrackerType type = (i % 2) ? TrackerType::FlyPt : TrackerType::Srs;
			const Pose car = VirtualTracker::rigPose(type, dof, 0); // car (rig) pose in the room, about the COR
			const Vec3 L{u(rng) * 0.3, 0.2 + u(rng) * 0.4, u(rng) * 0.5};
			const HeadPose h = headPoseFor(car, L);
			// Camera pose in the car frame: neutral eye point L plus the head-tracking pose.
			const Pose camInCar{L + h.translation, h.rotation};
			const Pose camInRoom = compose(car, camInCar);
			// (1) orientation: exactly R^-1 relative to the car, i.e. identity in the room
			worstRot = std::max(worstRot, length(logRot(camInRoom.q)));
			const Vec3 view = rotate(camInRoom.q, {0, 0, -1});
			CHECK(length(view - Vec3{0, 0, -1}) < 1e-12);
			CHECK(std::fabs(dot(h.rotation, conj(normalize(car.q)))) > 1 - 1e-12);
			// (2) position: the camera sits at the neutral eye point L of the room, so the virtual
			//     cockpit (rigid with `car`) is seen from where the screens were set up for
			worstPos = std::max(worstPos, length(camInRoom.p - L));
			// (3) the camera's offset from the *moved* eye equals -d: that is the displacement of
			//     the eye relative to the screens which the head tracking takes out
			const Vec3 eyeInRoom = transform(car, L);
			CHECK(length((camInRoom.p - eyeInRoom) + h.eyeDisplacement) < 1e-12);
		}
		std::printf("  camera in room over 200 random rig poses: orientation error %.3g rad, position error %.3g m\n", worstRot,
		            worstPos);
		CHECK(worstRot < 1e-12);
		CHECK(worstPos < 1e-12);
	}
	{ // output convention = opentrack's SteamVR tracker formulas on an explicit rotation matrix
		const double y = 0.3, p = -0.2, r = 0.15;
		const Mat3 M = mul(mul(rotYm(y), rotX(p)), rotZ(r));
		const Quat q = fromEuler({p, y, r});
		const Axes a = toOpentrackAxes(q, {0.10, -0.05, 0.20});
		CHECK_NEAR(a[kYawAxis], std::atan2(M.m[2][0], M.m[0][0]) * kRadToDeg, 1e-9);
		CHECK_NEAR(a[kPitchAxis], std::atan2(-M.m[1][2], M.m[1][1]) * kRadToDeg, 1e-9);
		CHECK_NEAR(a[kRollAxis], std::asin(M.m[1][0]) * kRadToDeg, 1e-9);
		CHECK_NEAR(a[kTX], -10.0, 1e-9); // TX = -x * 100
		CHECK_NEAR(a[kTY], -5.0, 1e-9);
		CHECK_NEAR(a[kTZ], 20.0, 1e-9);
		// single-axis sign conventions of the room-frame rotations
		CHECK_NEAR(toOpentrackAxes(fromAxisAngle({0, 1, 0}, 0.1), {})[kYawAxis], -0.1 * kRadToDeg, 1e-9);  // left turn = -yaw
		CHECK_NEAR(toOpentrackAxes(fromAxisAngle({1, 0, 0}, 0.1), {})[kPitchAxis], 0.1 * kRadToDeg, 1e-9); // nose up = +pitch
		CHECK_NEAR(toOpentrackAxes(fromAxisAngle({0, 0, 1}, 0.1), {})[kRollAxis], 0.1 * kRadToDeg, 1e-9);  // tilt left = +roll
		// rig turned left / nose up / tilted left by 10 deg -> head relative to car the opposite way
		const Vec3 none{};
		CHECK_NEAR(headPoseFor({{}, fromAxisAngle({0, 1, 0}, 10 * kDegToRad)}, none).axes[kYawAxis], 10, 1e-9);
		CHECK_NEAR(headPoseFor({{}, fromAxisAngle({1, 0, 0}, 10 * kDegToRad)}, none).axes[kPitchAxis], -10, 1e-9);
		CHECK_NEAR(headPoseFor({{}, fromAxisAngle({0, 0, 1}, 10 * kDegToRad)}, none).axes[kRollAxis], -10, 1e-9);
		// rig moved 10 cm right / 5 cm up / 8 cm forward -> head 10 cm left (+TX), 5 cm down, 8 cm back (+TZ)
		const HeadPose t = headPoseFor({{0.10, 0.05, -0.08}, {}}, {0.0, 0.5, -0.2});
		CHECK_NEAR(t.axes[kTX], 10, 1e-9);
		CHECK_NEAR(t.axes[kTY], -5, 1e-9);
		CHECK_NEAR(t.axes[kTZ], 8, 1e-9);
	}
	{ // factors, enable, source remap, invert, zero, limit
		Profile p;
		p.geometry.eyeUp = 50;
		Model m;
		m.configure(p);
		const Dof dof{30, -20, 10, 4, -3, 5};
		const ModelOutput base = m.step(TrackerType::FlyPt, dof, 0.004);
		for (size_t i = 0; i < 6; ++i) CHECK_NEAR(base.output[i], base.physical[i], 1e-6);
		CHECK(std::fabs(base.physical[kTZ]) > 1.0); // the lever arm produces translation from pitch

		p.axes[kYawAxis].factor = 0.5;
		p.axes[kTX].factor = -1.0;
		p.axes[kTY].factor = 2.5;
		p.axes[kRollAxis].enabled = false;
		m.configure(p);
		ModelOutput o = m.step(TrackerType::FlyPt, dof, 0.004);
		CHECK_NEAR(o.output[kYawAxis], 0.5 * base.physical[kYawAxis], 1e-6);
		CHECK_NEAR(o.output[kTX], -base.physical[kTX], 1e-6);
		CHECK_NEAR(o.output[kTY], 2.5 * base.physical[kTY], 1e-6);
		CHECK_NEAR(o.output[kRollAxis], 0, 0);
		CHECK_NEAR(o.output[kPitchAxis], base.physical[kPitchAxis], 1e-6);

		Profile q;
		q.geometry.eyeUp = 50;
		q.axes[kTX].source = kYawAxis; // TX output fed by the yaw value
		q.axes[kYawAxis].source = kSourceDisabled;
		q.axes[kPitchAxis].invertPre = true;
		q.axes[kPitchAxis].zero = 2.0;
		q.axes[kRollAxis].invertPost = true;
		q.axes[kRollAxis].zero = 1.0;
		q.axes[kTZ].limit = 0.5;
		m.configure(q);
		o = m.step(TrackerType::FlyPt, dof, 0.004);
		CHECK_NEAR(o.output[kTX], base.physical[kYawAxis], 1e-6);
		CHECK_NEAR(o.output[kYawAxis], 0, 0);
		CHECK_NEAR(o.output[kPitchAxis], -base.physical[kPitchAxis] - 2.0, 1e-6); // opentrack: zero follows invert-pre
		CHECK_NEAR(o.output[kRollAxis], -(base.physical[kRollAxis] + 1.0), 1e-6);
		CHECK_NEAR(std::fabs(o.output[kTZ]), 0.5, 1e-9);
	}
	{ // translation -> rotation mixing
		Profile p;
		p.geometry.screenWidth = 100;
		p.geometry.gameFov = 90;
		p.geometry.mixEnabled = true;
		p.geometry.mixYaw = 0.8;
		p.geometry.mixPitch = -1.5;
		for (size_t i = 0; i < 3; ++i) p.axes[i].enabled = false;
		CHECK_NEAR(gameScreenDistance(100, 90), 50.0, 1e-9);
		CHECK_NEAR(gameScreenDistance(100, 0), 0, 0);
		CHECK_NEAR(physicalFov(100, 50), 90.0, 1e-9);
		Model m;
		m.configure(p);
		// FlyPT sway 100 mm = 0.1 m right, heave 50 mm up, no rotation: d = (0.1, 0.05, 0)
		const ModelOutput o = m.step(TrackerType::FlyPt, Dof{100, 0, 50, 0, 0, 0}, 0.004);
		CHECK_NEAR(o.eyeDisplacement.x, 0.1, 1e-12);
		CHECK_NEAR(o.eyeDisplacement.y, 0.05, 1e-12);
		CHECK_NEAR(o.output[kYawAxis], -std::atan(0.1 / 0.5) * kRadToDeg * 0.8, 1e-6);
		CHECK_NEAR(o.output[kPitchAxis], -std::atan(0.05 / 0.5) * kRadToDeg * -1.5, 1e-6);
		CHECK_NEAR(o.output[kTX], 0, 0);
		// added on top of the rotation part
		const ModelOutput o2 = m.step(TrackerType::FlyPt, Dof{100, 0, 0, 6, 0, 0}, 0.004);
		CHECK_NEAR(o2.output[kYawAxis], o2.physical[kYawAxis] - std::atan(o2.eyeDisplacement.x / 0.5) * kRadToDeg * 0.8, 1e-6);
		p.geometry.mixEnabled = false;
		m.configure(p);
		CHECK_NEAR(m.step(TrackerType::FlyPt, Dof{100, 0, 50, 0, 0, 0}, 0.004).output[kYawAxis], 0, 1e-9);
	}
	{ // screen layouts: FOV extent, game distance, correct FOV, coverage
		GeometrySettings g;
		g.screenWidth = 100;
		g.eyeDistance = 50;
		g.gameFov = 90;
		ScreenView v = screenView(g); // single flat: unchanged from before
		CHECK_NEAR(v.fovExtent, 100, 1e-12);
		CHECK_NEAR(v.gameDistance, 50, 1e-9);
		CHECK_NEAR(v.correctFov, 90, 1e-9);
		CHECK_NEAR(v.coverage, 90, 1e-9);
		CHECK_NEAR(v.scale, 1, 1e-9);

		// vertical FOV uses the height
		g.fovType = FovType::Vertical;
		CHECK_NEAR(screenView(g).gameDistance, 0, 0); // height unknown
		g.screenHeight = 50;
		g.gameFov = 2 * std::atan(25.0 / 50.0) * kRadToDeg;
		v = screenView(g);
		CHECK_NEAR(v.gameDistance, 50, 1e-9);
		CHECK_NEAR(v.correctFov, g.gameFov, 1e-9);
		CHECK_NEAR(v.coverage, 90, 1e-9); // coverage stays horizontal

		// triple, flat in one plane, no bezel: covers like one 300 cm screen
		g = GeometrySettings{};
		g.layout = ScreenLayout::Triple;
		g.screenWidth = 100;
		g.eyeDistance = 50;
		g.gameFov = 90;
		v = screenView(g);
		CHECK_NEAR(v.fovExtent, 100, 1e-12); // per-screen FOV
		CHECK_NEAR(v.gameDistance, 50, 1e-9);
		CHECK_NEAR(v.coverage, 2 * std::atan(150.0 / 50.0) * kRadToDeg, 1e-9);
		// one wide image across all three: extent 3W + 2 bezels
		g.bezel = 2;
		g.fovType = FovType::HorizontalTotal;
		v = screenView(g);
		CHECK_NEAR(v.fovExtent, 304, 1e-12);
		CHECK_NEAR(v.correctFov, 2 * std::atan(152.0 / 50.0) * kRadToDeg, 1e-9);
		// side screens turned 60 deg: far edge from the hinge geometry
		g.fovType = FovType::Horizontal;
		g.bezel = 0;
		g.sideAngle = 60;
		v = screenView(g);
		const double x = 50 + 100 * std::cos(60 * kDegToRad), z = 50 - 100 * std::sin(60 * kDegToRad);
		CHECK_NEAR(v.coverage, 2 * std::atan2(x, z) * kRadToDeg, 1e-9);
		CHECK(v.coverage > 180); // the side screens reach past the eye line
		// angling the side screens always widens the view
		GeometrySettings inLine = g;
		inLine.sideAngle = 0;
		CHECK(v.coverage > screenView(inLine).coverage);
		// the per-screen game distance does not depend on the side angle
		CHECK_NEAR(v.gameDistance, screenView(inLine).gameDistance, 1e-12);

		// curved: 1000R, chord 100 cm
		g = GeometrySettings{};
		g.layout = ScreenLayout::Curved;
		g.screenWidth = 100;
		g.curveRadius = 100;
		g.eyeDistance = 100; // sitting at the curve centre
		const double arc = 2 * 100 * std::asin(0.5);
		CHECK_NEAR(curvedArcWidth(100, 100), arc, 1e-12);
		CHECK_NEAR(curvedArcWidth(100, 0), 100, 0);  // radius unknown: flat
		CHECK_NEAR(curvedArcWidth(300, 100), 300, 0); // impossible: flat
		g.gameFov = 2 * std::atan(arc / 2 / 100) * kRadToDeg;
		v = screenView(g);
		CHECK_NEAR(v.fovExtent, arc, 1e-12);
		CHECK_NEAR(v.gameDistance, 100, 1e-9);
		CHECK_NEAR(v.scale, 1, 1e-9);
		// at the curve centre the screen covers exactly its arc angle: 2 asin(c / 2R)
		CHECK_NEAR(v.coverage, 2 * std::asin(0.5) * kRadToDeg, 1e-9);
		// a curved screen covers more than a flat one of the same chord
		GeometrySettings flat = g;
		flat.layout = ScreenLayout::Single;
		CHECK(v.coverage > screenView(flat).coverage);
		// the mixing distance follows the layout
		Profile p;
		p.geometry = g;
		p.geometry.mixEnabled = true;
		for (size_t i = 0; i < 3; ++i) p.axes[i].enabled = false;
		Model m;
		m.configure(p);
		const ModelOutput o = m.step(TrackerType::FlyPt, Dof{100, 0, 0, 0, 0, 0}, 0.004);
		CHECK_NEAR(o.output[kYawAxis], -std::atan(0.1 / 1.0) * kRadToDeg, 1e-6);
	}
	{ // centre
		Profile p;
		p.geometry.eyeUp = 40;
		Model m;
		m.configure(p);
		const Dof a{10, 5, -4, 3, 2, 1}, b{-20, 0, 9, -6, 4, 2.5};
		const ModelOutput pa = m.step(TrackerType::FlyPt, a, 0.004);
		const ModelOutput pb = m.step(TrackerType::FlyPt, b, 0.004);
		m.centre();
		const ModelOutput ca = m.step(TrackerType::FlyPt, a, 0.004);
		for (size_t i = 0; i < 6; ++i) CHECK_NEAR(ca.output[i], 0, 1e-9);
		const ModelOutput cb = m.step(TrackerType::FlyPt, b, 0.004);
		for (size_t i = 0; i < 6; ++i) CHECK_NEAR(cb.output[i], pb.output[i] - pa.output[i], 1e-6);
		m.clearCentre();
		const ModelOutput ra = m.step(TrackerType::FlyPt, a, 0.004);
		for (size_t i = 0; i < 6; ++i) CHECK_NEAR(ra.output[i], pa.output[i], 1e-9);
	}
	{ // telemetry gain and latency (delay line)
		TelemetryConditioner c;
		c.configure(Dof{2, -1, 0.5, 1, 1, -3}, 0.0);
		Dof out{};
		CHECK(c.push(Dof{1, 2, 4, 8, 16, 32}, 0.0, out));
		const Dof expect{2, -2, 2, 8, 16, -96};
		for (size_t i = 0; i < 6; ++i) CHECK_NEAR(out[i], expect[i], 0);

		c.configure(Dof{1, 1, 1, 1, 1, 2}, 0.1);
		c.reset();
		double worst = 0;
		int produced = 0;
		for (int k = 0; k <= 500; ++k) {
			const double t = k * 0.004;
			Dof in{};
			in[kPitch] = t; // the sample's own time stamp as its value
			const bool ok = c.push(in, t, out);
			if (t < 0.1 - 1e-9) CHECK(!ok);
			if (ok) {
				++produced;
				const double age = t - out[kPitch] / 2.0; // gain 2
				CHECK(age >= 0.1 - 1e-9);
				worst = std::max(worst, age);
			}
		}
		std::printf("  delay line 100 ms at 4 ms ticks: sample age in [0.100, %.4f] s, %d outputs\n", worst, produced);
		CHECK(worst < 0.1 + 0.004 + 1e-9);
		CHECK(produced > 470);
		// negative latency cannot be applied: pass-through
		c.configure(Dof{1, 1, 1, 1, 1, 1}, -0.05);
		CHECK(c.push(Dof{0, 0, 0, 0, 0, 7}, 10.0, out));
		CHECK_NEAR(out[kPitch], 7, 0);
	}
	{ // test signal
		TestSignal s;
		s.amplitude = 4;
		s.period = 4;
		s.countdown = 3;
		s.duration = 8;
		double remaining = 0;
		bool finished = false;
		CHECK_NEAR(s.value(1.0, &remaining, &finished), 0, 0);
		CHECK_NEAR(remaining, 2.0, 1e-12);
		CHECK_NEAR(s.value(3.5, &remaining, &finished), 4, 0); // +A
		CHECK_NEAR(remaining, 0, 0);
		CHECK_NEAR(s.value(4.5), 0, 0);
		CHECK_NEAR(s.value(5.5), -4, 0); // -A
		CHECK_NEAR(s.value(6.5), 0, 0);
		CHECK_NEAR(s.value(7.5), 4, 0); // next cycle
		s.value(11.5, &remaining, &finished);
		CHECK(finished);
		s.shape = TestSignal::Shape::Sine;
		CHECK_NEAR(s.value(4.0), 4, 1e-12); // quarter period
		CHECK_NEAR(s.value(6.0), -4, 1e-12);
		CHECK_NEAR(s.value(5.0), 0, 1e-9);
	}
}

// ============================================================ filters

namespace {

void stepResponse(const SmoothingSettings& fs, double dt, double seconds, double tol, bool jitter, const char* label) {
	Filter f;
	f.configure(fs);
	f.apply(Axes{}, dt); // seed at zero
	const Axes target{10, -4, 2, 30, -12, 6};
	Axes prev{};
	bool monotone = true, overshoot = false, finite = true;
	std::mt19937 rng(3);
	std::uniform_real_distribution<double> u(0.3, 1.7);
	double t = 0;
	Axes out{};
	while (t < seconds) {
		const double step = jitter ? dt * u(rng) : dt;
		out = f.apply(target, step);
		t += step;
		for (size_t i = 0; i < 6; ++i) {
			if (!std::isfinite(out[i])) finite = false;
			const double sgn = target[i] > 0 ? 1 : -1;
			if (sgn * (out[i] - prev[i]) < -1e-9) monotone = false;
			if (sgn * (out[i] - target[i]) > 1e-9) overshoot = true;
		}
		prev = out;
	}
	double err = 0;
	for (size_t i = 0; i < 6; ++i) err = std::max(err, std::fabs(out[i] - target[i]));
	std::printf("  %-28s dt %5.1f ms%s: final error %.4g, monotone %d, overshoot %d\n", label, dt * 1000,
	            jitter ? " (jittered)" : "", err, monotone, overshoot);
	CHECK(finite);
	CHECK(monotone);
	CHECK(!overshoot);
	CHECK(err <= tol);
}

} // namespace

void testFilters() {
	std::printf("filters\n");
	{
		Filter f;
		f.configure(SmoothingSettings{});
		const Axes a{1, 2, 3, 4, 5, 6};
		const Axes o = f.apply(a, 0.004);
		for (size_t i = 0; i < 6; ++i) CHECK_NEAR(o[i], a[i], 0);
	}
	SmoothingSettings smooth;
	smooth.kind = FilterKind::Smoothness;
	smooth.smoothRotation = 0.1;
	smooth.smoothTranslation = 0.05;
	SmoothingSettings ewma;
	ewma.kind = FilterKind::Ewma;
	SmoothingSettings accela;
	accela.kind = FilterKind::Accela;

	{ // one-pole closed form
		Filter f;
		f.configure(smooth);
		f.apply(Axes{}, 0.004);
		Axes o{};
		const int n = 50;
		for (int i = 0; i < n; ++i) o = f.apply(Axes{1, 0, 0, 1, 0, 0}, 0.004);
		const double aRot = 0.004 / (0.004 + 0.1), aPos = 0.004 / (0.004 + 0.05);
		CHECK_NEAR(o[kYawAxis], 1 - std::pow(1 - aRot, n), 1e-12);
		CHECK_NEAR(o[kTX], 1 - std::pow(1 - aPos, n), 1e-12);
	}
	for (double dt : {0.001, 0.004, 0.020, 0.050}) {
		stepResponse(smooth, dt, 3.0, 0.03, false, "smoothness (0.1 s / 0.05 s)");
		stepResponse(ewma, dt, 12.0, 0.02, false, "EWMA (opentrack defaults)");
		// Accela lands softly (its speed curve goes to zero with the distance) and stops inside its
		// dead zones (0.03 deg, 0.1 cm)
		stepResponse(accela, dt, 60.0, 0.11, false, "Accela (opentrack defaults)");
	}
	stepResponse(smooth, 0.004, 3.0, 0.03, true, "smoothness");
	stepResponse(ewma, 0.004, 12.0, 0.02, true, "EWMA");
	stepResponse(accela, 0.004, 60.0, 0.11, true, "Accela");
	{ // degenerate time steps and bad input leave the state alone
		for (const SmoothingSettings& fs : {smooth, ewma, accela}) {
			Filter f;
			f.configure(fs);
			f.apply(Axes{}, 0.004);
			const Axes a = f.apply(Axes{5, 5, 5, 5, 5, 5}, 0.004);
			const Axes z = f.apply(Axes{9, 9, 9, 9, 9, 9}, 0.0);
			for (size_t i = 0; i < 6; ++i) CHECK_NEAR(z[i], a[i], 0);
			const Axes n = f.apply(Axes{std::nan(""), 0, 0, 0, 0, 0}, 0.004);
			for (size_t i = 0; i < 6; ++i) CHECK_NEAR(n[i], a[i], 0);
			const Axes big = f.apply(Axes{5, 5, 5, 5, 5, 5}, 30.0); // a stalled thread
			for (size_t i = 0; i < 6; ++i) CHECK(std::isfinite(big[i]) && big[i] <= 5 + 1e-9);
		}
	}
	{ // Accela really smooths: a small jitter is attenuated, a large move passes quickly
		Filter f;
		f.configure(accela);
		f.apply(Axes{}, 0.004);
		double peak = 0;
		for (int i = 0; i < 500; ++i) {
			const Axes o = f.apply(Axes{0, 0, 0, (i % 2) ? 0.2 : -0.2, 0, 0}, 0.004);
			peak = std::max(peak, std::fabs(o[kYawAxis]));
		}
		std::printf("  Accela: +-0.2 deg jitter at 125 Hz comes out as +-%.4f deg\n", peak);
		CHECK(peak < 0.05);
		Filter g;
		g.configure(accela);
		g.apply(Axes{}, 0.004);
		Axes o{};
		for (int i = 0; i < 125; ++i) o = g.apply(Axes{0, 0, 0, 20, 0, 0}, 0.004); // 0.5 s
		std::printf("  Accela: 20 deg step reaches %.2f deg after 0.5 s\n", o[kYawAxis]);
		CHECK(o[kYawAxis] > 18);
	}
}
