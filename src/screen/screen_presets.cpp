#include "screen_presets.h"

#include <cmath>

namespace ovrmc::screen {

std::string screenModelLabel(const ScreenModel& m) {
	return std::string(m.name) + (m.tv ? " (TV)" : " (monitor)");
}

const ScreenSize& nearestScreenSize(const ScreenModel& m, double diagonal) {
	std::size_t best = 0;
	if (diagonal > 0)
		for (std::size_t i = 1; i < m.sizeCount; ++i)
			if (std::fabs(m.sizes[i].diagonal - diagonal) < std::fabs(m.sizes[best].diagonal - diagonal)) best = i;
	return m.sizes[best];
}

void screenPicture(const ScreenSize& s, double& widthCm, double& heightCm) {
	const double k = std::hypot(static_cast<double>(s.aspectW), static_cast<double>(s.aspectH));
	const double wMm = s.diagonal * 25.4 * s.aspectW / k; // along the glass
	const double hMm = s.diagonal * 25.4 * s.aspectH / k;
	double chord = wMm;
	if (s.curveMm > 0) chord = 2.0 * s.curveMm * std::sin(wMm / s.curveMm / 2.0);
	widthCm = chord / 10.0;
	heightCm = hMm / 10.0;
}

void applyScreenSize(GeometrySettings& g, const ScreenSize& s) {
	double w = 0, h = 0;
	screenPicture(s, w, h);
	g.screenWidth = std::round(w * 10.0) / 10.0;
	g.screenHeight = std::round(h * 10.0) / 10.0;
	g.bezel = std::round(2.0 * s.bezelMm) / 10.0; // gap between two pictures: both bezels, cm
	g.curveRadius = s.curveMm / 10.0;
	if (s.curveMm > 0 && g.layout == ScreenLayout::Single) g.layout = ScreenLayout::Curved;
	if (s.curveMm <= 0 && g.layout == ScreenLayout::Curved) g.layout = ScreenLayout::Single;
}

double geometryDiagonal(const GeometrySettings& g, int aspectW, int aspectH) {
	if (g.screenHeight > 0 && aspectH > 0) {
		const double k = std::hypot(static_cast<double>(aspectW), static_cast<double>(aspectH));
		return g.screenHeight * 10.0 / 25.4 * k / aspectH;
	}
	return 0;
}

} // namespace ovrmc::screen
