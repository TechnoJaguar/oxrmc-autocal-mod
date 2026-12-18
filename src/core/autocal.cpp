// Automatic centre-of-rotation calibration. See autocal.h for the model.
//
// Pipeline (solve):
//   1. prepare : time-sort, rebuild the telemetry as a piecewise-linear track (telemetry is usually
//                published slower than we sample, so repeated values are collapsed to their change
//                points), pick a decimated set of fit samples away from the recording's edges.
//   2. init    : linear regression of the headset's small pose changes on the excited DOFs over a
//                lag grid -> latency, heading (from the world-space rotation axes), gains/signs;
//                then a linear least squares for COR position and mount.
//   3. refine  : robust (Huber) Levenberg-Marquardt on the full model with an AR(1)-whitened
//                residual (head wobble is slow, coloured noise; a posture shift becomes a single
//                outlier after whitening).
//   4. observability from the COR block of the information matrix, fallback to the configured
//                offsets for undetermined components, failure classification, metrics.
#include "autocal.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <vector>
#include "virtual_tracker.h"

namespace ovrmc {

namespace {

// ---- thresholds / tuning -------------------------------------------------------------------
constexpr int kMinSamples = 200;           // TooFewSamples below this ...
constexpr double kMinDuration = 3.0;       // ... or below this many seconds
constexpr double kRotExcitedDeg = 1.5;     // peak-to-peak telemetry needed to use a rotational DOF
constexpr double kTransExcitedMm = 4.0;    // peak-to-peak telemetry needed to use a translational DOF
constexpr double kMaxLatency = 0.25;       // s, latency clamp
constexpr double kEdgeMargin = kMaxLatency + 0.05; // s trimmed from both ends of the recording
constexpr size_t kMaxSamples = 120000;     // 10 min at 200 Hz; older data is thinned beyond this
constexpr double kFitRate = 20.0;          // Hz, target rate of the decimated fit set
constexpr int kFitMin = 300, kFitMax = 1500;
constexpr int kEvalMax = 3000;             // samples used for the rms metrics
constexpr double kDefaultArm = 0.3;        // m per radian: scales rotation residuals to metres
constexpr double kRhoMax = 0.97;           // cap of the AR(1) whitening coefficient
constexpr double kNoiseFloor = 3e-4;       // m, lower bound of the residual scale used for statistics
constexpr double kCorPriorSigma = 0.5;     // m, very weak prior keeping unobservable COR directions tame
constexpr double kCorStdMax = 0.025;       // m, predicted std above which a COR component is "undetermined"
constexpr double kMinHmdMotion = 0.2;      // headset must show at least this fraction of the telemetry motion
constexpr double kGainMin = kAutocalGainMin, kGainMax = kAutocalGainMax; // plausible |gain|
constexpr double kMaxCorDistance = kAutocalMaxCorDistance; // m, plausible COR distance from the headset
constexpr double kMinExplained = kAutocalMinExplained;     // fraction of (whitened) headset motion the model must explain
constexpr int kMaxP = 17;                  // c(3) mount(6) heading(1) gains(6) latency(1)

bool isRotational(int dof) { return dof == kYaw || dof == kRoll || dof == kPitch; }

double wrapPi(double a) { // (-pi, pi]
	a = std::fmod(a, 2.0 * kPi);
	if (a <= -kPi) a += 2.0 * kPi;
	else if (a > kPi) a -= 2.0 * kPi;
	return a;
}
Quat rotY(double a) { return fromAxisAngle({0, 1, 0}, a); }
double yawAngle(const Quat& q) {
	const Quat y = yawOnly(q);
	return wrapPi(2.0 * std::atan2(y.y, y.w));
}
double sq(double v) { return v * v; }

double median(std::vector<double>& v) {
	if (v.empty()) return 0;
	const size_t mid = v.size() / 2;
	std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(mid), v.end());
	return v[mid];
}

// The Compensator's neutral-case COR (computeCor() with nonNeutralCalibration off).
Pose corFromOffsets(const Pose& hmd, double fwdCm, double downCm, double rightCm, double yawDeg) {
	const Quat yh = yawOnly(hmd.q);
	const Vec3 t{rightCm / 100.0, -downCm / 100.0, -fwdCm / 100.0};
	return {hmd.p + rotate(yh, t), normalize(yh * rotY(yawDeg * kDegToRad))};
}

// Solves A X = B for symmetric positive definite A (n x n, row-major, destroyed); B is n x nrhs,
// row-major, replaced by the solution. Jacobi-preconditioned Cholesky. False if not PD.
bool cholSolve(double* A, int n, double* B, int nrhs) {
	double sc[kMaxP];
	if (n > kMaxP) return false;
	for (int i = 0; i < n; ++i) {
		const double d = A[i * n + i];
		if (!(d > 0) || !std::isfinite(d)) return false;
		sc[i] = 1.0 / std::sqrt(d);
	}
	for (int i = 0; i < n; ++i)
		for (int j = 0; j < n; ++j) A[i * n + j] *= sc[i] * sc[j];
	for (int j = 0; j < n; ++j) {
		double sum = A[j * n + j];
		for (int k = 0; k < j; ++k) sum -= A[j * n + k] * A[j * n + k];
		if (!(sum > 1e-13)) return false;
		const double ljj = std::sqrt(sum);
		A[j * n + j] = ljj;
		for (int i = j + 1; i < n; ++i) {
			double s = A[i * n + j];
			for (int k = 0; k < j; ++k) s -= A[i * n + k] * A[j * n + k];
			A[i * n + j] = s / ljj;
		}
	}
	for (int c = 0; c < nrhs; ++c) {
		for (int i = 0; i < n; ++i) {
			double s = B[i * nrhs + c] * sc[i];
			for (int k = 0; k < i; ++k) s -= A[i * n + k] * B[k * nrhs + c];
			B[i * nrhs + c] = s / A[i * n + i];
		}
		for (int i = n - 1; i >= 0; --i) {
			double s = B[i * nrhs + c];
			for (int k = i + 1; k < n; ++k) s -= A[k * n + i] * B[k * nrhs + c];
			B[i * nrhs + c] = s / A[i * n + i];
		}
		for (int i = 0; i < n; ++i) B[i * nrhs + c] *= sc[i];
	}
	return true;
}

// Eigen-decomposition of a symmetric 3x3 matrix (cyclic Jacobi). Columns of v are eigenvectors.
void eigenSym3(double a[3][3], double w[3], double v[3][3]) {
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j) v[i][j] = i == j ? 1.0 : 0.0;
	for (int sweep = 0; sweep < 30; ++sweep) {
		const double off = std::fabs(a[0][1]) + std::fabs(a[0][2]) + std::fabs(a[1][2]);
		const double diag = std::fabs(a[0][0]) + std::fabs(a[1][1]) + std::fabs(a[2][2]);
		if (off <= 1e-18 * diag || off == 0.0) break;
		for (int p = 0; p < 2; ++p) {
			for (int q = p + 1; q < 3; ++q) {
				if (a[p][q] == 0.0) continue;
				const double theta = (a[q][q] - a[p][p]) / (2.0 * a[p][q]);
				const double t = (theta >= 0 ? 1.0 : -1.0) / (std::fabs(theta) + std::sqrt(theta * theta + 1.0));
				const double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
				for (int k = 0; k < 3; ++k) {
					const double akp = a[k][p], akq = a[k][q];
					a[k][p] = c * akp - s * akq;
					a[k][q] = s * akp + c * akq;
				}
				for (int k = 0; k < 3; ++k) {
					const double apk = a[p][k], aqk = a[q][k];
					a[p][k] = c * apk - s * aqk;
					a[q][k] = s * apk + c * aqk;
				}
				for (int k = 0; k < 3; ++k) {
					const double vkp = v[k][p], vkq = v[k][q];
					v[k][p] = c * vkp - s * vkq;
					v[k][q] = s * vkp + c * vkq;
				}
			}
		}
	}
	for (int i = 0; i < 3; ++i) w[i] = a[i][i];
}

// ---- telemetry track ------------------------------------------------------------------------
// Piecewise-linear reconstruction of the telemetry.
struct Track {
	std::vector<double> t;
	std::vector<Dof> d;

	void push(double time, const Dof& v) {
		if (!t.empty() && !(time > t.back())) return;
		t.push_back(time);
		d.push_back(v);
	}
	void at(double time, Dof& v, Dof& slope) const {
		slope = Dof{};
		if (t.empty()) { v = Dof{}; return; }
		if (time <= t.front()) { v = d.front(); return; }
		if (time >= t.back()) { v = d.back(); return; }
		const size_t hi = static_cast<size_t>(std::upper_bound(t.begin(), t.end(), time) - t.begin());
		const size_t lo = hi - 1;
		const double dt = t[hi] - t[lo];
		const double f = (time - t[lo]) / dt;
		const Dof& a = d[lo];
		const Dof& b = d[hi];
		for (int j = 0; j < kDofCount; ++j) {
			v[j] = a[j] + (b[j] - a[j]) * f;
			slope[j] = (b[j] - a[j]) / dt;
		}
	}
};

struct Prepared {
	std::vector<AutocalSample> storage;           // only used when the input was not time-sorted
	const std::vector<AutocalSample>* s = nullptr;
	Track track;
	double t0 = 0, t1 = 0;
	size_t lo = 0, hi = 0;                        // [lo, hi): samples inside the usable window
};

bool prepare(const std::vector<AutocalSample>& in, bool sorted, Prepared& out) {
	if (in.size() < 2) return false;
	if (sorted) {
		out.s = &in;
	} else {
		out.storage = in;
		std::stable_sort(out.storage.begin(), out.storage.end(),
		                 [](const AutocalSample& a, const AutocalSample& b) { return a.time < b.time; });
		out.s = &out.storage;
	}
	const std::vector<AutocalSample>& s = *out.s;
	const size_t n = s.size();
	out.t0 = s.front().time;
	out.t1 = s.back().time;
	if (!(out.t1 > out.t0)) return false;

	// telemetry update interval: mean of the short intervals between value changes
	std::vector<double> gaps;
	gaps.reserve(n);
	double lastChange = s[0].time;
	for (size_t i = 1; i < n; ++i) {
		if (s[i].rig != s[i - 1].rig) {
			gaps.push_back(s[i].time - lastChange);
			lastChange = s[i].time;
		}
	}
	std::vector<double> dts;
	dts.reserve(n);
	for (size_t i = 1; i < n; ++i) dts.push_back(s[i].time - s[i - 1].time);
	const double dtSample = median(dts);
	double dtUpdate = dtSample;
	if (gaps.size() >= 8) {
		std::vector<double> tmp = gaps;
		const double med = median(tmp);
		double sum = 0;
		int cnt = 0;
		for (double g : gaps) if (g < 3.0 * med) { sum += g; ++cnt; }
		if (cnt > 0 && sum > 0) dtUpdate = sum / cnt;
	}
	// Telemetry published slower than we sample: a new value first seen at sample i was published
	// somewhere in the preceding interval, so its expected age is half of that.
	const bool slow = dtUpdate > 1.5 * dtSample;

	Track& tr = out.track;
	tr.t.reserve(gaps.size() * 2 + 4);
	tr.d.reserve(gaps.size() * 2 + 4);
	tr.push(s[0].time, s[0].rig);
	lastChange = s[0].time;
	for (size_t i = 1; i < n; ++i) {
		if (s[i].rig == s[i - 1].rig) continue;
		const double dt = s[i].time - s[i - 1].time;
		const double shift = slow ? 0.5 * std::min(dt, dtUpdate) : 0.0;
		if (s[i].time - lastChange > 2.5 * dtUpdate) {
			// the value was held: keep it flat until just before the change instead of ramping
			tr.push(slow ? s[i].time - shift - dtUpdate : s[i - 1].time, s[i - 1].rig);
		}
		tr.push(s[i].time - shift, s[i].rig);
		lastChange = s[i].time;
	}
	tr.push(s.back().time, s.back().rig);

	// usable window: keep clear of the ends so that every lag in range stays inside the track
	double w0 = out.t0, w1 = out.t1;
	if (out.t1 - out.t0 > 2.0 * kEdgeMargin + 1.0) {
		w0 += kEdgeMargin;
		w1 -= kEdgeMargin;
	}
	out.lo = 0;
	while (out.lo < n && s[out.lo].time < w0) ++out.lo;
	out.hi = n;
	while (out.hi > out.lo && s[out.hi - 1].time > w1) --out.hi;
	return out.hi > out.lo;
}

// ---- model ----------------------------------------------------------------------------------
struct FitSample {
	double t = 0;
	Vec3 p;
	Quat q;
};

struct Model {
	Vec3 c;          // COR position
	double psi = 0;  // heading
	Vec3 m;          // mount position
	Quat qm;         // mount orientation
	Dof g{1, 1, 1, 1, 1, 1};
	double L = 0;
};

struct Ctx {
	TrackerType type = TrackerType::Physical;
	double cp = 0;                 // constant pitch, degrees
	const Track* track = nullptr;
	std::vector<FitSample> s;
	int ex[kDofCount]{};           // excited DOFs (their gains are parameters)
	int nEx = 0;
	bool psiFree = false;
	double arm = kDefaultArm;
	double rho = 0;                // AR(1) coefficient per median sample interval
	double dtMed = 0.05;
	double huberK = 0;             // <= 0: plain least squares
	Vec3 cPrior;
	double kappa = 0;

	int P() const { return 9 + (psiFree ? 1 : 0) + nEx + 1; }
	Pose rig(const Dof& u) const { return VirtualTracker::rigPose(type, u, cp); }
};

// Residual e (6: position error in metres, rotation-vector error * arm) of one sample and,
// optionally, its Jacobian J[a * 6 + k] = d e[k] / d param[a].
void sampleResidual(const Ctx& cx, const Model& x, const FitSample& fs, double* e, double* J) {
	Dof d, slope;
	cx.track->at(fs.t - x.L, d, slope);
	Dof u;
	for (int j = 0; j < kDofCount; ++j) u[j] = x.g[j] * d[j];
	const Pose rig = cx.rig(u);
	const Quat qpsi = rotY(x.psi);
	const Quat qa = qpsi * rig.q;
	const Vec3 rm = rotate(rig.q, x.m);
	const Vec3 lever = rotate(qpsi, rig.p + rm);
	const Quat qmod = normalize(qa * x.qm);
	const Vec3 ep = fs.p - (x.c + lever);
	const Vec3 er = logRot(fs.q * conj(qmod)) * cx.arm;
	e[0] = ep.x; e[1] = ep.y; e[2] = ep.z;
	e[3] = er.x; e[4] = er.y; e[5] = er.z;
	if (!J) return;

	const int P = cx.P();
	std::fill(J, J + P * 6, 0.0);
	auto setCol = [J](int a, const Vec3& pos, const Vec3& rot) {
		double* c = J + a * 6;
		c[0] = pos.x; c[1] = pos.y; c[2] = pos.z;
		c[3] = rot.x; c[4] = rot.y; c[5] = rot.z;
	};
	const Vec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	for (int k = 0; k < 3; ++k) {
		setCol(k, -axes[k], {});
		setCol(3 + k, -rotate(qa, axes[k]), {});
		setCol(6 + k, {}, rotate(qmod, axes[k]) * -cx.arm);
	}
	int a = 9;
	if (cx.psiFree) {
		setCol(a, -cross({0, 1, 0}, lever), Vec3{0, -cx.arm, 0});
		++a;
	}
	const int aL = a + cx.nEx;
	constexpr double h = 1e-3;
	for (int i = 0; i < cx.nEx; ++i) {
		const int j = cx.ex[i];
		Dof u2 = u;
		u2[j] += h;
		const Pose rig2 = cx.rig(u2);
		const Vec3 dq = logRot(rig2.q * conj(rig.q)) * (1.0 / h);
		const Vec3 dp = (rig2.p - rig.p) * (1.0 / h) + cross(dq, rm);
		const Vec3 colP = -rotate(qpsi, dp);
		const Vec3 colR = rotate(qpsi, dq) * -cx.arm;
		setCol(a + i, colP * d[j], colR * d[j]);
		const double f = -x.g[j] * slope[j];
		double* cl = J + aL * 6;
		cl[0] += colP.x * f; cl[1] += colP.y * f; cl[2] += colP.z * f;
		cl[3] += colR.x * f; cl[4] += colR.y * f; cl[5] += colR.z * f;
	}
}

struct Accum {
	double JTJ[kMaxP * kMaxP];
	double JTr[kMaxP];
};

// AR(1) coefficient between fit sample i-1 and i (0 at the start and across gaps).
double rhoAt(const Ctx& cx, size_t i) {
	if (i == 0 || cx.rho <= 0) return 0;
	const double dt = cx.s[i].t - cx.s[i - 1].t;
	if (!(dt > 0) || dt > 5.0 * cx.dtMed) return 0;
	if (std::fabs(dt - cx.dtMed) < 0.02 * cx.dtMed) return cx.rho;
	return std::pow(cx.rho, dt / cx.dtMed);
}

// One pass over the fit set. Returns the robust cost; optionally accumulates the normal equations
// and reports the whitened residual norms / Huber weights per sample.
double pass(const Ctx& cx, const Model& x, Accum* acc, std::vector<double>* norms, std::vector<double>* weights) {
	const int P = cx.P();
	const size_t n = cx.s.size();
	if (acc) {
		std::fill(acc->JTJ, acc->JTJ + P * P, 0.0);
		std::fill(acc->JTr, acc->JTr + P, 0.0);
	}
	if (norms) norms->resize(n);
	if (weights) weights->resize(n);
	double bufE[2][6];
	double bufJ[2][kMaxP * 6];
	double r[6];
	double Jr[kMaxP * 6];
	double cost = 0;
	int cur = 0;
	for (size_t i = 0; i < n; ++i, cur ^= 1) {
		double* e = bufE[cur];
		double* J = bufJ[cur];
		sampleResidual(cx, x, cx.s[i], e, acc ? J : nullptr);
		const double rho = rhoAt(cx, i);
		const double* jr = J;
		if (rho > 0) {
			const double sc = 1.0 / std::sqrt(1.0 - rho * rho);
			const double* pe = bufE[cur ^ 1];
			for (int k = 0; k < 6; ++k) r[k] = (e[k] - rho * pe[k]) * sc;
			if (acc) {
				const double* pj = bufJ[cur ^ 1];
				for (int k = 0; k < P * 6; ++k) Jr[k] = (J[k] - rho * pj[k]) * sc;
				jr = Jr;
			}
		} else {
			for (int k = 0; k < 6; ++k) r[k] = e[k];
		}
		double nn = 0;
		for (int k = 0; k < 6; ++k) nn += r[k] * r[k];
		const double norm = std::sqrt(nn);
		double w = 1.0;
		if (cx.huberK > 0 && norm > cx.huberK) {
			w = cx.huberK / norm;
			cost += cx.huberK * norm - 0.5 * cx.huberK * cx.huberK;
		} else {
			cost += 0.5 * nn;
		}
		if (norms) (*norms)[i] = norm;
		if (weights) (*weights)[i] = w;
		if (acc) {
			for (int a = 0; a < P; ++a) {
				const double* ja = jr + a * 6;
				double g = 0;
				for (int k = 0; k < 6; ++k) g += ja[k] * r[k];
				acc->JTr[a] += w * g;
				for (int b = a; b < P; ++b) {
					const double* jb = jr + b * 6;
					double v = 0;
					for (int k = 0; k < 6; ++k) v += ja[k] * jb[k];
					acc->JTJ[a * P + b] += w * v;
				}
			}
		}
	}
	// weak prior on the COR position
	const Vec3 dc = x.c - cx.cPrior;
	cost += 0.5 * cx.kappa * dot(dc, dc);
	if (acc) {
		const double dcv[3] = {dc.x, dc.y, dc.z};
		for (int k = 0; k < 3; ++k) {
			acc->JTJ[k * P + k] += cx.kappa;
			acc->JTr[k] += cx.kappa * dcv[k];
		}
		for (int a = 0; a < P; ++a)
			for (int b = 0; b < a; ++b) acc->JTJ[a * P + b] = acc->JTJ[b * P + a];
	}
	return cost;
}

Model applyStep(const Ctx& cx, const Model& x, const double* delta) {
	Model y = x;
	y.c += Vec3{delta[0], delta[1], delta[2]};
	y.m += Vec3{delta[3], delta[4], delta[5]};
	y.qm = normalize(x.qm * expRot({delta[6], delta[7], delta[8]}));
	int a = 9;
	if (cx.psiFree) y.psi = wrapPi(x.psi + delta[a++]);
	for (int i = 0; i < cx.nEx; ++i) y.g[cx.ex[i]] += delta[a++];
	y.L = std::clamp(x.L + delta[a], -kMaxLatency, kMaxLatency);
	return y;
}

// Levenberg-Marquardt. `acc` holds the normal equations at the returned model.
void optimize(const Ctx& cx, Model& x, int maxIter, Accum& acc) {
	const int P = cx.P();
	double cost = pass(cx, x, &acc, nullptr, nullptr);
	double lambda = 1e-4;
	Accum trial;
	double A[kMaxP * kMaxP];
	double b[kMaxP];
	for (int it = 0; it < maxIter; ++it) {
		bool improved = false;
		double decrease = 0, stepMax = 0;
		for (int attempt = 0; attempt < 8; ++attempt) {
			for (int i = 0; i < P * P; ++i) A[i] = acc.JTJ[i];
			for (int i = 0; i < P; ++i) {
				A[i * P + i] = acc.JTJ[i * P + i] * (1.0 + lambda) + 1e-300;
				b[i] = -acc.JTr[i];
			}
			bool ok = cholSolve(A, P, b, 1);
			for (int i = 0; ok && i < P; ++i) ok = std::isfinite(b[i]);
			if (ok) {
				const Model xn = applyStep(cx, x, b);
				const double costN = pass(cx, xn, &trial, nullptr, nullptr);
				if (std::isfinite(costN) && costN <= cost) {
					decrease = cost - costN;
					stepMax = 0;
					for (int i = 0; i < P; ++i) stepMax = std::max(stepMax, std::fabs(b[i]));
					x = xn;
					acc = trial;
					cost = costN;
					lambda = std::max(lambda * 0.2, 1e-10);
					improved = true;
					break;
				}
			}
			lambda = std::min(lambda * 10.0, 1e8);
		}
		if (!improved) break;
		if (decrease <= 1e-9 * cost || stepMax < 1e-10) break;
	}
}

Pose neutralOf(const Ctx& cx, const Model& x) {
	Pose n = compose(Pose{x.c, rotY(x.psi)}, compose(cx.rig(Dof{}), Pose{x.m, x.qm}));
	n.q = normalize(n.q);
	return n;
}

void setMountFromNeutral(const Ctx& cx, Model& x, const Pose& neutral) {
	const Pose mount = compose(inverse(cx.rig(Dof{})), compose(inverse(Pose{x.c, rotY(x.psi)}), neutral));
	x.m = mount.p;
	x.qm = normalize(mount.q);
}

// Residual headset movement with the model of `r` applied (the pose the user would see with motion
// compensation), relative to the compensated neutral pose; and the raw movement relative to hmdNeutral.
void metrics(const Prepared& prep, TrackerType type, double cp, const AutocalResult& r,
             double& afterPos, double& afterRot, double* beforePos, double* beforeRot) {
	const std::vector<AutocalSample>& s = *prep.s;
	const size_t count = prep.hi - prep.lo;
	const size_t stride = std::max<size_t>(1, count / kEvalMax);
	const Pose cor{r.cor.p, normalize(r.cor.q)};
	const Pose corInv = inverse(cor);
	const Pose rig0 = VirtualTracker::rigPose(type, Dof{}, cp);
	const Pose neutral{r.hmdNeutral.p, normalize(r.hmdNeutral.q)};
	const Pose ref = compose(cor, compose(inverse(rig0), compose(corInv, neutral)));
	const double lat = std::isfinite(r.latency) ? std::clamp(r.latency, -kMaxLatency, kMaxLatency) : 0.0;
	double sp = 0, sr = 0, bp = 0, br = 0;
	size_t n = 0;
	for (size_t i = prep.lo; i < prep.hi; i += stride) {
		Dof d, slope;
		prep.track.at(s[i].time - lat, d, slope);
		for (int j = 0; j < kDofCount; ++j) d[j] *= r.gain[j];
		const Pose rig = VirtualTracker::rigPose(type, d, cp);
		const Pose hmd{s[i].hmd.p, normalize(s[i].hmd.q)};
		const Pose comp = compose(cor, compose(inverse(rig), compose(corInv, hmd)));
		sp += dot(comp.p - ref.p, comp.p - ref.p);
		const Vec3 rv = logRot(comp.q * conj(ref.q));
		sr += dot(rv, rv);
		bp += dot(hmd.p - neutral.p, hmd.p - neutral.p);
		const Vec3 rb = logRot(hmd.q * conj(neutral.q));
		br += dot(rb, rb);
		++n;
	}
	const double inv = n ? 1.0 / static_cast<double>(n) : 0.0;
	afterPos = std::sqrt(sp * inv);
	afterRot = std::sqrt(sr * inv);
	if (beforePos) *beforePos = std::sqrt(bp * inv);
	if (beforeRot) *beforeRot = std::sqrt(br * inv);
}

} // namespace

// ---- Autocal ----------------------------------------------------------------------------------
struct Autocal::Impl {
	TrackerSettings cfg;
	std::vector<AutocalSample> s;
	bool sorted = true;
	bool any = false;
	double tMin = 0, tMax = 0;
	Dof dMin{}, dMax{};
	Vec3 pMin, pMax;
	bool active[kDofCount]{}; // DOFs this tracker type actually uses

	Dof range() const {
		Dof r{};
		if (any) for (int j = 0; j < kDofCount; ++j) r[j] = dMax[j] - dMin[j];
		return r;
	}
	bool excited(int j) const {
		if (!any || !active[j]) return false;
		return dMax[j] - dMin[j] >= (isRotational(j) ? kRotExcitedDeg : kTransExcitedMm);
	}
};

Autocal::Autocal() : impl_(std::make_unique<Impl>()) { reset(TrackerSettings{}); }
Autocal::~Autocal() = default;

void Autocal::reset(const TrackerSettings& tracker) {
	Impl& im = *impl_;
	im.cfg = tracker;
	for (double* v : {&im.cfg.offsetForward, &im.cfg.offsetDown, &im.cfg.offsetRight, &im.cfg.offsetYaw, &im.cfg.constantPitch})
		if (!std::isfinite(*v)) *v = 0.0;
	im.s.clear();
	im.sorted = true;
	im.any = false;
	im.tMin = im.tMax = 0;
	im.dMin = im.dMax = Dof{};
	im.pMin = im.pMax = Vec3{};
	for (int j = 0; j < kDofCount; ++j) {
		Dof d{};
		d[j] = 1.0;
		const Pose p = VirtualTracker::rigPose(tracker.type, d, 0.0);
		im.active[j] = length(p.p) > 1e-9 || length(logRot(p.q)) > 1e-9;
	}
}

void Autocal::add(const AutocalSample& sample) {
	Impl& im = *impl_;
	if (!std::isfinite(sample.time) || !isFinite(sample.hmd.p) || !isFinite(sample.hmd.q)) return;
	if (!(dot(sample.hmd.q, sample.hmd.q) > 1e-12)) return;
	for (double v : sample.rig) if (!std::isfinite(v)) return;

	if (im.s.size() >= kMaxSamples) {
		// thin the older half to every second sample: old data gets sparser, never disappears
		const size_t half = im.s.size() / 2;
		size_t w = 0;
		for (size_t i = 0; i < half; i += 2) im.s[w++] = im.s[i];
		for (size_t i = half; i < im.s.size(); ++i) im.s[w++] = im.s[i];
		im.s.resize(w);
	}
	AutocalSample smp = sample;
	smp.hmd.q = normalize(smp.hmd.q);
	if (!im.s.empty() && smp.time < im.s.back().time) im.sorted = false;
	im.s.push_back(smp);

	if (!im.any) {
		im.any = true;
		im.tMin = im.tMax = smp.time;
		im.dMin = im.dMax = smp.rig;
		im.pMin = im.pMax = smp.hmd.p;
	} else {
		im.tMin = std::min(im.tMin, smp.time);
		im.tMax = std::max(im.tMax, smp.time);
		for (int j = 0; j < kDofCount; ++j) {
			im.dMin[j] = std::min(im.dMin[j], smp.rig[j]);
			im.dMax[j] = std::max(im.dMax[j], smp.rig[j]);
		}
		im.pMin = {std::min(im.pMin.x, smp.hmd.p.x), std::min(im.pMin.y, smp.hmd.p.y), std::min(im.pMin.z, smp.hmd.p.z)};
		im.pMax = {std::max(im.pMax.x, smp.hmd.p.x), std::max(im.pMax.y, smp.hmd.p.y), std::max(im.pMax.z, smp.hmd.p.z)};
	}
}

AutocalProgress Autocal::progress() const {
	const Impl& im = *impl_;
	AutocalProgress p;
	p.samples = static_cast<int>(im.s.size());
	p.duration = im.any ? im.tMax - im.tMin : 0.0;
	p.range = im.range();
	p.hmdTravel = im.any ? length(im.pMax - im.pMin) : 0.0;
	p.pitchExcited = im.excited(kPitch);
	p.rollExcited = im.excited(kRoll);
	p.yawExcited = im.excited(kYaw);
	p.readyToSolve = (p.pitchExcited || p.rollExcited || p.yawExcited) &&
	                 p.samples >= kMinSamples && p.duration >= kMinDuration;
	return p;
}

void Autocal::evaluate(const AutocalResult& result, double& rmsPos, double& rmsRot) const {
	const Impl& im = *impl_;
	rmsPos = rmsRot = 0;
	Prepared prep;
	if (!prepare(im.s, im.sorted, prep)) return;
	metrics(prep, im.cfg.type, im.cfg.constantPitch, result, rmsPos, rmsRot, nullptr, nullptr);
}

AutocalResult Autocal::solve() const {
	const Impl& im = *impl_;
	AutocalResult res;
	const TrackerType type = im.cfg.type;
	const double offYaw = im.cfg.offsetYaw * kDegToRad;
	res.samples = static_cast<int>(im.s.size());
	res.duration = im.any ? im.tMax - im.tMin : 0.0;
	res.telemetryRange = im.range();

	// ---- classification that needs no solving ----
	if (static_cast<int>(im.s.size()) < kMinSamples || !im.any || im.tMax - im.tMin < kMinDuration) {
		res.failure = AutocalFailure::TooFewSamples;
		return res;
	}
	Ctx cx;
	cx.type = type;
	cx.cp = im.cfg.constantPitch;
	const Dof range = im.range();
	bool rotEx = false;
	double rotTel = 0, transTel = 0;
	for (int j = 0; j < kDofCount; ++j) {
		if (!im.excited(j)) continue;
		cx.ex[cx.nEx++] = j;
		if (isRotational(j)) { rotEx = true; rotTel = std::max(rotTel, range[j]); }
		else transTel = std::max(transTel, range[j]);
	}
	if (cx.nEx == 0) {
		res.failure = AutocalFailure::NoRigMotion;
		return res;
	}

	Prepared prep;
	if (!prepare(im.s, im.sorted, prep)) {
		res.failure = AutocalFailure::TooFewSamples;
		return res;
	}
	cx.track = &prep.track;
	const std::vector<AutocalSample>& all = *prep.s;

	// ---- decimated fit set ----
	{
		const size_t count = prep.hi - prep.lo;
		const double winDur = all[prep.hi - 1].time - all[prep.lo].time;
		const int target = std::clamp(static_cast<int>(winDur * kFitRate), kFitMin, kFitMax);
		const size_t stride = std::max<size_t>(1, count / static_cast<size_t>(target));
		cx.s.reserve(count / stride + 1);
		for (size_t i = prep.lo; i < prep.hi; i += stride) cx.s.push_back({all[i].time, all[i].hmd.p, all[i].hmd.q});
		std::vector<double> dts;
		dts.reserve(cx.s.size());
		for (size_t i = 1; i < cx.s.size(); ++i) dts.push_back(cx.s[i].t - cx.s[i - 1].t);
		cx.dtMed = std::max(median(dts), 1e-4);
	}
	const size_t n = cx.s.size();
	if (n < 50) {
		res.failure = AutocalFailure::TooFewSamples;
		return res;
	}

	// ---- translation DOFs that merely follow the rotations are not fitted ----
	// Some motion software (SimHub) publishes translations that are a deterministic function of
	// the rotation angles (lever arm of the seat base). Their gain is confounded with the COR
	// position, so a translation gain is only solved when the part of its telemetry that is not
	// explained by a quadratic function of the excited rotation angles is itself excited.
	if (rotEx) {
		int rot[3], nRot = 0;
		for (int a = 0; a < cx.nEx; ++a) if (isRotational(cx.ex[a])) rot[nRot++] = cx.ex[a];
		const int nq = 1 + nRot + nRot * (nRot + 1) / 2;
		std::vector<double> reg(n * static_cast<size_t>(nq));
		std::vector<Dof> tel(n);
		for (size_t i = 0; i < n; ++i) {
			Dof slope;
			prep.track.at(cx.s[i].t, tel[i], slope);
			double* xr = &reg[i * static_cast<size_t>(nq)];
			int c = 0;
			xr[c++] = 1.0;
			for (int a = 0; a < nRot; ++a) xr[c++] = tel[i][rot[a]];
			for (int a = 0; a < nRot; ++a)
				for (int b = a; b < nRot; ++b) xr[c++] = tel[i][rot[a]] * tel[i][rot[b]];
		}
		int keep = 0;
		for (int a = 0; a < cx.nEx; ++a) {
			const int j = cx.ex[a];
			bool independent = true;
			if (!isRotational(j)) {
				double A[kMaxP * kMaxP] = {};
				double b[kMaxP] = {};
				for (size_t i = 0; i < n; ++i) {
					const double* xr = &reg[i * static_cast<size_t>(nq)];
					for (int p = 0; p < nq; ++p) {
						b[p] += xr[p] * tel[i][j];
						for (int q = 0; q < nq; ++q) A[p * nq + q] += xr[p] * xr[q];
					}
				}
				for (int p = 0; p < nq; ++p) A[p * nq + p] = A[p * nq + p] * (1.0 + 1e-9) + 1e-12;
				if (cholSolve(A, nq, b, 1)) {
					double lo = 1e300, hi = -1e300;
					for (size_t i = 0; i < n; ++i) {
						const double* xr = &reg[i * static_cast<size_t>(nq)];
						double v = tel[i][j];
						for (int p = 0; p < nq; ++p) v -= xr[p] * b[p];
						lo = std::min(lo, v);
						hi = std::max(hi, v);
					}
					independent = hi - lo >= kTransExcitedMm;
				}
			}
			if (independent) cx.ex[keep++] = j;
		}
		cx.nEx = keep;
	}

	// ---- mean headset pose and how much it moved ----
	Vec3 pBar;
	Quat qBar;
	{
		double w = 0, qx = 0, qy = 0, qz = 0;
		const Quat q0 = cx.s[0].q;
		for (const FitSample& fs : cx.s) {
			pBar += fs.p;
			const double sgn = dot(fs.q, q0) < 0 ? -1.0 : 1.0;
			w += sgn * fs.q.w; qx += sgn * fs.q.x; qy += sgn * fs.q.y; qz += sgn * fs.q.z;
		}
		pBar = pBar * (1.0 / static_cast<double>(n));
		qBar = normalize(Quat{w, qx, qy, qz});
	}
	std::vector<Vec3> omega(n); // rotation of each sample relative to the mean, world frame
	double hmdPosRms = 0, hmdRotRms = 0;
	for (size_t i = 0; i < n; ++i) {
		omega[i] = logRot(cx.s[i].q * conj(qBar));
		hmdRotRms += dot(omega[i], omega[i]);
		hmdPosRms += dot(cx.s[i].p - pBar, cx.s[i].p - pBar);
	}
	hmdPosRms = std::sqrt(hmdPosRms / static_cast<double>(n));
	hmdRotRms = std::sqrt(hmdRotRms / static_cast<double>(n));
	{
		// equivalent peak-to-peak of a sinusoid with the same RMS
		const double spanRotDeg = 2.0 * std::sqrt(2.0) * hmdRotRms * kRadToDeg;
		const double spanPosMm = 2.0 * std::sqrt(2.0) * hmdPosRms * 1000.0;
		const bool moved = (rotEx && spanRotDeg >= kMinHmdMotion * rotTel) ||
		                   (transTel > 0 && spanPosMm >= kMinHmdMotion * transTel);
		if (!moved) {
			res.failure = AutocalFailure::NoHeadsetMotion;
			return res;
		}
	}

	const double psi0 = wrapPi(yawAngle(qBar) + offYaw); // heading implied by the configured offsets
	cx.cPrior = corFromOffsets({pBar, qBar}, im.cfg.offsetForward, im.cfg.offsetDown, im.cfg.offsetRight, im.cfg.offsetYaw).p;
	cx.kappa = sq(1e-3 / kCorPriorSigma);

	// ---- initial guess: lagged linear regression of the small pose changes on the telemetry ----
	Model x;
	{
		const int nr = cx.nEx + 1;
		double coef[(kDofCount + 1) * 6];
		auto regress = [&](double lag, double* out) -> double {
			double A[(kDofCount + 1) * (kDofCount + 1)] = {};
			double B[(kDofCount + 1) * 6] = {};
			double rhs[(kDofCount + 1) * 6];
			double yy = 0;
			double xr[kDofCount + 1];
			for (size_t i = 0; i < n; ++i) {
				Dof d, slope;
				prep.track.at(cx.s[i].t - lag, d, slope);
				xr[0] = 1.0;
				for (int a = 0; a < cx.nEx; ++a) xr[a + 1] = d[cx.ex[a]];
				const Vec3 dp = cx.s[i].p - pBar;
				const Vec3 w = omega[i] * kDefaultArm;
				const double y[6] = {dp.x, dp.y, dp.z, w.x, w.y, w.z};
				for (int k = 0; k < 6; ++k) yy += y[k] * y[k];
				for (int a = 0; a < nr; ++a) {
					for (int b = 0; b < nr; ++b) A[a * nr + b] += xr[a] * xr[b];
					for (int k = 0; k < 6; ++k) B[a * 6 + k] += xr[a] * y[k];
				}
			}
			for (int a = 0; a < nr; ++a) A[a * nr + a] = A[a * nr + a] * (1.0 + 1e-9) + 1e-12;
			for (int i = 0; i < nr * 6; ++i) rhs[i] = B[i];
			if (!cholSolve(A, nr, rhs, 6)) {
				for (int i = 0; i < nr * 6; ++i) out[i] = 0;
				return yy;
			}
			double ss = yy;
			for (int i = 0; i < nr * 6; ++i) { ss -= rhs[i] * B[i]; out[i] = rhs[i]; }
			return ss;
		};
		constexpr int kLags = 21;
		constexpr double kLagStep = 2.0 * kMaxLatency / (kLags - 1);
		double ss[kLags];
		int best = 0;
		for (int i = 0; i < kLags; ++i) {
			ss[i] = regress(-kMaxLatency + i * kLagStep, coef);
			if (ss[i] < ss[best]) best = i;
		}
		double lag = -kMaxLatency + best * kLagStep;
		if (best > 0 && best < kLags - 1) {
			const double den = ss[best - 1] - 2.0 * ss[best] + ss[best + 1];
			if (den > 0) lag += std::clamp(0.5 * (ss[best - 1] - ss[best + 1]) / den, -0.5, 0.5) * kLagStep;
		}
		regress(lag, coef);
		x.L = lag;

		// first-order rig response per unit of each DOF, in the rig frame
		Vec3 aRot[kDofCount], aPos[kDofCount];
		const Pose rig0 = VirtualTracker::rigPose(type, Dof{}, 0.0);
		for (int j = 0; j < kDofCount; ++j) {
			Dof d{};
			d[j] = 1e-3;
			const Pose p = VirtualTracker::rigPose(type, d, 0.0);
			aRot[j] = logRot(p.q * conj(rig0.q)) * 1e3;
			aPos[j] = (p.p - rig0.p) * 1e3;
		}
		// heading: world-space rotation axes seen during pitch / roll, modulo 180 degrees
		double c2 = 0, s2 = 0;
		for (int a = 0; a < cx.nEx; ++a) {
			const int j = cx.ex[a];
			if (j != kPitch && j != kRoll) continue;
			const double* cf = coef + (a + 1) * 6;
			const Vec3 b{cf[3] / kDefaultArm, cf[4] / kDefaultArm, cf[5] / kDefaultArm};
			const double cr = aRot[j].z * b.x - aRot[j].x * b.z;
			const double dt = aRot[j].x * b.x + aRot[j].z * b.z;
			if (cr == 0.0 && dt == 0.0) continue;
			const double pj = std::atan2(cr, dt);
			const double w = (b.x * b.x + b.z * b.z) * range[j] * range[j];
			c2 += w * std::cos(2.0 * pj);
			s2 += w * std::sin(2.0 * pj);
		}
		cx.psiFree = (c2 != 0.0 || s2 != 0.0) && std::isfinite(c2) && std::isfinite(s2);
		if (cx.psiFree) {
			// the 180 degree ambiguity (heading flipped, pitch and roll inverted) is resolved by
			// assuming the user faces roughly forward in the rig
			x.psi = 0.5 * std::atan2(s2, c2);
			if (std::fabs(wrapPi(x.psi - psi0)) > 0.5 * kPi) x.psi = wrapPi(x.psi + kPi);
		} else {
			x.psi = psi0;
		}
		const Quat qpsi = rotY(x.psi);
		for (int a = 0; a < cx.nEx; ++a) {
			const int j = cx.ex[a];
			const double* cf = coef + (a + 1) * 6;
			double g = 1.0;
			if (isRotational(j)) {
				const Vec3 b{cf[3] / kDefaultArm, cf[4] / kDefaultArm, cf[5] / kDefaultArm};
				const double den = dot(aRot[j], aRot[j]);
				if (den > 0) g = dot(b, rotate(qpsi, aRot[j])) / den;
			} else {
				const Vec3 b{cf[0], cf[1], cf[2]};
				const double den = dot(aPos[j], aPos[j]);
				if (den > 0) g = dot(b, rotate(qpsi, aPos[j])) / den;
			}
			if (!std::isfinite(g)) g = 1.0;
			const double mag = std::clamp(std::fabs(g), 0.05, 10.0);
			x.g[j] = g < 0 ? -mag : mag;
		}

		// mount orientation, then COR position and mount position by linear least squares
		double A[36] = {};
		double b6[6] = {};
		double qw = 0, qx = 0, qy = 0, qz = 0;
		Quat qRef;
		for (size_t i = 0; i < n; ++i) {
			Dof d, slope;
			prep.track.at(cx.s[i].t - x.L, d, slope);
			for (int j = 0; j < kDofCount; ++j) d[j] *= x.g[j];
			const Pose rig = cx.rig(d);
			const Quat qa = qpsi * rig.q;
			const Quat qmi = conj(qa) * cx.s[i].q;
			if (i == 0) qRef = qmi;
			const double sgn = dot(qmi, qRef) < 0 ? -1.0 : 1.0;
			qw += sgn * qmi.w; qx += sgn * qmi.x; qy += sgn * qmi.y; qz += sgn * qmi.z;
			const Vec3 y = cx.s[i].p - rotate(qpsi, rig.p);
			const Vec3 cols[3] = {rotate(qa, {1, 0, 0}), rotate(qa, {0, 1, 0}), rotate(qa, {0, 0, 1})};
			const double yv[3] = {y.x, y.y, y.z};
			for (int k = 0; k < 3; ++k) {
				A[k * 6 + k] += 1.0;
				A[(3 + k) * 6 + 3 + k] += 1.0;
				b6[k] += yv[k];
				b6[3 + k] += dot(cols[k], y);
				const double cv[3] = {cols[k].x, cols[k].y, cols[k].z};
				for (int r = 0; r < 3; ++r) {
					A[r * 6 + 3 + k] += cv[r];
					A[(3 + k) * 6 + r] += cv[r];
				}
			}
		}
		x.qm = normalize(Quat{qw, qx, qy, qz});
		for (int k = 0; k < 6; ++k) A[k * 6 + k] *= 1.0 + 1e-6;
		if (cholSolve(A, 6, b6, 1)) {
			x.c = {b6[0], b6[1], b6[2]};
			x.m = {b6[3], b6[4], b6[5]};
		} else {
			x.c = cx.cPrior;
			x.m = rotate(conj(qpsi), pBar - x.c);
		}
	}

	// ---- stage 1: robust fit, noise treated as white ----
	Accum acc;
	std::vector<double> norms, weights, tmp;
	cx.rho = 0;
	cx.arm = kDefaultArm;
	cx.huberK = 0;
	pass(cx, x, nullptr, &norms, nullptr);
	tmp = norms;
	cx.huberK = std::max(3.0 * median(tmp), 1e-7);
	optimize(cx, x, 8, acc);

	// ---- stage 2: AR(1)-whitened residuals, position / rotation balanced by their noise ----
	{
		std::vector<double> e(n * 6);
		for (size_t i = 0; i < n; ++i) sampleResidual(cx, x, cx.s[i], &e[i * 6], nullptr);
		double num = 0, den0 = 0, den1 = 0;
		for (size_t i = 1; i < n; ++i) {
			const double dt = cx.s[i].t - cx.s[i - 1].t;
			if (!(dt > 0) || dt > 5.0 * cx.dtMed) continue;
			for (int k = 0; k < 6; ++k) {
				num += e[i * 6 + k] * e[(i - 1) * 6 + k];
				den0 += sq(e[i * 6 + k]);
				den1 += sq(e[(i - 1) * 6 + k]);
			}
		}
		const double den = std::sqrt(den0 * den1);
		cx.rho = den > 1e-30 ? std::clamp(num / den, 0.0, kRhoMax) : 0.0;
		// whitened noise levels of the position and rotation parts
		std::vector<double> np, nrot;
		np.reserve(n);
		nrot.reserve(n);
		for (size_t i = 0; i < n; ++i) {
			const double rho = rhoAt(cx, i);
			double a = 0, b = 0;
			for (int k = 0; k < 6; ++k) {
				const double v = rho > 0 ? e[i * 6 + k] - rho * e[(i - 1) * 6 + k] : e[i * 6 + k];
				(k < 3 ? a : b) += v * v;
			}
			if (rho > 0 || cx.rho <= 0) { np.push_back(std::sqrt(a)); nrot.push_back(std::sqrt(b) / cx.arm); }
		}
		const double mp = median(np), mr = median(nrot);
		if (mr > 1e-9 && mp > 1e-9) cx.arm = std::clamp(mp / mr, 0.05, 1.5);
	}
	cx.huberK = 0;
	pass(cx, x, nullptr, &norms, nullptr);
	tmp = norms;
	double med = median(tmp);
	cx.huberK = std::max(2.0 * med, 1e-7);
	cx.kappa = sq(std::max(med / 2.3, kNoiseFloor) / kCorPriorSigma);
	optimize(cx, x, 12, acc);

	// Heading not observable (no pitch / roll movement): it follows the configured yaw offset
	// relative to the *neutral* headset pose, which is only known now.
	if (!cx.psiFree) {
		const Pose hn = neutralOf(cx, x);
		const double psiN = wrapPi(yawAngle(hn.q) + offYaw);
		if (std::fabs(wrapPi(psiN - x.psi)) > 1e-12) {
			x.psi = psiN;
			setMountFromNeutral(cx, x, hn);
			optimize(cx, x, 4, acc);
		}
	}

	// ---- statistics at the solution ----
	pass(cx, x, &acc, &norms, &weights);
	tmp = norms;
	med = median(tmp);
	const double sigma = std::max(med / 2.3, kNoiseFloor); // chi(6) median = 2.3 sigma
	double ssAfter = 0, ssNull = 0;
	{
		// whitened movement of the headset about its mean pose, with the same weights
		double prev[6] = {};
		for (size_t i = 0; i < n; ++i) {
			const Vec3 dp = cx.s[i].p - pBar;
			const Vec3 w = omega[i] * cx.arm;
			const double e[6] = {dp.x, dp.y, dp.z, w.x, w.y, w.z};
			const double rho = rhoAt(cx, i);
			const double sc = rho > 0 ? 1.0 / std::sqrt(1.0 - rho * rho) : 1.0;
			double nn = 0;
			for (int k = 0; k < 6; ++k) {
				nn += sq((e[k] - rho * prev[k]) * sc);
				prev[k] = e[k];
			}
			ssNull += weights[i] * nn;
			ssAfter += weights[i] * norms[i] * norms[i];
		}
	}
	const double explained = ssNull > 0 ? 1.0 - ssAfter / ssNull : 0.0;

	// ---- observability of the COR position (rig frame: right, up, forward) ----
	const int P = cx.P();
	const Quat qpsi = rotY(x.psi);
	double corStd[3] = {1e9, 1e9, 1e9};
	{
		const int no = P - 3;
		double Aoo[kMaxP * kMaxP];
		double X[kMaxP * 3];
		for (int i = 0; i < no; ++i) {
			for (int j = 0; j < no; ++j) Aoo[i * no + j] = acc.JTJ[(3 + i) * P + 3 + j];
			Aoo[i * no + i] = Aoo[i * no + i] * (1.0 + 1e-10) + 1e-300;
			for (int k = 0; k < 3; ++k) X[i * 3 + k] = acc.JTJ[(3 + i) * P + k];
		}
		if (cholSolve(Aoo, no, X, 3)) {
			double S[3][3];
			for (int a = 0; a < 3; ++a)
				for (int b = 0; b < 3; ++b) {
					double v = acc.JTJ[a * P + b];
					for (int i = 0; i < no; ++i) v -= acc.JTJ[a * P + 3 + i] * X[i * 3 + b];
					S[a][b] = v;
				}
			for (int a = 0; a < 3; ++a)
				for (int b = a + 1; b < 3; ++b) S[a][b] = S[b][a] = 0.5 * (S[a][b] + S[b][a]);
			double w[3], V[3][3];
			eigenSym3(S, w, V);
			const double wMax = std::max({w[0], w[1], w[2]});
			const Vec3 axes[3] = {rotate(qpsi, {1, 0, 0}), {0, 1, 0}, rotate(qpsi, {0, 0, -1})};
			for (int k = 0; k < 3; ++k) {
				double var = 0;
				for (int j = 0; j < 3; ++j) {
					const double proj = axes[k].x * V[0][j] + axes[k].y * V[1][j] + axes[k].z * V[2][j];
					const double lam = w[j] > 1e-12 * wMax && w[j] > 0 ? w[j] : 1e-300;
					var += proj * proj / lam;
				}
				corStd[k] = sigma * std::sqrt(var);
			}
		}
	}
	const bool pe = im.excited(kPitch), re = im.excited(kRoll), ye = im.excited(kYaw);
	res.corRightDetermined = (re || ye) && corStd[0] < kCorStdMax;
	res.corUpDetermined = (pe || re) && corStd[1] < kCorStdMax;
	res.corForwardDetermined = (pe || ye) && corStd[2] < kCorStdMax;

	// ---- assemble the result ----
	const Pose neutral = neutralOf(cx, x);
	res.hmdNeutral = neutral;
	{
		const Pose prior = corFromOffsets(neutral, im.cfg.offsetForward, im.cfg.offsetDown, im.cfg.offsetRight, im.cfg.offsetYaw);
		const Vec3 axes[3] = {rotate(qpsi, {1, 0, 0}), {0, 1, 0}, rotate(qpsi, {0, 0, -1})};
		const bool det[3] = {res.corRightDetermined, res.corUpDetermined, res.corForwardDetermined};
		bool changed = false;
		for (int k = 0; k < 3; ++k) {
			if (det[k]) continue;
			x.c += axes[k] * dot(prior.p - x.c, axes[k]);
			changed = true;
		}
		if (changed) setMountFromNeutral(cx, x, neutral);
	}
	res.cor = {x.c, qpsi};
	{
		const Quat yh = yawOnly(neutral.q);
		const Vec3 t = rotate(conj(yh), x.c - neutral.p);
		res.offsetRight = t.x * 100.0;
		res.offsetDown = -t.y * 100.0;
		res.offsetForward = -t.z * 100.0;
		res.offsetYaw = wrapPi(x.psi - yawAngle(neutral.q)) * kRadToDeg;
	}
	res.gain = x.g;
	for (int a = 0; a < cx.nEx; ++a) res.solved[cx.ex[a]] = true;
	res.latency = std::clamp(x.L, -kMaxLatency, kMaxLatency);
	metrics(prep, type, cx.cp, res, res.rmsAfter, res.rmsRotAfter, &res.rmsBefore, &res.rmsRotBefore);

	// ---- plausibility ----
	// Every check is evaluated, so that the log and the user are told all that was wrong with the recording.
	const bool finite = isFinite(res.cor.p) && isFinite(res.cor.q) && isFinite(res.hmdNeutral.p) && isFinite(res.hmdNeutral.q) &&
	                    std::isfinite(res.latency) && std::isfinite(res.rmsAfter) && std::isfinite(res.rmsRotAfter) &&
	                    std::isfinite(explained);
	if (!finite) res.rejected |= kAutocalRejectNotFinite;
	for (int a = 0; a < cx.nEx; ++a) {
		const double g = std::fabs(x.g[cx.ex[a]]);
		if (!(g >= kGainMin && g <= kGainMax)) res.rejected |= kAutocalRejectGain;
	}
	res.explained = std::isfinite(explained) ? std::clamp(explained, 0.0, 1.0) : 0.0;
	res.corDistance = finite ? length(res.cor.p - res.hmdNeutral.p) : 0.0;
	if (finite && res.corDistance > kMaxCorDistance) res.rejected |= kAutocalRejectCorDistance;
	if (finite && explained < kMinExplained) res.rejected |= kAutocalRejectExplained;
	if (res.rejected) res.failure = AutocalFailure::Inconsistent;
	return res;
}

// ---- reporting --------------------------------------------------------------------------------
namespace {

const char* const kDofName[kDofCount] = {"sway", "surge", "heave", "yaw", "roll", "pitch"};

void appendf(std::string& out, const char* format, ...) {
	char buffer[256];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	out += buffer;
}

} // namespace

std::string autocalFailureReason(const AutocalResult& r) {
	std::string out;
	auto part = [&out]() -> std::string& {
		if (!out.empty()) out += "; ";
		return out;
	};
	switch (r.failure) {
	case AutocalFailure::None: break;
	case AutocalFailure::TooFewSamples: appendf(out, "the recording is too short (%d samples in %.1f s)", r.samples, r.duration); break;
	case AutocalFailure::NoRigMotion: out = "the motion software reported no movement"; break;
	case AutocalFailure::NoHeadsetMotion: out = "the motion software reported movement but the headset did not move with it"; break;
	case AutocalFailure::Inconsistent:
		if (r.rejected & kAutocalRejectExplained)
			appendf(part(), "the rig's movement explains only %.0f %% of the headset's movement (needs %.0f %%)", r.explained * 100.0,
			        kAutocalMinExplained * 100.0);
		if (r.rejected & kAutocalRejectGain)
			for (int j = 0; j < kDofCount; ++j) {
				const double g = std::fabs(r.gain[j]);
				if (r.solved[j] && !(g >= kAutocalGainMin && g <= kAutocalGainMax))
					appendf(part(), "%s moves %.2f times what is reported (allowed %.1f to %.0f)", kDofName[j], r.gain[j], kAutocalGainMin,
					        kAutocalGainMax);
			}
		if (r.rejected & kAutocalRejectCorDistance)
			appendf(part(), "the reference point came out %.1f m from the headset (limit %.0f m)", r.corDistance, kAutocalMaxCorDistance);
		if (r.rejected & kAutocalRejectNotFinite) part() += "the fit gave no usable numbers";
		if (out.empty()) out = "the headset did not follow the rig";
		break;
	}
	return out;
}

std::string autocalSummary(const AutocalResult& r) {
	std::string out = r.ok() ? "solved" : "FAILED - " + autocalFailureReason(r);
	const bool fitted = r.ok() || r.rejected != 0;
	if (fitted) {
		appendf(out, " | headset movement %.1f -> %.1f mm RMS, %.2f -> %.2f deg, explained %.0f %%", r.rmsBefore * 1000.0, r.rmsAfter * 1000.0,
		        r.rmsRotBefore * kRadToDeg, r.rmsRotAfter * kRadToDeg, r.explained * 100.0);
		out += " | gains";
		bool any = false;
		for (int j = 0; j < kDofCount; ++j)
			if (r.solved[j]) {
				appendf(out, " %s %.3f", kDofName[j], r.gain[j]);
				any = true;
			}
		if (!any) out += " none solved";
		appendf(out, " | latency %.0f ms | reference point %.2f m from the headset (%s%s%s determined)", r.latency * 1000.0, r.corDistance,
		        r.corRightDetermined ? "right " : "", r.corUpDetermined ? "up " : "", r.corForwardDetermined ? "forward" : "");
	}
	appendf(out, " | %d samples in %.1f s | telemetry range yaw %.1f roll %.1f pitch %.1f deg, sway %.0f surge %.0f heave %.0f mm", r.samples,
	        r.duration, r.telemetryRange[kYaw], r.telemetryRange[kRoll], r.telemetryRange[kPitch], r.telemetryRange[kSway],
	        r.telemetryRange[kSurge], r.telemetryRange[kHeave]);
	return out;
}

} // namespace ovrmc
