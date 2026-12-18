// Parts of this file are a port of source code of OpenXR-MotionCompensation
// (https://github.com/BuzzteeBear/OpenXR-MotionCompensation), Copyright (c) 2022 Sebastian Veith, published under
// the GNU LGPL 2.1 and used here under the GNU GPL 3 as that licence permits. See THIRD-PARTY-NOTICES.md.
// Input stabilizer: port of OXRMC's BiQuadStabilizer (2nd-order Butterworth low-pass per DOF,
// angles filtered as sin/cos pairs), but with the coefficients tracking the real sample rate.
// Internal to ovrmc_core. Not thread-safe (the Compensator serialises access).
#pragma once
#include "../shared/settings.h"

namespace ovrmc {

class Stabilizer {
public:
	Stabilizer();
	// Keeps the filter state; only the cutoff frequencies change.
	void configure(double strength, const Dof& factor);
	// Forget all state; the next sample seeds the filters (no attack transient).
	void reset();
	// Filters one telemetry sample (mm / degrees) taken at `time` seconds.
	Dof process(const Dof& in, double time);

	double sampleRate() const { return fsEst_; }          // smoothed estimate, Hz
	double cutoff(int dof) const { return fc_[dof]; }      // Hz; <0 = pass-through, 0 = blocking
	// OXRMC cutoff law. Returns -1 for pass-through (k < 0.001).
	static double cutoffFor(double strength, double dofFactor);
	// Seconds by which the filter delays slow movement of a DOF (the low-frequency group delay of the
	// Butterworth low-pass); 0 for a DOF that is passed through or blocked.
	static double delayFor(double strength, double dofFactor);

private:
	struct Biquad {
		double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
		void seed(double v) { x1 = x2 = y1 = y2 = v; }
	};
	struct Coef { double a = 0, d1 = 0, d2 = 0; };

	void recompute(double fs);
	double run(Biquad& f, const Coef& c, double x) const;

	double fc_[kDofCount];
	Coef coef_[kDofCount];
	Biquad state_[9];       // 0..2 translations, 3..5 cos(angle), 6..8 sin(angle)
	Dof last_{};
	bool initialized_ = false;
	bool haveRate_ = false;
	double lastTime_ = 0;
	double dtAvg_ = 1.0 / 600.0;
	double fsEst_ = 600.0;
	double fsCoef_ = 600.0;
};

} // namespace ovrmc
