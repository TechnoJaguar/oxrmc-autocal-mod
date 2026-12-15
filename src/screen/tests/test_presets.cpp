// The top rated screen list and how a pick fills in the screen geometry.
#include "test_util.h"

#include <cstring>
#include <set>
#include <string>

#include "../screen_presets.h"

using namespace ovrmc::screen;

namespace {
const ScreenModel* findModel(const char* name) {
	for (std::size_t i = 0; i < screenModelCount(); ++i)
		if (std::strcmp(screenModels()[i].name, name) == 0) return &screenModels()[i];
	return nullptr;
}
} // namespace

void testPresets() {
	std::printf("[presets]\n");

	// The table: every model has sizes the geometry can use, labels are unique and say what it is.
	CHECK(screenModelCount() > 200);
	std::set<std::string> labels, names; // the picker lists bare names under Monitors / TVs headings
	bool sane = true, monitorsFirst = true;
	for (std::size_t i = 0; i < screenModelCount(); ++i) {
		const ScreenModel& m = screenModels()[i];
		labels.insert(screenModelLabel(m));
		names.insert(m.name);
		if (i > 0 && screenModels()[i - 1].tv && !m.tv) monitorsFirst = false;
		if (m.sizeCount == 0) sane = false;
		std::set<int> sold;
		for (std::size_t j = 0; j < m.sizeCount; ++j) {
			const ScreenSize& z = m.sizes[j];
			if (z.diagonal < 22 || z.diagonal > 100 || z.bezelMm < 1 || z.bezelMm > 50 || z.curveMm < 0) sane = false;
			if (std::fabs(z.soldAs - z.diagonal) > 1.6) sane = false; // 65 for 64.5, never 84 for 83.5
			sold.insert(z.soldAs);
		}
		if (sold.size() != m.sizeCount) sane = false; // one size button per size
	}
	CHECK(sane);
	CHECK(labels.size() == screenModelCount());
	CHECK(names.size() == screenModelCount());
	CHECK(monitorsFirst);

	// Nearest size: the picker keeps the size closest to the one already entered.
	const ScreenModel* c5 = findModel("LG C5 OLED");
	CHECK(c5 && c5->tv && c5->sizeCount >= 5);
	CHECK(c5 && screenModelLabel(*c5) == "LG C5 OLED (TV)");
	if (c5) {
		CHECK(nearestScreenSize(*c5, 64).soldAs == 65);
		CHECK(nearestScreenSize(*c5, 0).diagonal == c5->sizes[0].diagonal);
	}

	// A flat 16:9 pick: picture from the viewable diagonal, gap = both bezels.
	{
		const ScreenSize s{65.0, 65, 16, 9, 5.0, 0};
		GeometrySettings g;
		applyScreenSize(g, s);
		CHECK_NEAR(g.screenWidth, 65.0 * 2.54 * 16 / std::hypot(16.0, 9.0), 0.06);
		CHECK_NEAR(g.screenHeight, 65.0 * 2.54 * 9 / std::hypot(16.0, 9.0), 0.06);
		CHECK_NEAR(g.bezel, 1.0, 1e-9);
		CHECK(g.curveRadius == 0);
		CHECK(g.layout == ScreenLayout::Single);
		CHECK_NEAR(geometryDiagonal(g, 16, 9), 65.0, 0.05);
	}

	// A curved 34" 21:9 1800R pick: width is the straight edge-to-edge chord, radius in cm, and a
	// single screen becomes a curved one.
	{
		const ScreenSize s{34.0, 34, 21, 9, 12.0, 1800};
		GeometrySettings g;
		applyScreenSize(g, s);
		const double arc = 34.0 * 25.4 * 21 / std::hypot(21.0, 9.0);
		CHECK_NEAR(g.screenWidth, 2 * 1800 * std::sin(arc / 1800 / 2) / 10.0, 0.06);
		CHECK(g.screenWidth < arc / 10.0);
		CHECK_NEAR(g.curveRadius, 180.0, 1e-9);
		CHECK_NEAR(g.bezel, 2.4, 1e-9);
		CHECK(g.layout == ScreenLayout::Curved);
		// A flat pick afterwards turns it back into a single flat screen.
		applyScreenSize(g, ScreenSize{27.0, 27, 16, 9, 6.0, 0});
		CHECK(g.layout == ScreenLayout::Single);
		CHECK(g.curveRadius == 0);
	}

	// Triple screens stay triple whatever is picked.
	{
		GeometrySettings g;
		g.layout = ScreenLayout::Triple;
		applyScreenSize(g, ScreenSize{34.0, 34, 21, 9, 12.0, 1800});
		CHECK(g.layout == ScreenLayout::Triple);
	}
}
