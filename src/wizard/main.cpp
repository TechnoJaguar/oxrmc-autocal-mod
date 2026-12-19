// ovrmc-wizard: first-run setup wizard for OpenVR-MotionCompensation.
//
//   --dashboard        in-headset companion for the whole SteamVR session: registers a tab in the SteamVR
//                      dashboard (status, activate / deactivate, re-centre, run setup again, pivot marker).
//                      Exits with SteamVR. The driver starts it like this on every SteamVR start.
//   --first-run        started by the driver: runs the wizard if it was never completed. Alone: exits at once
//                      if it was completed before. With --dashboard: stays as the companion afterwards.
//   --marker           --dashboard: start with the pivot marker switched on
//   --probe <serial|auto>  --auto: rest-a-controller-on-the-rig calibration with this device
//   --exit-after <s>   quit after this many seconds (for screenshots of the dashboard home page)
//   --force            run even if it was completed before
//   --desktop          desktop window only (no VR overlay)
//   --auto             test mode, needs no input: clicks through every page. NOTE: with
//                      --motion dirt|srs this moves the rig WITHOUT asking for confirmation.
//   --source <s>       --auto: flypt | srs | yaw | rotovr | physical (default: first telemetry source found)
//   --motion <m>       --auto: external | dirt | srs (default external)
//   --lock             --auto: answer "tracking origin stays fixed" with yes
//   --no-countdown     skip the 3 s countdown before the wizard moves the rig itself (tests)
//   --report <path>    write the WIZARD_RESULT line to this file (it is also printed to stdout)
//   --sender-port <n>  UDP port for the built-in telemetry sender (default: 20777 DiRT / 33001 SRS)
//   --target-deg <x>   rig amplitude the sender aims for, 2..6 degrees (default 5)
//   --slow             start with the test moves at half speed
//   --no-yaw-test      the built-in sender does not try the yaw axis, and the yaw question is not asked
//   --yaw yes|no       --auto: the answer to "Can your rig turn (yaw)?" (default: yes when the wizard moves the rig)
//   --filter on|off    vibration filter for the calibration (default: on)
//   --sender-rate <hz> packet rate of the built-in telemetry sender, 60..1000 (default 333)
//   --verify-seconds <x>
//   --screenshot <dir> save a PNG of every page (for reviewing the layout)
//   --hidden           do not show the desktop window (with --auto / --screenshot)
//   --gaze-test        desktop: treat the mouse position as the gaze point (tests the dwell click)
//   --demo             no driver needed: runs against a built-in simulated rig
//   --demo-fail <n>    --demo: the first n recordings are rejected ("headset did not follow the rig")
//   --demo-head <mm>   --demo: the simulated user's own head movement while recording (default 1)
//   --openxr           the backend is the OpenXR layer (OXRMC AutoCal), not the SteamVR driver: the wizard runs as an
//                      OpenXR application of its own and shows its panel in the headset through OpenXR
//   --ui-selftest      checks keyboard, mouse and gaze-dwell input against an off-screen page (ctest)
#include <QApplication>
#include <QCursor>
#include <QDir>
#include <QStandardPaths>
#include <QElapsedTimer>
#include <QFile>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPushButton>
#include <QTimer>

#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <memory>

#include "demo_link.h"
#include "udp_listener.h"
#include "vr_overlay.h"
#ifdef OVRMC_WIZARD_OPENXR
#include "xr_overlay.h"
#endif
#include "wizard_core.h"
#include "wizard_widget.h"

using namespace ovrmc;
using namespace ovrmc::wizard;

namespace {

constexpr uint16_t kDemoPort = 47811;

bool probeMapping(TrackerType type) {
	const wchar_t* name = nullptr;
	switch (type) {
	case TrackerType::FlyPt: name = L"Local\\motionRigPose"; break; // SimHub and FlyPT Mover
	case TrackerType::Srs: name = L"Local\\SimRacingStudioMotionRigPose"; break;
	case TrackerType::Yaw: name = L"Local\\YawVRGEFile"; break;
	case TrackerType::RotoVr: name = L"Local\\RotoVrMotionRigPose"; break;
	default: return false;
	}
	const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
	if (!mapping) return false;
	CloseHandle(mapping);
	return true;
}

// Local\\motionRigPose is written by SimHub and by FlyPT Mover alike: name the one that is running
// (process names only, read-only). "" if neither or both are found.
std::string motionRigPosePublisher() {
	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE) return "";
	PROCESSENTRY32W entry{};
	entry.dwSize = sizeof(entry);
	bool simHub = false, flyPt = false;
	if (Process32FirstW(snapshot, &entry)) {
		do {
			if (_wcsicmp(entry.szExeFile, L"SimHubWPF.exe") == 0) simHub = true;
			else if (_wcsnicmp(entry.szExeFile, L"FlyPT", 5) == 0 || _wcsnicmp(entry.szExeFile, L"Mover", 5) == 0) flyPt = true;
		} while (Process32NextW(snapshot, &entry));
	}
	CloseHandle(snapshot);
	if (simHub == flyPt) return "";
	return simHub ? "SimHub" : "FlyPT Mover";
}

void attachConsole() {
	// A GUI-subsystem process has no stdout unless the parent redirected it; borrow the parent's console then.
	const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
	if (out != nullptr && out != INVALID_HANDLE_VALUE) return;
	if (AttachConsole(ATTACH_PARENT_PROCESS)) {
		FILE* ignored = nullptr;
		freopen_s(&ignored, "CONOUT$", "w", stdout);
	}
}

struct Arguments {
	WizardOptions options;
	bool desktop = false, hidden = false, gazeTest = false, demo = false, uiSelfTest = false, openXr = false;
	double exitAfter = 0;
	bool showFilters = false;
	int demoFail = 0;
	double demoHeadMm = 1.0;
	bool demoNoRoll = false;
	QString report, screenshots;
};

Arguments parse(const QStringList& args) {
	Arguments a;
	for (qsizetype i = 1; i < args.size(); ++i) {
		const QString& arg = args[i];
		auto value = [&]() -> QString { return i + 1 < args.size() ? args[++i] : QString(); };
		if (arg == QLatin1String("--first-run")) a.options.firstRun = true;
		else if (arg == QLatin1String("--force")) a.options.force = true;
		else if (arg == QLatin1String("--dashboard")) a.options.dashboard = true;
		else if (arg == QLatin1String("--marker")) a.options.marker = true;
		else if (arg == QLatin1String("--probe")) a.options.autoProbe = value().toStdString();
		else if (arg == QLatin1String("--exit-after")) a.exitAfter = value().toDouble();
		else if (arg == QLatin1String("--show-filters")) a.showFilters = true;
		else if (arg == QLatin1String("--desktop")) a.desktop = true;
		else if (arg == QLatin1String("--auto")) a.options.autoMode = true;
		else if (arg == QLatin1String("--source")) a.options.autoSource = value().toLower().toStdString();
		else if (arg == QLatin1String("--motion")) a.options.autoMotion = value().toLower().toStdString();
		else if (arg == QLatin1String("--lock")) a.options.autoLock = true;
		else if (arg == QLatin1String("--no-countdown")) a.options.noCountdown = true;
		else if (arg == QLatin1String("--report")) a.report = value();
		else if (arg == QLatin1String("--sender-port")) a.options.senderPort = static_cast<uint16_t>(value().toUInt());
		else if (arg == QLatin1String("--target-deg")) a.options.targetDeg = value().toDouble();
		else if (arg == QLatin1String("--slow")) a.options.startSlow = true;
		else if (arg == QLatin1String("--no-yaw-test")) a.options.noYawTest = true;
		else if (arg == QLatin1String("--yaw")) a.options.autoYaw = value() == QLatin1String("no") ? 0 : 1;
		else if (arg == QLatin1String("--filter")) a.options.filterChoice = value() == QLatin1String("off") ? 0 : 1;
		else if (arg == QLatin1String("--sender-rate")) a.options.senderRateHz = qBound(60.0, value().toDouble(), 1000.0);
		else if (arg == QLatin1String("--verify-seconds")) a.options.verifySeconds = qBound(3.0, value().toDouble(), 120.0);
		else if (arg == QLatin1String("--screenshot")) a.screenshots = value();
		else if (arg == QLatin1String("--hidden")) a.hidden = true;
		else if (arg == QLatin1String("--gaze-test")) a.gazeTest = true;
		else if (arg == QLatin1String("--demo")) a.demo = true;
		else if (arg == QLatin1String("--demo-fail")) a.demoFail = value().toInt();
		else if (arg == QLatin1String("--demo-head")) a.demoHeadMm = value().toDouble();
		else if (arg == QLatin1String("--demo-no-roll")) a.demoNoRoll = true;
		else if (arg == QLatin1String("--ui-selftest")) a.uiSelfTest = true;
		else if (arg == QLatin1String("--openxr")) a.openXr = a.options.openXr = true;
	}
	if (a.options.targetDeg < 2.0 || a.options.targetDeg > 6.0) a.options.targetDeg = qBound(2.0, a.options.targetDeg, 6.0);
	return a;
}

void writeReport(const WizardCore& core, const QString& path) {
	const std::string line = core.reportLine();
	std::printf("%s\n", line.c_str());
	std::fflush(stdout);
	if (path.isEmpty()) return;
	FILE* file = nullptr;
	if (_wfopen_s(&file, reinterpret_cast<const wchar_t*>(path.utf16()), L"wb") == 0 && file) {
		std::fprintf(file, "%s\n", line.c_str());
		std::fclose(file);
	}
}

// Off-screen check of the input paths that do not need SteamVR: keyboard, mouse events delivered
// the way the overlay layer delivers them, and the gaze dwell (timing, re-arming, hands-free lock).
int uiSelfTest() {
	int failures = 0;
	auto check = [&failures](bool ok, const char* what) {
		std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
		if (!ok) ++failures;
	};
	DemoLink link;
	MotionSender sender;
	WizardEnv env;
	env.probeSource = [](TrackerType type) { return type == TrackerType::Srs; };
	WizardCore core(link, sender, WizardOptions{}, env);
	WizardWidget widget(true);
	widget.setAttribute(Qt::WA_DontShowOnScreen);
	std::vector<int> commands;
	int closes = 0, recentres = 0;
	widget.onCommand = [&](int id) { commands.push_back(id); };
	widget.onCloseRequest = [&] { ++closes; };
	widget.onRecenter = [&] { ++recentres; };
	double now = 0;
	for (int i = 0; i < 30; ++i) { // let the fake driver come up: Start becomes enabled
		now += 0.1;
		link.advance(now);
		core.tick(now);
	}
	widget.setModel(core.view());
	widget.show();
	QApplication::processEvents();

	auto buttonCentre = [&widget](int commandId) {
		for (QPushButton* b : widget.findChildren<QPushButton*>())
			if (b->isVisible() && b->property("commandId").toInt() == commandId) return QPointF(b->mapTo(&widget, b->rect().center()));
		return QPointF(-1, -1);
	};
	const QPointF start = buttonCentre(kPrimary), skip = buttonCentre(kSecondary);
	check(start.x() > 0 && skip.x() > 0 && core.view().page == Page::Welcome, "welcome page laid out with Start and Skip buttons");

	const QImage first = widget.renderImage();
	check(first.width() == WizardWidget::kWidth && first.height() == WizardWidget::kHeight && first.format() == QImage::Format_RGBA8888 &&
	      first.bytesPerLine() == 4 * WizardWidget::kWidth,
	      "page renders to a 1200 x 800 RGBA image without row padding (what SetOverlayRaw needs)");

	// keyboard
	QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
	QApplication::sendEvent(&widget, &enter);
	check(commands.size() == 1 && commands[0] == kPrimary, "Enter presses the primary button");
	QKeyEvent space(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
	QApplication::sendEvent(&widget, &space);
	check(commands.size() == 2 && commands[1] == kPrimary, "Space presses the primary button");
	QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
	QApplication::sendEvent(&widget, &escape);
	check(closes == 1, "Esc asks to close");
	commands.clear();

	// mouse, delivered to the child under the point like the overlay's laser events
	auto mouse = [&widget](QEvent::Type type, const QPointF& at) {
		QWidget* target = widget.childAt(at.toPoint());
		if (!target) target = &widget;
		QMouseEvent event(type, QPointF(target->mapFrom(&widget, at.toPoint())), widget.mapToGlobal(at),
		                  Qt::LeftButton, type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
		QApplication::sendEvent(target, &event);
	};
	mouse(QEvent::MouseButtonPress, skip);
	mouse(QEvent::MouseButtonRelease, skip);
	check(commands.size() == 1 && commands[0] == kSecondary, "a synthesized mouse click reaches the button under it (gaze layer is transparent)");
	commands.clear();

	// gaze dwell: 0.8 s settling after a new page, then 1.5 s on the button
	double dwellAt = -1;
	for (int i = 1; i <= 60 && dwellAt < 0; ++i) {
		widget.setGaze(true, start, 0.05);
		if (!commands.empty()) dwellAt = i * 0.05;
	}
	check(commands.size() == 1 && commands[0] == kPrimary && dwellAt > 2.2 && dwellAt < 2.5,
	      "gaze dwell presses the button after 0.8 s settling + 1.5 s dwell");
	std::printf("       (pressed after %.2f s)\n", dwellAt);
	for (int i = 0; i < 80; ++i) widget.setGaze(true, start, 0.05);
	check(commands.size() == 1, "staring on does not press it again");
	widget.setGaze(true, QPointF(600, 300), 0.05);
	for (int i = 0; i < 40; ++i) widget.setGaze(true, start, 0.05);
	check(commands.size() == 2, "after looking away the button can be pressed again");
	for (int i = 0; i < 20; ++i) widget.setGaze(true, i % 2 ? start : skip, 0.05);
	check(commands.size() == 2, "a wandering gaze presses nothing");
	const QImage withCursor = widget.renderImage();
	check(withCursor != first && widget.takeDirty(), "the gaze cursor is drawn into the page");
	widget.setGaze(false, QPointF(), 0.05);

	ViewModel handsFree = core.view();
	handsFree.handsFree = true;
	widget.setModel(handsFree);
	for (int i = 0; i < 80; ++i) widget.setGaze(true, start, 0.05);
	check(commands.size() == 2, "hands-free pages (recording / verification): dwell is disabled");
	mouse(QEvent::MouseButtonPress, start);
	mouse(QEvent::MouseButtonRelease, start);
	check(commands.size() == 3, "... but the laser / mouse still works there");

	std::printf("%d failure(s)\n", failures);
	std::fflush(stdout);
	return failures ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
	QApplication app(argc, argv);
	QApplication::setApplicationName(QStringLiteral("OpenVR-MotionCompensation"));
	QApplication::setQuitOnLastWindowClosed(false);
	attachConsole();
	const Arguments args = parse(QApplication::arguments());
	QApplication::setApplicationDisplayName(args.openXr ? QStringLiteral("OXRMC AutoCal Setup") : QStringLiteral("OpenVR Motion Compensation Setup"));
	if (args.uiSelfTest) return uiSelfTest();

	// One wizard / companion at a time. A second launch leaves quietly; with --force it asks the running one
	// to bring up the setup wizard.
	const HANDLE showSetup = CreateEventW(nullptr, FALSE, FALSE, args.demo ? L"Local\\OVRMC_Wizard_Demo_ShowSetup" : L"Local\\OVRMC_Wizard_ShowSetup");
	const HANDLE single = CreateMutexW(nullptr, FALSE, args.demo ? L"Local\\OVRMC_Wizard_Demo_Single" : L"Local\\OVRMC_Wizard_Single");
	if (!single || GetLastError() == ERROR_ALREADY_EXISTS) {
		if (args.options.force && showSetup) SetEvent(showSetup);
		std::printf("ovrmc-wizard is already running\n");
		return 0;
	}

	std::unique_ptr<DriverLink> link;
	DemoLink* demo = nullptr;
	UdpTelemetryListener demoListener;
	WizardOptions options = args.options;
	if (args.demo && options.autoYaw < 0) options.autoYaw = 1; // the demo rig has a yaw axis and runs its own yaw test
	WizardEnv env;
	if (args.demo) {
		// A SimHub-like demo rig: telemetry referenced to a point well below the physical pivot.
		RigConfig demoRig;
		demoRig.yawDegPerDeg = 0.8; // with a yaw (traction-loss) axis, so that the demo shows the yaw part of the test
		if (args.demoNoRoll) demoRig.rollDegPerG = 0.0; // a motion profile that turns the sideways moves into nothing
		auto owned = std::make_unique<DemoLink>(demoRig);
		demo = owned.get();
		demo->trackerPresent = true;
		demo->controllerPresent = true;
		demo->referenceShiftCm[0] = -24.0;
		demo->referenceShiftCm[1] = 74.0;
		link = std::move(owned);
		// The demo rig listens on a private port; the real ports may belong to real motion software.
		options.senderPort = kDemoPort;
		demoListener.start(kDemoPort, [demo](const MotionCommand& c) { demo->rig().command(c); });
		// Show every supported source; whichever is picked is fed by the simulated rig.
		demo->anyTelemetryType = true;
		demo->headMotionMm = args.demoHeadMm;
		if (args.demoFail > 0) {
			demo->failNextSolve = static_cast<uint32_t>(SolveFailure::Inconsistent);
			demo->failSolves = args.demoFail - 1;
		}
		env.probeSource = [](TrackerType type) { return type != TrackerType::Physical; };
	} else {
		link = std::make_unique<ClientLink>();
		env.probeSource = probeMapping;
		env.motionRigPosePublisher = motionRigPosePublisher;
		// The wizard's own small settings file, next to the driver's ini: which axes the vibration filter covers.
		wchar_t dir[1024];
		const DWORD n = GetEnvironmentVariableW(L"OVRMC_CONFIG_DIR", dir, 1024);
		const QString folder = n > 0 && n < 1024 ? QString::fromWCharArray(dir)
		                                         : QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath(args.openXr ? QStringLiteral("OXRMC-AutoCal") : QStringLiteral("OpenVR-MotionCompensation"));
		const QString axesFile = QDir(folder).filePath(QStringLiteral("wizard_filter_axes.txt"));
		env.loadFilterAxes = [axesFile] {
			QFile file(axesFile);
			return file.open(QIODevice::ReadOnly) ? QString::fromLatin1(file.readAll()).trimmed().toStdString() : std::string();
		};
		env.saveFilterAxes = [axesFile, folder](const std::string& axes) {
			QDir().mkpath(folder);
			QFile file(axesFile);
			if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) file.write(axes.c_str(), static_cast<qint64>(axes.size()));
		};
	}

	// Plain --first-run (no companion): leave quietly if there is nothing to do.
	if (options.firstRun && !options.force && !options.dashboard && !args.demo) {
		QElapsedTimer wait;
		wait.start();
		while (wait.elapsed() < 2000) {
			Status status{};
			if ((link->connected() || link->connect()) && link->status(status)) {
				if (status.flags & kStatusWizardCompleted) return 0;
				break;
			}
			Sleep(100);
		}
	}

	// ---- VR surfaces
	// In the headset a first run always leaves the companion behind (the driver passes both flags anyway).
	if (options.firstRun && !options.autoMode && !args.desktop && !args.demo && VrOverlay::steamVrRunning()) options.dashboard = true;
	VrOverlay vrOverlay;
#ifdef OVRMC_WIZARD_OPENXR
	XrOverlay xrOverlay;
	HeadsetSurface& overlay = args.openXr ? static_cast<HeadsetSurface&>(xrOverlay) : vrOverlay;
#else
	HeadsetSurface& overlay = vrOverlay;
#endif
	bool vr = false;
	if (args.openXr) {
		// The OpenXR layer lives in OpenXR applications only; here that application is this wizard.
		// The session thread keeps looking for the headset, so it may be switched on later.
		options.dashboard = false;
#ifdef OVRMC_WIZARD_OPENXR
		if (!args.desktop && !args.demo) {
			std::string error;
			vr = xrOverlay.init(WizardWidget::kWidth, WizardWidget::kHeight, &error);
			if (!error.empty()) std::printf("OpenXR: %s\n", error.c_str());
		}
#else
		std::printf("this build has no OpenXR support; running on the desktop only\n");
#endif
	} else if (!args.desktop && !args.demo) {
		QString iconPath;
		if (options.dashboard) {
			iconPath = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(QStringLiteral("ovrmc_dashboard_icon.png"));
			if (!makeDashboardIcon().save(iconPath)) iconPath.clear();
		}
		std::string error;
		vr = vrOverlay.init(WizardWidget::kWidth, WizardWidget::kHeight, options.dashboard, iconPath, &error);
		if (!error.empty()) std::printf("VR: %s\n", error.c_str());
		if (!vr && options.dashboard) {
			if (!options.firstRun) {
				std::printf("--dashboard needs SteamVR; nothing to do\n");
				return 0;
			}
			options.dashboard = false; // no headset session (e.g. the rig simulator): plain first-run wizard on the desktop
		}
		if (!vr) std::printf("running on the desktop only\n");
	}

	MotionSender sender;
	WizardCore core(*link, sender, options, env);

	WizardWidget widget(vr);
	widget.onCommand = [&](int id) {
		core.click(id);
		widget.setModel(core.view());
	};
	widget.onCloseRequest = [&] { core.requestClose(); };
	widget.onRecenter = [&] { overlay.place(true); };
	widget.setModel(core.view());

	// In VR the desktop window accompanies the wizard only; the dashboard home page lives in the headset.
	bool desktopShown = false, desktopInitialised = false;
	auto showDesktop = [&](bool onScreen) {
		if (args.hidden) onScreen = false;
		if (desktopInitialised && onScreen == desktopShown) return;
		desktopInitialised = true;
		desktopShown = onScreen;
		widget.hide();
		widget.setAttribute(Qt::WA_DontShowOnScreen, !onScreen); // still laid out and renderable for the overlays
		widget.show();
	};
	// With OpenXR the desktop window always stays: it is the mirror, and where keyboard and mouse work.
	showDesktop(!vr || args.openXr || core.wizardActive());
	if (vr) overlay.setFloatingVisible(core.wizardActive());

	QElapsedTimer clock;
	clock.start();
	auto seconds = [&clock] { return static_cast<double>(clock.nsecsElapsed()) * 1e-9; };

	int lastSerial = -1, shots = 0;
	double pageSince = 0, closedSince = -1;
	bool shotTaken = false, lateShotTaken = false, lastShotTaken = false;
	QDir shotDir(args.screenshots);
	if (!args.screenshots.isEmpty()) QDir().mkpath(args.screenshots);
	auto screenshot = [&](const char* suffix) {
		const QString name = QStringLiteral("%1_%2%3.png").arg(++shots, 2, 10, QLatin1Char('0')).arg(QLatin1String(pageName(core.view().page)), QLatin1String(suffix));
		widget.renderImage().save(shotDir.filePath(name));
	};

	QTimer logic;
	QObject::connect(&logic, &QTimer::timeout, &app, [&] {
		const double now = seconds();
		if (demo) {
			const Page page = core.page();
			demo->rig().setSelfTest((page == Page::Recording || page == Page::Verify) && !core.movesRigItself());
			demo->advance(now);
		}
		if (showSetup && WaitForSingleObject(showSetup, 0) == WAIT_OBJECT_0) core.startSetup(); // a second launch with --force
#ifdef OVRMC_WIZARD_OPENXR
		if (args.openXr) { // why there is no headset session (yet), once per reason
			static std::string lastXrError;
			const std::string xrError = xrOverlay.lastError();
			if (xrError != lastXrError) {
				lastXrError = xrError;
				std::printf("OpenXR: %s\n", xrError.empty() ? "session started" : xrError.c_str());
				std::fflush(stdout);
			}
		}
#endif
		if (args.exitAfter > 0 && now > args.exitAfter) core.quit();
		if (args.showFilters && core.page() == Page::Home && now > 0.8) core.click(kChoice + 4); // screenshot of the vibration filter page
		core.tick(now);
		widget.setModel(core.view());

		const int serial = core.view().serial;
		if (serial != lastSerial) {
			lastSerial = serial;
			pageSince = now;
			shotTaken = lateShotTaken = lastShotTaken = false;
			if (vr) {
				showDesktop(args.openXr || core.wizardActive());
				const bool wasFloating = overlay.floatingVisible();
				overlay.setFloatingVisible(core.wizardActive()); // places it in front of the user when it appears
				if (wasFloating) overlay.place(false);            // a new step begins: bring it back if the user moved
			}
		}
		if (!args.screenshots.isEmpty() && !core.closed()) {
			if (!shotTaken && now - pageSince > 0.25) {
				shotTaken = true;
				screenshot("");
			}
			const Page page = core.page();
			if (!lateShotTaken && now - pageSince > 14.0 && (page == Page::Recording || page == Page::Verify)) {
				lateShotTaken = true;
				screenshot("_running");
			}
			if (!lastShotTaken && now - pageSince > 40.0 && page == Page::Recording) { // late enough for the yaw part
				lastShotTaken = true;
				screenshot("_late");
			}
		}

		if (core.closed()) {
			if (closedSince < 0) closedSince = now;
			// Wait for the rig to be back at rest (the sender's ramp-down), but never hang.
			if (core.canExit() || now - closedSince > 5.0) {
				if (options.autoMode || !args.report.isEmpty()) writeReport(core, args.report);
				QApplication::exit(core.exitCode());
			}
		}
	});
	logic.start(50);

	QTimer frame;
	QElapsedTimer frameClock;
	frameClock.start();
	double gazeOff = 0;
	QObject::connect(&frame, &QTimer::timeout, &app, [&] {
		const double dt = qMin(0.2, static_cast<double>(frameClock.nsecsElapsed()) * 1e-9);
		frameClock.restart();
		if (vr) {
			const HeadsetSurface::Frame f = overlay.poll(&widget);
			if (f.quit) core.quit(); // SteamVR is closing: stop everything and leave
			// Gaze dwell belongs to the floating panel; with our dashboard tab open the user has the laser.
			const bool gaze = f.gazeValid && !overlay.dashboardVisible();
			widget.setGaze(gaze, f.gaze, dt);
			// The user is not looking at the panel at all (it was placed while the headset was being put on,
			// or they turned): after 2 s bring it in front of them - but never during a hands-free step.
			if (overlay.floatingVisible() && !overlay.dashboardVisible() && !core.view().handsFree) {
				gazeOff = f.gazeValid ? 0.0 : gazeOff + dt;
				if (gazeOff > 2.0) {
					overlay.place(true);
					gazeOff = 0;
				}
			} else {
				gazeOff = 0;
			}
			// Render only while somebody can see it.
			if (overlay.anySurfaceVisible() && (overlay.needsUpload() || widget.takeDirty())) {
				widget.markClean();
				overlay.upload(widget.renderImage());
			}

			const MarkerInfo info = core.marker();
			MarkerState marker;
			marker.show = info.show;
			marker.haveReference = info.haveReference;
			marker.reference = {{info.reference[0], info.reference[1], info.reference[2]},
			                    normalize(Quat{info.reference[3], info.reference[4], info.reference[5], info.reference[6]})};
			marker.havePivot = info.havePivot;
			marker.pivot = {info.pivot[0], info.pivot[1], info.pivot[2]};
			marker.haveTracker = info.haveTracker;
			marker.tracker = {{info.tracker[0], info.tracker[1], info.tracker[2]},
			                  normalize(Quat{info.tracker[3], info.tracker[4], info.tracker[5], info.tracker[6]})};
			marker.eye = {info.eye[0], info.eye[1], info.eye[2]};
			overlay.setMarker(marker);
		} else if (args.gazeTest) {
			const QPoint p = widget.mapFromGlobal(QCursor::pos());
			widget.setGaze(widget.rect().contains(p), p, dt);
		}
	});
	if (vr || args.gazeTest) frame.start(33); // <= 30 Hz

	const int code = app.exec();
	overlay.shutdown();
	CloseHandle(single);
	if (showSetup) CloseHandle(showSetup);
	return code;
}
