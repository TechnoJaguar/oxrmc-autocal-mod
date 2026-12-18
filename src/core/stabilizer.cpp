// Parts of this file are a port of source code of OpenXR-MotionCompensation
// (https://github.com/BuzzteeBear/OpenXR-MotionCompensation), Copyright (c) 2022 Sebastian Veith, published under
// the GNU LGPL 2.1 and used here under the GNU GPL 3 as that licence permits. See THIRD-PARTY-NOTICES.md.
#include "stabilizer.h"
#include <algorithm>
#include <cmath>

namespace ovrmc {

namespace {
constexpr double kDefaultRate = 600.0;   // OXRMC's assumed sampling frequency
constexpr double kRateSmoothing = 0.02;  // EMA factor of the sample-interval estimate
constexpr double kRateTolerance = 0.10;  // recompute coefficients beyond this relative drift
constexpr double kMaxGap = 0.1;          // s; longer gaps re-seed the filters

double wrapRad(double deg) {
	double r = std::fmod(deg * kDegToRad + kPi, 2.0 * kPi);
	if (r < 0) r += 2.0 * kPi;
	return r - kPi;
}
} // namespace

Stabilizer::Stabilizer() {
	for (double& f : fc_) f = -1.0;
	recompute(kDefaultRate);
}

double Stabilizer::cutoffFor(double strength, double dofFactor) {
	if (!(strength >= 0.001)) return -1.0;           // disabled
	if (strength > 0.999) return 0.0;                // blocking
	const double k = std::min(strength * std::max(dofFactor, 0.0), 1.0);
	if (k < 0.001) return -1.0;
	return std::max(0.0, 12.5 / (2.0 * k + 0.1) - 12.5 / 2.1);
}

double Stabilizer::delayFor(double strength, double dofFactor) {
	const double fc = cutoffFor(std::clamp(std::isfinite(strength) ? strength : 0.0, 0.0, 1.0), std::isfinite(dofFactor) ? dofFactor : 1.0);
	// H(s) = wc^2 / (s^2 + sqrt(2) wc s + wc^2): phase -sqrt(2) w / wc for w << wc
	return fc > 0.0 ? std::sqrt(2.0) / (2.0 * kPi * fc) : 0.0;
}

void Stabilizer::configure(double strength, const Dof& factor) {
	strength = std::clamp(std::isfinite(strength) ? strength : 0.0, 0.0, 1.0);
	for (int i = 0; i < kDofCount; ++i) {
		fc_[i] = cutoffFor(strength, std::isfinite(factor[i]) ? factor[i] : 1.0);
	}
	recompute(fsCoef_);
}

void Stabilizer::reset() {
	initialized_ = false;
	haveRate_ = false;
	dtAvg_ = 1.0 / kDefaultRate;
	fsEst_ = kDefaultRate;
	recompute(kDefaultRate);
}

void Stabilizer::recompute(double fs) {
	fsCoef_ = fs;
	const double r = std::sin(kPi / 4.0);
	for (int i = 0; i < kDofCount; ++i) {
		if (fc_[i] <= 0.0) { // pass-through or blocking: no filter
			coef_[i] = {};
			continue;
		}
		const double fc = std::min(fc_[i], 0.45 * fs);
		const double a = std::tan(kPi * fc / fs);
		const double a2 = a * a;
		const double s = a2 + 2.0 * a * r + 1.0;
		coef_[i].a = a2 / s;
		coef_[i].d1 = 2.0 * (1.0 - a2) / s;
		coef_[i].d2 = -(a2 - 2.0 * a * r + 1.0) / s;
	}
}

// Direct form I, so the state is in signal units and survives coefficient changes.
double Stabilizer::run(Biquad& f, const Coef& c, double x) const {
	const double y = c.a * (x + 2.0 * f.x1 + f.x2) + c.d1 * f.y1 + c.d2 * f.y2;
	f.x2 = f.x1;
	f.x1 = x;
	f.y2 = f.y1;
	f.y1 = y;
	return y;
}

Dof Stabilizer::process(const Dof& in, double time) {
	bool seed = !initialized_;
	if (initialized_) {
		const double dt = time - lastTime_;
		if (!(dt > 1e-6)) {
			if (dt < -1.0) seed = true; // clock went backwards: start over
			else return last_;          // duplicate timestamp: do not advance the filters
		} else if (dt > kMaxGap) {
			seed = true;
		} else {
			dtAvg_ = haveRate_ ? dtAvg_ + (dt - dtAvg_) * kRateSmoothing : dt;
			haveRate_ = true;
			fsEst_ = 1.0 / dtAvg_;
			if (std::fabs(fsEst_ - fsCoef_) > kRateTolerance * fsCoef_) recompute(fsEst_);
		}
	}
	lastTime_ = time;
	initialized_ = true;

	Dof out{};
	for (int i = 0; i < kDofCount; ++i) {
		const bool angle = i >= kYaw;
		const double rad = angle ? wrapRad(in[i]) : 0.0;
		const double c = std::cos(rad), s = std::sin(rad);
		const bool filtering = fc_[i] > 0.0;
		if (seed || !filtering) {
			// keep the state following the input so that enabling the filter later does not jump
			if (angle) {
				state_[i].seed(c);
				state_[i + 3].seed(s);
			} else {
				state_[i].seed(in[i]);
			}
			out[i] = fc_[i] == 0.0 ? 0.0 : in[i];
			continue;
		}
		if (!angle) {
			out[i] = run(state_[i], coef_[i], in[i]);
		} else {
			const double re = run(state_[i], coef_[i], c);
			const double im = run(state_[i + 3], coef_[i], s);
			out[i] = (re * re + im * im > 1e-18) ? std::atan2(im, re) * kRadToDeg : in[i];
		}
	}
	last_ = out;
	return out;
}

} // namespace ovrmc
