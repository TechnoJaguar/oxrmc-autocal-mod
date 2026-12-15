/* Mapping curve, ported from opentrack's spline/spline.cpp.
 *
 * Copyright (c) 2012-2019, Stanislaw Halik <sthalik@misaki.pl>
 *
 * Permission to use, copy, modify, and/or distribute this
 * software for any purpose with or without fee is hereby granted,
 * provided that the above copyright notice and this permission
 * notice appear in all copies.
 */
#include "spline.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <utility>

namespace ovrmc::screen {

namespace {

int iround(double x) { return static_cast<int>(std::lround(x)); }

// real roots of a·t³ + b·t² + c·t + d = 0
unsigned solveCubic(double a, double b, double c, double d, double roots[3]) {
	// relative threshold for degree reduction; a vanishing leading
	// coefficient makes the normalized coefficients blow up
	constexpr double eps = 1e-9;
	const double scale = std::max({std::fabs(a), std::fabs(b), std::fabs(c)});

	if (!(scale > 1e-12)) return 0; // constant

	if (std::fabs(a) <= eps * scale) {
		if (std::fabs(b) <= eps * scale) { // linear
			roots[0] = -d / c;
			return 1;
		}
		const double disc = c * c - 4 * b * d; // quadratic
		if (disc < 0) return 0;
		const double q = -.5 * (c + std::copysign(std::sqrt(disc), c));
		roots[0] = q / b;
		roots[1] = q != 0 ? d / q : -c / b - roots[0];
		return 2;
	}

	// depressed cubic u³ + pu + q, t = u - B/3
	const double B = b / a, C = c / a, D = d / a;
	const double ofs = B / 3;
	const double p = C - B * B / 3;
	const double q = B * (2 * B * B - 9 * C) / 27 + D;
	const double disc = q * q / 4 + p * p * p / 27;

	if (disc > 0) { // one real root (Cardano)
		const double s = std::sqrt(disc);
		roots[0] = std::cbrt(-q / 2 + s) + std::cbrt(-q / 2 - s) - ofs;
		return 1;
	}
	if (p >= 0) { // disc <= 0 forces p ~ 0 here: triple root
		roots[0] = std::cbrt(-q) - ofs;
		return 1;
	}
	// three real roots (Viète's trigonometric method)
	const double m = 2 * std::sqrt(-p / 3);
	const double theta = std::acos(std::clamp(3 * q / (p * m), -1., 1.)) / 3;
	for (unsigned k = 0; k < 3; k++) roots[k] = m * std::cos(theta - 2 * std::numbers::pi * k / 3) - ofs;
	return 3;
}

// largest t in [0, 1] with x(t) = X on a catmull-rom segment given its
// polynomial coefficients (same layout as `cx' below), or -1 if none.
// x(0) and x(1) are the segment endpoints, so for X between them a root
// exists; the largest one is taken so that for a non-monotonic x(t) the
// later part of the curve wins, like the overwriting sampler did.
double solveSegmentTime(const double cx[4], double X) {
	double roots[3];
	const unsigned n = solveCubic(cx[3] / 2, cx[2] / 2, cx[1] / 2, cx[0] / 2 - X, roots);
	constexpr double eps = 1e-4;
	double t = -1;
	for (unsigned i = 0; i < n; i++)
		if (roots[i] >= -eps && roots[i] <= 1 + eps) t = std::max(t, std::clamp(roots[i], 0., 1.));
	return t;
}

bool sortFn(const SplinePoint& one, const SplinePoint& two) { return one.x < two.x; }

} // namespace

Spline::Spline() : data_(kValueCount, 0.0) { updateInterpData(); }

Spline::Spline(std::vector<SplinePoint> points, int clampX, int clampY) : data_(kValueCount, 0.0) {
	set(std::move(points), clampX, clampY);
}

void Spline::set(std::vector<SplinePoint> points, int clampX, int clampY) {
	std::stable_sort(points.begin(), points.end(), sortFn);
	// Every edit in the app re-applies the whole profile: 12 curves of 16384 buckets each, on the engine's
	// lock. A curve that did not change keeps its table.
	if (points == points_ && clampX == clampX_ && clampY == clampY_) return;
	points_ = std::move(points);
	clampX_ = clampX;
	clampY_ = clampY;
	updateInterpData();
}

void Spline::setClamp(int clampX, int clampY) {
	clampX_ = clampX;
	clampY_ = clampY;
	updateInterpData();
}

void Spline::clear() {
	points_.clear();
	updateInterpData();
}

double Spline::value(double x) const {
	if (!std::isfinite(x)) return 0;
	// Port note: opentrack truncates q towards zero, which for negative input extrapolates from
	// the wrong pair of buckets (an asymmetry of ~1e-6). Evaluating |x| and restoring the sign
	// makes the curve exactly odd.
	const double q = std::fabs(x) * bucketSizeCoefficient(points_);
	const double sign = x < 0 ? -1.0 : 1.0;
	if (q >= static_cast<double>(kValueCount)) return sign * valueInternal(static_cast<int>(kValueCount));
	const int xi = static_cast<int>(q);
	const double yi = valueInternal(xi);
	const double yiplus1 = valueInternal(xi + 1);
	const double f = (q - xi);
	return sign * (yiplus1 * f + yi * (1 - f)); // at least do a linear interpolation.
}

double Spline::valueInternal(int x) const {
	const double sign = x > 0 ? 1.0 : (x < 0 ? -1.0 : 0.0);
	x = std::abs(x);
	const double ret = data_[std::min(static_cast<unsigned>(x), kValueCount - 1)];
	return sign * std::clamp(ret, 0.0, 1000.0);
}

void Spline::ensureInBounds(const std::vector<SplinePoint>& points, int i, double& x, double& y) {
	const int sz = static_cast<int>(points.size());
	if (i < 0 || sz == 0) {
		x = 0;
		y = 0;
	} else if (i < sz) {
		x = points[static_cast<size_t>(i)].x;
		y = points[static_cast<size_t>(i)].y;
	} else {
		x = points[static_cast<size_t>(sz - 1)].x;
		y = points[static_cast<size_t>(sz - 1)].y;
	}
}

int Spline::elementCount(const std::vector<SplinePoint>& points, double maxInput) {
	const int sz = static_cast<int>(points.size());
	for (int k = sz - 1; k >= 0; k--) {
		const SplinePoint& pt = points[static_cast<size_t>(k)];
		if (maxInput > 1e-4 && pt.x - 1e-4 >= maxInput) return k;
	}
	return sz;
}

void Spline::updateInterpData() {
	std::vector<SplinePoint> list = points_;
	ensureValid(list);
	int sz = static_cast<int>(list.size());

	if (list.empty()) list.insert(list.begin(), SplinePoint{maxInput(), maxOutput()});

	const double c = bucketSizeCoefficient(list);
	const double cf = c;

	std::fill(data_.begin(), data_.end(), 0.0);

	if (sz < 2) { // lerp only
		const SplinePoint& pt = list[0];
		const double x = pt.x;
		const double y = pt.y;
		const unsigned max = std::clamp(static_cast<unsigned>(std::max(0, iround(x * c))), 1u, kValueCount - 1);

		for (unsigned k = 0; k <= max; k++) data_[k] = y * k / max; // no need for bresenham
		for (unsigned k = max + 1; k < kValueCount; k++) data_[k] = y; // flat extension past the last point
	} else {
		if (list[0].x > 1e-6) {
			double zeroPos = 0;
			while (list.size() > 1 && list[0].y <= 1e-6) {
				zeroPos = list[0].x;
				list.erase(list.begin());
			}
			list.insert(list.begin(), SplinePoint{zeroPos, 0});
			sz = static_cast<int>(list.size());
		}

		for (int i = 0; i + 1 < sz; i++) {
			double p0x, p1x, p2x, p3x;
			double p0y, p1y, p2y, p3y;

			ensureInBounds(list, i - 1, p0x, p0y);
			ensureInBounds(list, i + 0, p1x, p1y);
			ensureInBounds(list, i + 1, p2x, p2y);
			ensureInBounds(list, i + 2, p3x, p3y);

			const double cx[4] = {
				2 * p1x,                               // 1
				-p0x + p2x,                            // t
				2 * p0x - 5 * p1x + 4 * p2x - p3x,     // t^2
				-p0x + 3 * p1x - 3 * p2x + p3x,        // t3
			};
			const double cy[4] = {
				2 * p1y,                               // 1
				-p0y + p2y,                            // t
				2 * p0y - 5 * p1y + 4 * p2y - p3y,     // t^2
				-p0y + 3 * p1y - 3 * p2y + p3y,        // t3
			};

			// `value' reads data[k] as the value at x = k/c exactly, so evaluate the
			// curve per bucket: solve x(t) = k/c for t in closed form, then take y(t)
			const unsigned start = static_cast<unsigned>(std::ceil(p1x * cf));
			const unsigned end = std::min(kValueCount - 1, static_cast<unsigned>(std::floor(p2x * cf)));

			for (unsigned k = start; k <= end; k++) {
				const double X = cf > 0 ? std::clamp(static_cast<double>(k) / cf, p1x, p2x) : p2x;
				double t = solveSegmentTime(cx, X);
				if (t < 0) // fp trouble only; a root in [0, 1] must exist
					t = p2x - p1x > 1e-9 ? std::clamp((X - p1x) / (p2x - p1x), 0.0, 1.0) : 1.0;
				const double t2 = t * t;
				const double t3 = t2 * t;
				const double y = .5 * (cy[0] + cy[1] * t + cy[2] * t2 + cy[3] * t3);

				if (std::isfinite(y)) data_[k] = y;
			}
		}

		// flat extension past the last point, for when `clampX' rounds
		// the last point down to an interior bucket
		const unsigned tail =
			std::min(kValueCount - 1, static_cast<unsigned>(std::floor(list[static_cast<size_t>(sz - 1)].x * cf)));
		for (unsigned k = tail + 1; k < kValueCount; k++) data_[k] = data_[tail];
	}

	const double maxy = maxOutput();
	for (unsigned i = 0; i < kValueCount; i++) data_[i] = std::clamp(data_[i], 0.0, maxy);

	// make sure empty places stay empty (see opentrack #1341)
	auto it = std::find_if(list.cbegin(), list.cend(), [](const SplinePoint& p) { return p.x >= 1e-6 && p.y >= 1e-6; });
	if (it != list.cend() && it != list.cbegin()) {
		--it;
		const unsigned max = std::clamp(static_cast<unsigned>(std::max(0, iround(it->x * c))), 0u, kValueCount - 1);
		for (unsigned x = 0; x < max; x++) data_[x] = 0;
	}
}

void Spline::removePoint(int i) {
	const int sz = elementCount(points_, maxInput());
	if (i >= 0 && i < sz) {
		points_.erase(points_.begin() + i);
		updateInterpData();
	}
}

void Spline::addPoint(SplinePoint pt) {
	points_.push_back(pt);
	std::stable_sort(points_.begin(), points_.end(), sortFn);
	updateInterpData();
}

void Spline::movePoint(int idx, SplinePoint pt) {
	const int sz = elementCount(points_, maxInput());
	if (idx >= 0 && idx < sz) {
		points_[static_cast<size_t>(idx)] = pt;
		std::stable_sort(points_.begin(), points_.end(), sortFn);
		updateInterpData();
	}
}

int Spline::pointCount() const { return elementCount(points_, static_cast<double>(clampX_)); }

double Spline::maxInput() const {
	if (clampX_ == kClampAuto) return std::fmax(1, points_.empty() ? 0 : points_.back().x);
	return std::fabs(static_cast<double>(clampX_));
}

double Spline::maxOutput() const {
	if (clampY_ == kClampAuto && !points_.empty()) return std::fmax(1, points_.back().y);
	return std::fabs(static_cast<double>(clampY_));
}

void Spline::ensureValid(std::vector<SplinePoint>& list) {
	std::stable_sort(list.begin(), list.end(), sortFn);

	const size_t sz = list.size();
	std::vector<SplinePoint> tmpPoints, allPoints;
	tmpPoints.reserve(sz);
	allPoints.reserve(sz);

	const double maxx = maxInput();

	for (size_t i = 0; i < sz; i++) {
		const SplinePoint& pt = list[i];

		bool overlap = false;
		for (size_t j = i + 1; j < sz; j++) {
			const SplinePoint& pt2 = list[j];
			const double dx = pt.x - pt2.x, dy = pt.y - pt2.y;
			const double distSq = dx * dx + dy * dy;
			constexpr double minDist = 1e-4;
			if (distSq < minDist) {
				overlap = true;
				break;
			}
		}

		if (!overlap) {
			allPoints.push_back(pt); // all points total
			// points within selected limit, for use in `updateInterpData'
			if (pt.x - 1e-4 <= maxx && pt.x >= 0) tmpPoints.push_back(pt);
		}
	}

	if (allPoints.size() < points_.size()) points_ = std::move(allPoints); // all points that don't overlap
	if (tmpPoints.size() < list.size()) list = std::move(tmpPoints);      // points within the current bounds
}

double Spline::bucketSizeCoefficient(const std::vector<SplinePoint>& points) const {
	constexpr double eps = 1e-4;
	const double maxx = maxInput();
	if (maxx < eps) return 0;

	// buckets are only used between 0 and the rightmost point's
	// x coordinate. even if `clampX' is set to a much larger value,
	// buckets retain more precision lower the x coordinate of the
	// last point.
	const int sz = elementCount(points, maxx);
	const double lastX = sz ? points[static_cast<size_t>(sz - 1)].x : maxx;

	return std::clamp((kValueCount - 1) / std::clamp(lastX, eps, maxx), 0., (kValueCount - 1.));
}

} // namespace ovrmc::screen
