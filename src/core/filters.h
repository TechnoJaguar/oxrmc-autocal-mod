// Parts of this file are a port of source code of OpenXR-MotionCompensation
// (https://github.com/BuzzteeBear/OpenXR-MotionCompensation), Copyright (c) 2022 Sebastian Veith, published under
// the GNU LGPL 2.1 and used here under the GNU GPL 3 as that licence permits. See THIRD-PARTY-NOTICES.md.
// Translation (EMA / DEMA / TEMA) and rotation (cascaded slerp) filters. Internal to ovrmc_core.
// Strength semantics follow OXRMC at 90 Hz (alpha = 1 - strength per sample) but are made
// sample-rate independent: alpha(dt) = 1 - strength^(dt * 90).
#pragma once
#include <algorithm>
#include <cmath>
#include "../shared/math.h"

namespace ovrmc {

constexpr double kFilterReferenceRate = 90.0; // Hz at which alpha == 1 - strength
constexpr double kMaxFilterDt = 0.1;          // s

// Per-sample smoothing factor for a sample interval of dt seconds. strength <= 0 bypasses (1).
inline double filterAlpha(double strength, double dt) {
	if (!(strength > 0.0)) return 1.0;
	if (strength >= 1.0) return 0.0;
	dt = std::clamp(dt, 0.0, kMaxFilterDt);
	return 1.0 - std::pow(strength, dt * kFilterReferenceRate);
}

inline Vec3 lerpPerAxis(const Vec3& from, const Vec3& to, const Vec3& alpha) {
	return {from.x + (to.x - from.x) * alpha.x, from.y + (to.y - from.y) * alpha.y,
	        from.z + (to.z - from.z) * alpha.z};
}

// Per-axis alpha for the translation filter (vertical axis gets its own strength).
inline Vec3 translationAlpha(double strength, double verticalFactor, double dt) {
	const double a = filterAlpha(strength, dt);
	const double sv = std::min(1.0, std::max(0.0, verticalFactor) * std::max(0.0, strength));
	return {a, filterAlpha(sv, dt), a};
}

class TranslationFilter {
public:
	void reset(const Vec3& p) { e1_ = e2_ = e3_ = p; }
	int order() const { return order_; }
	// Changing the order collapses all stages onto the current output, so the output does not jump.
	void setOrder(int order) {
		order = std::clamp(order, 1, 3);
		if (order == order_) return;
		const Vec3 out = output();
		order_ = order;
		reset(out);
	}
	Vec3 apply(const Vec3& p, const Vec3& alpha) {
		e1_ = lerpPerAxis(e1_, p, alpha);
		e2_ = lerpPerAxis(e2_, e1_, alpha);
		e3_ = lerpPerAxis(e3_, e2_, alpha);
		return output();
	}
	Vec3 output() const {
		switch (order_) {
		case 1: return e1_;
		case 2: return e1_ * 2.0 - e2_;
		default: return e1_ * 3.0 - e2_ * 3.0 + e3_;
		}
	}
	// Move the whole filter state by a rigid transform (used when the reference pose is nudged).
	void transformBy(const Pose& t) {
		e1_ = transform(t, e1_);
		e2_ = transform(t, e2_);
		e3_ = transform(t, e3_);
	}

private:
	Vec3 e1_, e2_, e3_;
	int order_ = 1;
};

class RotationFilter {
public:
	void reset(const Quat& q) { s_[0] = s_[1] = s_[2] = q; }
	int order() const { return order_; }
	void setOrder(int order) {
		order = std::clamp(order, 1, 3);
		if (order == order_) return;
		const Quat out = output();
		order_ = order;
		reset(out);
	}
	Quat apply(const Quat& q, double alpha) {
		s_[0] = slerp(s_[0], q, alpha);
		s_[1] = slerp(s_[1], s_[0], alpha);
		s_[2] = slerp(s_[2], s_[1], alpha);
		return output();
	}
	Quat output() const { return s_[order_ - 1]; }
	void transformBy(const Quat& t) {
		for (Quat& s : s_) s = normalize(t * s);
	}

private:
	Quat s_[3];
	int order_ = 1;
};

} // namespace ovrmc
