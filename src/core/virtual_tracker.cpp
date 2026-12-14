// Parts of this file are a port of source code of OpenXR-MotionCompensation
// (https://github.com/BuzzteeBear/OpenXR-MotionCompensation), Copyright (c) 2022 Sebastian Veith, published under
// the GNU LGPL 2.1 and used here under the GNU GPL 3 as that licence permits. See THIRD-PARTY-NOTICES.md.
#include "virtual_tracker.h"
#include <windows.h>
#include <cstring>

namespace ovrmc {

namespace {
struct YawData { float yaw, pitch, roll; };
struct SixDofData { double sway, surge, heave, yaw, roll, pitch; };
constexpr double kRetryInterval = 0.1; // s between open attempts while the mapping is missing

bool finiteDof(const Dof& d) {
	for (double v : d) if (!std::isfinite(v)) return false;
	return true;
}
} // namespace

struct VirtualTracker::Impl {
	TrackerType type;
	double check;
	HANDLE handle = nullptr;
	const void* view = nullptr;
	double lastRefresh = 0;
	double lastAttempt = 0;
	bool attempted = false;

	void close() noexcept {
		if (view) UnmapViewOfFile(view);
		view = nullptr;
		if (handle) CloseHandle(handle);
		handle = nullptr;
	}
	bool open(double now) noexcept {
		attempted = true;
		lastAttempt = now;
		const wchar_t* name = VirtualTracker::mappingName(type);
		if (!name) return false;
		handle = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
		if (!handle) return false;
		view = MapViewOfFile(handle, FILE_MAP_READ, 0, 0, 0);
		if (!view) {
			CloseHandle(handle);
			handle = nullptr;
			return false;
		}
		lastRefresh = now;
		return true;
	}
};

VirtualTracker::VirtualTracker(TrackerType type, double connectionCheck) : impl_(std::make_unique<Impl>()) {
	impl_->type = type;
	impl_->check = connectionCheck > 0 ? connectionCheck : 0.0;
}

VirtualTracker::~VirtualTracker() { impl_->close(); }

bool VirtualTracker::connected() const { return impl_->view != nullptr; }
TrackerType VirtualTracker::type() const { return impl_->type; }

const wchar_t* VirtualTracker::mappingName(TrackerType type) {
	switch (type) {
	case TrackerType::Yaw: return L"Local\\YawVRGEFile";
	case TrackerType::Srs: return L"Local\\SimRacingStudioMotionRigPose";
	case TrackerType::FlyPt: return L"Local\\motionRigPose";
	case TrackerType::RotoVr: return L"Local\\RotoVrMotionRigPose";
	default: return nullptr;
	}
}

bool VirtualTracker::read(Dof& out, double now) {
	Impl& s = *impl_;
	bool forceOpen = false;
	if (s.view && s.check > 0 && (now - s.lastRefresh > s.check || now < s.lastRefresh)) {
		// Drop our handle: if the sender is gone the mapping disappears and the reopen fails.
		s.close();
		forceOpen = true;
	}
	if (!s.view) {
		const bool due = !s.attempted || now - s.lastAttempt >= kRetryInterval || now < s.lastAttempt;
		if (!forceOpen && !due) return false;
		if (!s.open(now)) return false;
	}

	Dof d{};
	switch (s.type) {
	case TrackerType::Yaw: {
		YawData v;
		std::memcpy(&v, s.view, sizeof(v));
		d = {0, 0, 0, v.yaw, v.roll, v.pitch};
		break;
	}
	case TrackerType::Srs:
	case TrackerType::FlyPt: {
		SixDofData v;
		std::memcpy(&v, s.view, sizeof(v));
		d[kSway] = v.sway;
		d[kSurge] = v.surge;
		d[kHeave] = v.heave;
		d[kYaw] = v.yaw;
		d[kRoll] = v.roll;
		d[kPitch] = v.pitch;
		break;
	}
	case TrackerType::RotoVr: {
		float yaw;
		std::memcpy(&yaw, s.view, sizeof(yaw));
		d = {0, 0, 0, yaw, 0, 0};
		break;
	}
	default:
		return false;
	}
	if (!finiteDof(d)) return false;
	out = d;
	return true;
}

// Port of OXRMC's DataToPose(). XMQuaternionRotationRollPitchYaw(pitch, yaw, roll) composes
// Ry(yaw) * Rx(pitch) * Rz(roll) (roll applied first), which is exactly fromEuler().
Pose VirtualTracker::rigPose(TrackerType type, const Dof& dof, double constantPitchDeg) {
	const double p = dof[kPitch] * kDegToRad, y = dof[kYaw] * kDegToRad, r = dof[kRoll] * kDegToRad;
	Pose rig;
	switch (type) {
	case TrackerType::RotoVr: rig.q = fromEuler({-p, y, r}); break;
	case TrackerType::Yaw: rig.q = fromEuler({-p, -y, r}); break;
	case TrackerType::FlyPt: rig.q = fromEuler({p, y, -r}); break;
	case TrackerType::Srs: rig.q = fromEuler({-p, y, r}); break;
	default: return rig;
	}
	if (type == TrackerType::FlyPt || type == TrackerType::Srs) {
		rig.p = rotate(rig.q, {dof[kSway] / 1000.0, dof[kHeave] / 1000.0, dof[kSurge] / -1000.0});
	}
	if (constantPitchDeg != 0.0) {
		// OXRMC: XMQuaternionMultiply(constantPitch, rig) = rig * constantPitch (position untouched)
		const double c = std::fmod(constantPitchDeg * kDegToRad + kPi, 2.0 * kPi) - kPi;
		rig.q = normalize(rig.q * fromAxisAngle({1, 0, 0}, c));
	}
	return rig;
}

} // namespace ovrmc
