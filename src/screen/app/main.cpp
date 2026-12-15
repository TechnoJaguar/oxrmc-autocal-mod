// ovrmc-screen: screen correction for motion rigs with static monitors.
//
//   --start             start the outputs on launch
//   --minimized         start minimised to the tray
//   --profile <name>    select this profile
//   --selftest [sec]    headless: run the engine for N seconds (default 5) and print live values.
//                       Reads the telemetry read-only; the only output opened is FreeTrack on
//                       PRIVATE object names (no registry, no vJoy, no UDP, no TrackIR.exe).
//   --screenshot <dir>  render every page to a PNG for review (same sandbox as --selftest, with a
//                       built-in demo profile; nothing is saved), plus a few states such as the
//                       Geometry page after picking a screen
#include <QApplication>
#include <QAbstractItemView>
#include <QComboBox>
#include <QCompleter>
#include <QLineEdit>
#include <QDir>
#include <QElapsedTimer>
#include <QPushButton>
#include <QStackedWidget>
#include <QThread>

#include <windows.h>

#include <cstdio>
#include <string>

#include "../../core/virtual_tracker.h"
#include "../../runtime/runtime.h"
#include "../clients/fttypes.h"
#include "../engine.h"
#include "../profile.h"
#include "main_window.h"

using namespace ovrmc;
using namespace ovrmc::screen;

namespace {

void attachConsole() {
	// A GUI-subsystem program has no console of its own: use the caller's pipe / file when stdout
	// is redirected, otherwise the parent's console.
	const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
	if (out && out != INVALID_HANDLE_VALUE && GetFileType(out) != FILE_TYPE_UNKNOWN) return;
	if (AttachConsole(ATTACH_PARENT_PROCESS)) {
		FILE* f = nullptr;
		freopen_s(&f, "CONOUT$", "w", stdout);
	}
}

int runSelftest(double seconds, const std::string& profileName) {
	attachConsole();
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	std::printf("ovrmc-screen selftest (%.0f s)\n", seconds);

	AppSettings settings;
	std::string err;
	const std::filesystem::path ini = screenConfigPath();
	loadScreenSettings(settings, ini, &err); // read-only; never saved here
	if (!profileName.empty() && settings.find(profileName)) settings.activeProfile = profileName;
	Profile profile = settings.active();
	profile.outputs = OutputSettings{}; // FreeTrack only
	std::printf("settings: %ls (%s), profile \"%s\", source %s\n", ini.c_str(),
	            std::filesystem::exists(ini) ? "found" : "not found - starter profiles", profile.name.c_str(),
	            sourceTypeName(profile.source.type));

	Settings mainSettings;
	const std::filesystem::path mainIni = calibrationConfigFile();
	std::error_code ec;
	const bool haveMain = !mainIni.empty() && std::filesystem::exists(mainIni, ec) && loadConfig(mainSettings);
	std::printf("main ini: %ls (%s)\n", mainIni.c_str(), haveMain ? "loaded" : "not found");

	EngineOptions opt;
	opt.dryOutputs = true;
	const std::string suffix = std::to_string(GetCurrentProcessId());
	opt.ftNames.mapping = "OVRMC_Selftest_FT_SharedMem_" + suffix;
	opt.ftNames.mutex = "OVRMC_Selftest_FT_Mutext_" + suffix;
	wchar_t exe[MAX_PATH];
	GetModuleFileNameW(nullptr, exe, MAX_PATH);
	opt.appDir = std::filesystem::path(exe).parent_path();
	std::printf("FreeTrack output on private objects %s / %s\n", opt.ftNames.mapping.c_str(), opt.ftNames.mutex.c_str());

	// Read our own output back the way a game would, through the client DLL (private names).
	SetEnvironmentVariableA(OVRMC_FT_HEAP_ENV, opt.ftNames.mapping.c_str());
	SetEnvironmentVariableA(OVRMC_FT_MUTEX_ENV, opt.ftNames.mutex.c_str());
	const HMODULE dll = LoadLibraryW((opt.appDir / L"freetrackclient64.dll").c_str());
	auto getData = dll ? reinterpret_cast<BOOL (*)(FTData*)>(GetProcAddress(dll, "FTGetData")) : nullptr;
	std::printf("client DLL freetrackclient64.dll: %s\n", getData ? "loaded" : "NOT loaded");

	Engine engine(opt);
	if (haveMain) engine.setMainTracker(mainSettings.tracker);
	engine.setProfile(profile);
	engine.start();
	engine.startOutputs();

	const int steps = static_cast<int>(seconds * 2 + 0.5);
	bool everConnected = false;
	for (int i = 0; i < steps; ++i) {
		Sleep(500);
		const EngineSnapshot s = engine.snapshot();
		everConnected = everConnected || s.telemetryConnected;
		std::printf("[%4.1f s] source %s: %s | rig sway %.1f surge %.1f heave %.1f mm, yaw %.2f roll %.2f pitch %.2f deg | "
		            "out TX %.2f TY %.2f TZ %.2f cm, yaw %.2f pitch %.2f roll %.2f deg | %.0f Hz",
		            (i + 1) * 0.5, s.sourceType == TrackerType::Physical ? "none" : trackerTypeLabel(s.sourceType),
		            s.telemetryConnected ? "live" : "not connected", s.rawDof[kSway], s.rawDof[kSurge], s.rawDof[kHeave],
		            s.rawDof[kYaw], s.rawDof[kRoll], s.rawDof[kPitch], s.sent[0], s.sent[1], s.sent[2], s.sent[3], s.sent[4],
		            s.sent[5], s.tickRate);
		if (getData) {
			FTData d{};
			getData(&d);
			std::printf(" | client: X %.1f Y %.1f Z %.1f mm, yaw %.2f pitch %.2f roll %.2f deg, id %u", d.X, d.Y, d.Z,
			            d.Yaw * kRadToDeg, d.Pitch * kRadToDeg, d.Roll * kRadToDeg, d.DataID);
		}
		std::printf("\n");
	}
	const EngineSnapshot last = engine.snapshot();
	std::printf("outputs: freetrack %s (%s)\n", last.freetrack.state == OutputState::Active ? "active" : "NOT active",
	            last.freetrack.message.c_str());
	engine.stopOutputs();
	engine.stop();
	if (dll) FreeLibrary(dll);
	std::printf("selftest done: telemetry %s, %llu engine ticks\n", everConnected ? "was live" : "was never connected", last.ticks);
	return last.freetrack.state == OutputState::Active ? 0 : 1;
}

int runScreenshots(QApplication& app, const QString& dir) {
	QDir().mkpath(dir);
	ui::WindowOptions wo;
	wo.sandbox = true;
	wo.startOutputs = true;
	ui::MainWindow window(wo);
	window.setAttribute(Qt::WA_DontShowOnScreen);
	window.show();
	const auto settle = [&](int ms) {
		QElapsedTimer t;
		t.start();
		while (t.elapsed() < ms) {
			app.processEvents();
			QThread::msleep(10);
		}
		window.refreshNow();
		app.processEvents();
	};
	int saved = 0;
	const auto shoot = [&](const QString& name) {
		const QString path = QDir(dir).filePath(name + QStringLiteral(".png"));
		if (window.grab().save(path)) ++saved;
	};
	for (int i = 0; i < window.pageCount(); ++i) {
		window.showPage(i);
		settle(350);
		const QString base = QStringLiteral("%1-%2").arg(i + 1, 2, 10, QLatin1Char('0')).arg(window.pageName(i).toLower().replace(QLatin1Char(' '), QLatin1Char('-')));
		shoot(base);
		if (window.pageName(i) == QStringLiteral("Set up")) {
			// the guided steps of "Set up by eye"
			for (int step = 2; step <= 5; ++step) {
				for (QPushButton* b : window.findChildren<QPushButton*>())
					if (b->text() == QStringLiteral("Next") && b->isVisible()) b->click();
				settle(120);
				shoot(base + QStringLiteral("-step%1").arg(step));
			}
		}
		if (window.pageName(i) == QStringLiteral("Geometry")) {
			// the screen picker: a TV with several sizes, then another size button
			if (auto* pick = window.findChild<QComboBox*>(QStringLiteral("screenpick"))) {
				// the search results for "lg oled": both headings, each over its matches
				pick->lineEdit()->setText(QStringLiteral("lg oled"));
				emit pick->lineEdit()->textEdited(pick->lineEdit()->text());
				settle(150);
				if (QWidget* popup = pick->completer()->popup()) {
					if (popup->isVisible()) popup->grab().save(QDir(dir).filePath(base + QStringLiteral("-search.png")));
					popup->hide();
				}
				pick->lineEdit()->clear();
				const int idx = pick->findText(QStringLiteral("LG C5 OLED"));
				if (idx > 0) {
					pick->setCurrentIndex(idx);
					emit pick->activated(idx);
					settle(120);
					shoot(base + QStringLiteral("-picked"));
					for (QPushButton* b : window.findChildren<QPushButton*>())
						if (b->text() == QStringLiteral("77") && b->isVisible()) b->click();
					settle(120);
					shoot(base + QStringLiteral("-picked-77"));
				}
			}
		}
		if (window.pageName(i) == QStringLiteral("Axes")) {
			for (QPushButton* b : window.findChildren<QPushButton*>())
				if (b->text() == QStringLiteral("TX") && b->isVisible()) b->click();
			settle(120);
			shoot(base + QStringLiteral("-tx"));
		}
	}
	window.shutdown();
	attachConsole();
	std::printf("saved %d screenshots to %s\n", saved, dir.toLocal8Bit().constData());
	return saved > 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
	bool start = false, minimized = false, selftest = false;
	double selftestSeconds = 5.0;
	std::string profile, screenshotDir;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--start") start = true;
		else if (a == "--minimized") minimized = true;
		else if (a == "--profile" && i + 1 < argc) profile = argv[++i];
		else if (a == "--screenshot" && i + 1 < argc) screenshotDir = argv[++i];
		else if (a == "--selftest") {
			selftest = true;
			if (i + 1 < argc && argv[i + 1][0] != '-') selftestSeconds = std::atof(argv[++i]);
			if (!(selftestSeconds > 0) || selftestSeconds > 3600) selftestSeconds = 5.0;
		}
	}
	if (selftest) return runSelftest(selftestSeconds, profile);

	QApplication app(argc, argv);
	QApplication::setApplicationName(QStringLiteral("ovrmc-screen"));
	QApplication::setQuitOnLastWindowClosed(false);
	if (!screenshotDir.empty()) return runScreenshots(app, QString::fromLocal8Bit(screenshotDir.c_str()));

	// single instance: bring the running one to the front instead
	const HANDLE instance = CreateMutexW(nullptr, FALSE, L"Local\\OVRMC-Screen-Instance");
	if (instance && GetLastError() == ERROR_ALREADY_EXISTS) {
		PostMessageW(HWND_BROADCAST, RegisterWindowMessageW(ui::kShowMessageName), 0, 0);
		CloseHandle(instance);
		return 0;
	}

	ui::WindowOptions wo;
	wo.startOutputs = start;
	wo.profile = QString::fromLocal8Bit(profile.c_str());
	ui::MainWindow window(wo);
	if ((minimized || window.startMinimized()) && window.hasTray()) {
		// stays in the tray
	} else if (minimized || window.startMinimized()) {
		window.showMinimized();
	} else {
		window.show();
	}
	const int rc = app.exec();
	window.shutdown();
	if (instance) CloseHandle(instance);
	return rc;
}
