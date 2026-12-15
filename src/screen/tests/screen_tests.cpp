// Tests of the screen-correction component. Usage: ovrmc_screen_tests <group>
// Groups: spline model filters freetrack trackir vjoy udp registry settings games presets e2e (no argument = all).
#include <cstdio>
#include <string>

int g_failures = 0;
int g_checks = 0;

void testSpline();
void testModel();
void testFilters();
void testFreeTrack();
void testTrackIr();
void testVjoy();
void testUdp();
void testRegistry();
void testSettings();
void testE2e();
void testGames();
void testPresets();

int main(int argc, char** argv) {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	const std::string group = argc > 1 ? argv[1] : "all";
	const auto want = [&](const char* name) { return group == "all" || group == name; };
	bool ran = false;
	if (want("spline")) { testSpline(); ran = true; }
	if (want("model")) { testModel(); ran = true; }
	if (want("filters")) { testFilters(); ran = true; }
	if (want("freetrack")) { testFreeTrack(); ran = true; }
#ifdef OVRMC_HAVE_NPCLIENT
	if (want("trackir")) { testTrackIr(); ran = true; }
#endif
	if (want("vjoy")) { testVjoy(); ran = true; }
	if (want("udp")) { testUdp(); ran = true; }
	if (want("registry")) { testRegistry(); ran = true; }
	if (want("settings")) { testSettings(); ran = true; }
	if (want("games")) { testGames(); ran = true; }
	if (want("presets")) { testPresets(); ran = true; }
	if (want("e2e")) { testE2e(); ran = true; }
	if (!ran) {
		std::printf("unknown test group '%s'\n", group.c_str());
		return 2;
	}
	std::printf("%s: %d checks, %d failed\n", group.c_str(), g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
