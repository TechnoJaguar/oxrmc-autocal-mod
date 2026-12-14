#include "main_window.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>
#include <cstring>

#include "../client/client_util.h"
#include "../shared/math.h"
#include "../shared/updater.h"

using namespace ovrmc;

namespace {

constexpr int kPollMs = 100;          // status poll interval (~10 Hz)
constexpr int kSendTimeoutMs = 30;    // longest a command may hold up the UI thread
constexpr int kFlushMs = 40;          // SetValue coalescing window (slider drags)
constexpr qint64 kStaleMs = 1500;     // no status update for this long = driver not responding
constexpr qint64 kEditHoldMs = 1000;  // do not overwrite a widget from Status right after the user changed it
constexpr int kSliderSteps = 1000;

const char* const kDofNames[] = {"roll", "pitch", "yaw", "surge", "sway", "heave"};
const char* const kTrackerTypeLabels[] = {"Physical tracker / controller", "Yaw VR (Yaw1/Yaw2)", "SimRacingStudio (SRS)",
                                          "FlyPT Mover", "Roto VR"};

// The project page ("Open documentation").
const char* const kDocumentationUrl = "https://github.com/TechnoJaguar/ovrmc-autocal-mod";
const char* const kDriverFolderName = "00vrmotioncompensation";

QJsonObject readJsonObject(const QString& path) {
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly)) return {};
	QByteArray data = file.readAll();
	if (data.startsWith("\xEF\xBB\xBF")) data.remove(0, 3);
	return QJsonDocument::fromJson(data).object();
}

const QString kDegree = QStringLiteral(" °");
const QString kDash = QStringLiteral("–");

QString fixedText(const char* text, size_t capacity) {
	return QString::fromUtf8(text, static_cast<qsizetype>(strnlen(text, capacity)));
}

QString number(double v) { return QString::number(v, 'g', 10); }

bool parseBool(const QString& text, bool def) {
	const QString t = text.trimmed().toLower();
	if (t == QLatin1String("1") || t == QLatin1String("true") || t == QLatin1String("yes") || t == QLatin1String("on"))
		return true;
	if (t == QLatin1String("0") || t == QLatin1String("false") || t == QLatin1String("no") || t == QLatin1String("off"))
		return false;
	return def;
}

QPushButton* actionButton(const QString& text, const QString& tip = QString()) {
	auto* b = new QPushButton(text);
	if (!tip.isEmpty()) b->setToolTip(tip);
	return b;
}

QLabel* dofHeader(int i) {
	QString name = QString::fromLatin1(kDofNames[i]);
	name[0] = name[0].toUpper();
	auto* h = new QLabel(name);
	h->setAlignment(Qt::AlignCenter);
	return h;
}

int sliderPosition(const QDoubleSpinBox* spin) {
	return qRound((spin->value() - spin->minimum()) / (spin->maximum() - spin->minimum()) * kSliderSteps);
}

} // namespace

// The SteamVR driver and the OpenXR layer keep separate settings: same folder as the backend, i.e.
// OVRMC_CONFIG_DIR if set, otherwise %LOCALAPPDATA%\OpenVR-MotionCompensation or %LOCALAPPDATA%\OXRMC-AutoCal.
void MainWindow::setBackend(bool openXr) {
	openXr_ = openXr;
	setWindowTitle(openXr ? QStringLiteral("OXRMC AutoCal Desktop App") : QStringLiteral("OVRMC Desktop App"));
	const QString name = openXr ? QStringLiteral("OXRMC-AutoCal") : QStringLiteral("OpenVR-MotionCompensation");
	configDir_ = QProcessEnvironment::systemEnvironment().value(QStringLiteral("OVRMC_CONFIG_DIR"));
	if (configDir_.isEmpty()) {
		const QString local = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation); // %LOCALAPPDATA%
		configDir_ = QDir(local).filePath(name);
	}
	iniPath_ = QDir(configDir_).filePath(name + QStringLiteral(".ini"));
}

MainWindow::MainWindow(bool openXr, QWidget* parent) : QMainWindow(parent) {
	clock_.start();
	setBackend(openXr);

	auto* central = new QWidget;
	auto* root = new QVBoxLayout(central);
	root->setContentsMargins(8, 8, 8, 4);
	root->setSpacing(6);
	root->addWidget(buildHeader());

	tabs_ = new QTabWidget;
	const auto addPage = [this](QWidget* page, const QString& title) {
		pages_.append(page);
		tabs_->addTab(page, title);
	};
	addPage(buildMainTab(), QStringLiteral("Main"));
	addPage(buildFiltersTab(), QStringLiteral("Filters"));
	addPage(buildRigTab(), QStringLiteral("Rig / COR"));
	tabs_->addTab(buildAdvancedTab(), QStringLiteral("Advanced")); // registers its driver-dependent part itself
	root->addWidget(tabs_, 1);
	root->addWidget(buildToolsRow());

	auto* bottom = new QHBoxLayout;
	messageLabel_ = new QLabel;
	messageLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
	messageLabel_->setToolTip(QStringLiteral("Last message from the driver"));
	bottom->addWidget(messageLabel_, 1);
	auto* reload = actionButton(QStringLiteral("Reload config"), QStringLiteral("Make the driver re-read the ini file"));
	auto* save = actionButton(QStringLiteral("Save config"),
	                          QStringLiteral("Make the driver write the current settings to the ini file"));
	bottom->addWidget(reload);
	bottom->addWidget(save);
	root->addLayout(bottom);
	pages_.append(reload);
	pages_.append(save);
	connect(reload, &QPushButton::clicked, this, [this] {
		pending_.clear(); // unsent edits would be overwritten by the reload anyway
		sendAction(Action::ReloadConfig);
		iniReloadAt_ = clock_.elapsed() + 400; // give the driver time to load, then mirror the file
	});
	connect(save, &QPushButton::clicked, this, [this] { sendAction(Action::SaveConfig); });

	setCentralWidget(central);
	statusBar()->setSizeGripEnabled(false);

	// Version and update check (src/shared/updater.cpp): automatic a few seconds after start, or on demand.
	auto* updates = new QPushButton(QStringLiteral("v%1 · Check for updates").arg(ovrmc::updater::currentVersion()));
	updates->setFlat(true);
	updates->setCursor(Qt::PointingHandCursor);
	updates->setToolTip(QStringLiteral("Look for a newer OVRMC AutoCal release on GitHub and install it"));
	statusBar()->addPermanentWidget(updates);
	connect(updates, &QPushButton::clicked, this, [this] { ovrmc::updater::checkForUpdates(this, nullptr, true); });
	QTimer::singleShot(4000, this, [this] { ovrmc::updater::checkForUpdates(this); });

	flushTimer_ = new QTimer(this);
	flushTimer_->setSingleShot(true);
	flushTimer_->setInterval(kFlushMs);
	connect(flushTimer_, &QTimer::timeout, this, &MainWindow::flushPending);

	loadIni();
	setConnected(false);

	timer_ = new QTimer(this);
	timer_->setInterval(kPollMs);
	connect(timer_, &QTimer::timeout, this, &MainWindow::poll);
	timer_->start();
	poll();
}

// ---------- construction ----------

QWidget* MainWindow::buildHeader() {
	auto* w = new QWidget;
	auto* v = new QVBoxLayout(w);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(4);
	connectionLabel_ = new QLabel;
	QFont f = connectionLabel_->font();
	f.setBold(true);
	connectionLabel_->setFont(f);
	v->addWidget(connectionLabel_);

	auto* row = new QHBoxLayout;
	row->setSpacing(4);
	const auto badge = [row](const QString& text, const QString& tip) {
		auto* l = new QLabel(text);
		l->setAlignment(Qt::AlignCenter);
		l->setToolTip(tip);
		l->setMinimumWidth(64);
		row->addWidget(l, 1);
		return l;
	};
	badgeDriver_ = badge(QStringLiteral("Driver"), QStringLiteral("Driver loaded in SteamVR and responding"));
	badgeHooked_ = badge(QStringLiteral("Hooked"), QStringLiteral("Pose hook installed in vrserver"));
	badgeTracker_ = badge(QStringLiteral("Tracker"), QStringLiteral("Reference data (tracker or rig telemetry) arriving"));
	badgeHmd_ = badge(QStringLiteral("HMD"), QStringLiteral("Headset seen by the driver"));
	badgeActive_ = badge(QStringLiteral("Active"), QStringLiteral("Motion compensation currently applied"));
	badgeCalibrated_ = badge(QStringLiteral("Calibrated"), QStringLiteral("Reference pose set"));
	v->addLayout(row);
	return w;
}

// Companion programs and folders. Not part of pages_: usable while the driver is not running.
QWidget* MainWindow::buildToolsRow() {
	auto* box = new QGroupBox(QStringLiteral("Tools"));
	auto* row = new QHBoxLayout(box);
	row->setContentsMargins(8, 4, 8, 6);

	const QString screenExe = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ovrmc-screen.exe"));
	auto* screen = actionButton(QStringLiteral("Screen correction…"),
	                            QStringLiteral("Keep the view on static monitors locked to the moving rig (head-tracking output for games)"));
	if (!QFileInfo::exists(screenExe)) {
		screen->setEnabled(false);
		screen->setToolTip(QStringLiteral("ovrmc-screen.exe was not found next to this program"));
	}
	connect(screen, &QPushButton::clicked, this,
	        [this, screenExe] { startTool(screenExe, {}, QStringLiteral("Screen correction")); });
	row->addWidget(screen);

	auto* wizard = actionButton(QStringLiteral("Setup wizard…"),
	                            QStringLiteral("Run the guided setup again in a desktop window (SteamVR should be running)"));
	if (wizardExecutable().isEmpty()) {
		wizard->setEnabled(false);
		wizard->setToolTip(QStringLiteral("The setup wizard was not found. It is installed with the SteamVR driver "
		                                  "(drivers\\%1\\wizard) - run install.bat first.").arg(QLatin1String(kDriverFolderName)));
	}
	connect(wizard, &QPushButton::clicked, this, [this] {
		// With the OpenXR layer the wizard is the OpenXR application the layer measures in: it needs the headset.
		startTool(wizardExecutable(), openXr_ ? QStringList{QStringLiteral("--openxr"), QStringLiteral("--force")}
		                                      : QStringList{QStringLiteral("--desktop"), QStringLiteral("--force")},
		          QStringLiteral("Setup wizard"));
	});
	row->addWidget(wizard);

	auto* folder = actionButton(QStringLiteral("Open settings folder"),
	                            QStringLiteral("Settings, calibration, logs and backups:\n%1").arg(QDir::toNativeSeparators(configDir_)));
	connect(folder, &QPushButton::clicked, this, [this] {
		QDir().mkpath(configDir_);
		QDesktopServices::openUrl(QUrl::fromLocalFile(configDir_));
	});
	row->addWidget(folder);

	auto* docs = actionButton(QStringLiteral("Open documentation"), QString::fromLatin1(kDocumentationUrl));
	connect(docs, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl(QString::fromLatin1(kDocumentationUrl))); });
	row->addWidget(docs);
	row->addStretch(1);
	return box;
}

// <driver dir>/wizard/ovrmc-wizard.exe: the driver folder recorded by the installer (install.json), otherwise
// the one inside the SteamVR runtime listed in %LOCALAPPDATA%/openvr/openvrpaths.vrpath.
QString MainWindow::wizardExecutable() const {
	const QString relative = QStringLiteral("wizard/ovrmc-wizard.exe");
	QStringList driverDirs;
	// OXRMC AutoCal installs the wizard next to this program.
	driverDirs.append(QCoreApplication::applicationDirPath());
	const QString recorded = readJsonObject(QDir(configDir_).filePath(QStringLiteral("install.json")))
	                             .value(QStringLiteral("driverDir")).toString();
	if (!recorded.isEmpty()) driverDirs.append(recorded);
	const QString local = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
	const QJsonArray runtimes = readJsonObject(QDir(local).filePath(QStringLiteral("openvr/openvrpaths.vrpath")))
	                                .value(QStringLiteral("runtime")).toArray();
	for (const auto& runtime : runtimes) {
		if (!runtime.toString().isEmpty())
			driverDirs.append(QDir(runtime.toString()).filePath(QStringLiteral("drivers/") + QLatin1String(kDriverFolderName)));
	}
	for (const QString& dir : driverDirs) {
		const QString exe = QDir(dir).filePath(relative);
		if (QFileInfo::exists(exe)) return QDir::cleanPath(exe);
	}
	return {};
}

void MainWindow::startTool(const QString& exe, const QStringList& arguments, const QString& name) {
	const bool ok = !exe.isEmpty() && QProcess::startDetached(exe, arguments, QFileInfo(exe).absolutePath());
	statusBar()->showMessage(ok ? QStringLiteral("%1 started").arg(name)
	                            : QStringLiteral("%1 could not be started (%2)").arg(name, QDir::toNativeSeparators(exe)), 5000);
}

QWidget* MainWindow::buildMainTab() {
	auto* page = new QWidget;
	auto* v = new QVBoxLayout(page);

	auto* big = new QHBoxLayout;
	activateButton_ = new QPushButton(QStringLiteral("Activate"));
	calibrateButton_ = new QPushButton(QStringLiteral("Calibrate"));
	calibrateButton_->setToolTip(QStringLiteral("(Re)set the reference pose"));
	for (QPushButton* b : {activateButton_, calibrateButton_}) {
		QFont f = b->font();
		f.setPointSizeF(f.pointSizeF() * 1.4);
		f.setBold(true);
		b->setFont(f);
		b->setMinimumHeight(52);
		big->addWidget(b, 1);
	}
	v->addLayout(big);
	connect(activateButton_, &QPushButton::clicked, this, [this] {
		flushPending();
		noteSendResult(client_.setActive(!active_, kSendTimeoutMs),
		               active_ ? QStringLiteral("deactivate") : QStringLiteral("activate"));
	});
	connect(calibrateButton_, &QPushButton::clicked, this, [this] { sendAction(Action::Calibrate); });

	auto* refRow = new QHBoxLayout;
	lockLabel_ = new QLabel;
	auto* lock = actionButton(QStringLiteral("Lock reference pose"),
	                          QStringLiteral("Save the current reference pose and reuse it for later calibrations"));
	auto* release = actionButton(QStringLiteral("Release"), QStringLiteral("Forget the locked reference pose"));
	refRow->addWidget(lockLabel_, 1);
	refRow->addWidget(lock);
	refRow->addWidget(release);
	v->addLayout(refRow);
	connect(lock, &QPushButton::clicked, this, [this] { sendAction(Action::LockReferencePose); });
	connect(release, &QPushButton::clicked, this, [this] { sendAction(Action::ReleaseReferencePose); });

	auto* source = new QGroupBox(QStringLiteral("Reference source"));
	auto* form = new QFormLayout(source);
	typeCombo_ = new QComboBox;
	for (uint32_t i = 0; i < 5; ++i)
		typeCombo_->addItem(QString::fromLatin1(kTrackerTypeLabels[i]), QString::fromLatin1(trackerTypeName(i)));
	deviceCombo_ = new QComboBox;
	deviceCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	deviceCombo_->setMinimumContentsLength(28);
	deviceCombo_->setToolTip(QStringLiteral("Device mounted on the rig that is used as motion reference"));
	form->addRow(QStringLiteral("Type"), typeCombo_);
	form->addRow(QStringLiteral("Device"), deviceCombo_);
	v->addWidget(source);
	connect(typeCombo_, &QComboBox::activated, this, [this](int index) {
		markEdited(typeCombo_);
		deviceCombo_->setEnabled(index == 0);
		sendValue(QStringLiteral("tracker.type"), typeCombo_->itemData(index).toString());
	});
	connect(deviceCombo_, &QComboBox::activated, this, [this](int index) {
		markEdited(deviceCombo_);
		wantedSerial_ = deviceCombo_->itemData(index).toString();
		sendValue(QStringLiteral("tracker.serial"), wantedSerial_);
	});

	auto* live = new QGroupBox(QStringLiteral("Live"));
	auto* grid = new QGridLayout(live);
	grid->setVerticalSpacing(2);
	const QString columns[] = {QStringLiteral("X cm"), QStringLiteral("Y cm"), QStringLiteral("Z cm"),
	                           QStringLiteral("Pitch °"), QStringLiteral("Yaw °"), QStringLiteral("Roll °")};
	const char* const rows[] = {"Tracker", "Reference", "Correction"};
	const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
	for (int c = 0; c < 6; ++c) {
		auto* h = new QLabel(columns[c]);
		h->setAlignment(Qt::AlignRight);
		h->setEnabled(false);
		grid->addWidget(h, 0, c + 1);
		grid->setColumnStretch(c + 1, 1);
	}
	for (int r = 0; r < 3; ++r) {
		grid->addWidget(new QLabel(QString::fromLatin1(rows[r])), r + 1, 0);
		for (int c = 0; c < 6; ++c) {
			auto* cell = new QLabel;
			cell->setFont(mono);
			cell->setAlignment(Qt::AlignRight);
			cell->setMinimumWidth(58);
			poseCells_[r][c] = cell;
			grid->addWidget(cell, r + 1, c + 1);
		}
	}
	auto* stats = new QHBoxLayout;
	rateLabel_ = new QLabel;
	hookLabel_ = new QLabel;
	uptimeLabel_ = new QLabel;
	stats->addWidget(rateLabel_);
	stats->addSpacing(12);
	stats->addWidget(hookLabel_);
	stats->addStretch(1);
	stats->addWidget(uptimeLabel_);
	grid->addLayout(stats, 4, 0, 1, 7);
	v->addWidget(live);

	auto* misc = new QHBoxLayout;
	recordButton_ = new QPushButton(QStringLiteral("Record telemetry"));
	recordButton_->setCheckable(true);
	recordButton_->setToolTip(QStringLiteral("Record tracker / reference / HMD data to a CSV file"));
	connect(recordButton_, &QPushButton::clicked, this, [this] {
		markEdited(recordButton_);
		sendAction(Action::ToggleRecording);
	});
	misc->addWidget(recordButton_);
	misc->addStretch(1);
	v->addLayout(misc);
	v->addStretch(1);
	return page;
}

QWidget* MainWindow::buildFiltersTab() {
	auto* page = new QWidget;
	auto* v = new QVBoxLayout(page);

	const auto strengthRow = [this](QGridLayout* grid, int row, QDoubleSpinBox* spin) {
		grid->addWidget(new QLabel(QStringLiteral("Strength")), row, 0);
		grid->addWidget(sliderFor(spin), row, 1);
		grid->addWidget(spin, row, 2);
		grid->setColumnStretch(1, 1);
	};
	const QString orderTip = QStringLiteral("Number of cascaded filter stages (1 to 3)");

	auto* trans = new QGroupBox(QStringLiteral("Translation filter"));
	auto* tg = new QGridLayout(trans);
	translationStrength_ = boundDouble(QStringLiteral("translation_filter.strength"), 0, 1, 0.01, 3, 0.5);
	strengthRow(tg, 0, translationStrength_);
	auto* tOrder = boundInt(QStringLiteral("translation_filter.order"), 1, 3, 2);
	tOrder->setToolTip(orderTip);
	auto* tRow = new QHBoxLayout;
	tRow->addWidget(new QLabel(QStringLiteral("Order")));
	tRow->addWidget(tOrder);
	tRow->addSpacing(16);
	tRow->addWidget(new QLabel(QStringLiteral("Vertical factor")));
	auto* vertical = boundDouble(QStringLiteral("translation_filter.vertical_factor"), 0, 10, 0.1, 2, 1.0);
	vertical->setToolTip(QStringLiteral("Extra strength multiplier for the vertical axis"));
	tRow->addWidget(vertical);
	tRow->addStretch(1);
	tg->addLayout(tRow, 1, 0, 1, 3);
	v->addWidget(trans);

	auto* rot = new QGroupBox(QStringLiteral("Rotation filter"));
	auto* rg = new QGridLayout(rot);
	rotationStrength_ = boundDouble(QStringLiteral("rotation_filter.strength"), 0, 1, 0.01, 3, 0.5);
	strengthRow(rg, 0, rotationStrength_);
	auto* rOrder = boundInt(QStringLiteral("rotation_filter.order"), 1, 3, 2);
	rOrder->setToolTip(orderTip);
	auto* rRow = new QHBoxLayout;
	rRow->addWidget(new QLabel(QStringLiteral("Order")));
	rRow->addWidget(rOrder);
	rRow->addStretch(1);
	rg->addLayout(rRow, 1, 0, 1, 3);
	v->addWidget(rot);

	auto* stab = new QGroupBox(QStringLiteral("Input stabilizer"));
	auto* sg = new QGridLayout(stab);
	stabilizerEnabled_ = boundCheck(QStringLiteral("Enabled"), QStringLiteral("input_stabilizer.enabled"), false);
	sg->addWidget(stabilizerEnabled_, 0, 0, 1, 3);
	stabilizerStrength_ = boundDouble(QStringLiteral("input_stabilizer.strength"), 0, 1, 0.01, 3, 0.5);
	strengthRow(sg, 1, stabilizerStrength_);
	auto* dof = new QGridLayout;
	dof->setHorizontalSpacing(4);
	for (int i = 0; i < 6; ++i) dof->addWidget(dofHeader(i), 0, i + 1);
	addDofRow(dof, 1, QStringLiteral("Factor"), QStringLiteral("input_stabilizer."), 0);
	sg->addLayout(dof, 2, 0, 1, 3);
	v->addWidget(stab);
	v->addStretch(1);
	return page;
}

QWidget* MainWindow::buildRigTab() {
	auto* page = new QWidget;
	auto* v = new QVBoxLayout(page);

	auto* cor = new QGroupBox(QStringLiteral("Centre of rotation offset (relative to the HMD at calibration)"));
	auto* g = new QGridLayout(cor);
	struct Row {
		const char* label;
		const char* key;
		bool angle;
		QDoubleSpinBox** spin;
		const char* minusText;
		Action minus;
		const char* plusText;
		Action plus;
	};
	const Row rows[] = {
		{"Forward", "tracker.offset_forward", false, &offsetForward_, "Back", Action::OffsetBack, "Forward", Action::OffsetForward},
		{"Down", "tracker.offset_down", false, &offsetDown_, "Up", Action::OffsetUp, "Down", Action::OffsetDown},
		{"Right", "tracker.offset_right", false, &offsetRight_, "Left", Action::OffsetLeft, "Right", Action::OffsetRight},
		{"Yaw", "tracker.offset_yaw_angle", true, &offsetYaw_, "Rotate left", Action::RotateLeft, "Rotate right", Action::RotateRight},
	};
	fastNudge_ = new QCheckBox(QStringLiteral("x10 (fast) steps for the nudge buttons"));
	int r = 0;
	for (const Row& row : rows) {
		const double range = row.angle ? 180 : 1000;
		*row.spin = boundDouble(QString::fromLatin1(row.key), -range, range, 0.5, 2, 0, row.angle ? kDegree : QStringLiteral(" cm"));
		auto* minus = actionButton(QString::fromLatin1(row.minusText));
		auto* plus = actionButton(QString::fromLatin1(row.plusText));
		minus->setAutoRepeat(true);
		plus->setAutoRepeat(true);
		const Action am = row.minus, ap = row.plus;
		connect(minus, &QPushButton::clicked, this, [this, am] { sendAction(am, fastNudge_->isChecked()); });
		connect(plus, &QPushButton::clicked, this, [this, ap] { sendAction(ap, fastNudge_->isChecked()); });
		g->addWidget(new QLabel(QString::fromLatin1(row.label)), r, 0);
		g->addWidget(*row.spin, r, 1);
		g->addWidget(minus, r, 2);
		g->addWidget(plus, r, 3);
		++r;
	}
	g->addWidget(fastNudge_, r, 0, 1, 4);
	g->setColumnStretch(1, 1);
	v->addWidget(cor);

	auto* rig = new QGroupBox(QStringLiteral("Rig telemetry"));
	auto* rf = new QGridLayout(rig);
	rf->addWidget(boundCheck(QStringLiteral("Allow calibration while the rig is not neutral"),
	                         QStringLiteral("tracker.non_neutral_calibration"), true), 0, 0, 1, 4);
	rf->addWidget(new QLabel(QStringLiteral("Constant pitch")), 1, 0);
	rf->addWidget(boundDouble(QStringLiteral("tracker.constant_pitch_angle"), -90, 90, 0.5, 2, 0, kDegree), 1, 1);
	rf->addWidget(new QLabel(QStringLiteral("Connection timeout")), 1, 2);
	auto* timeout = boundDouble(QStringLiteral("tracker.connection_timeout"), -1, 3600, 0.5, 1, 3.0, QStringLiteral(" s"));
	timeout->setToolTip(QStringLiteral("Seconds without reference data before deactivating; negative disables"));
	rf->addWidget(timeout, 1, 3);
	rf->addWidget(new QLabel(QStringLiteral("Connection check")), 2, 2);
	auto* check = boundDouble(QStringLiteral("tracker.connection_check"), 0, 3600, 0.5, 1, 1.0, QStringLiteral(" s"));
	check->setToolTip(QStringLiteral("Seconds between attempts to reopen the telemetry source; 0 disables"));
	rf->addWidget(check, 2, 3);
	v->addWidget(rig);

	auto* mod = new QGroupBox(QStringLiteral("Pose modifier (scale factors)"));
	auto* mg = new QGridLayout(mod);
	mg->setHorizontalSpacing(4);
	modifierEnabled_ = boundCheck(QStringLiteral("Enabled"), QStringLiteral("pose_modifier.enabled"), false);
	mg->addWidget(modifierEnabled_, 0, 0, 1, 7);
	for (int i = 0; i < 6; ++i) mg->addWidget(dofHeader(i), 1, i + 1);
	addDofRow(mg, 2, QStringLiteral("Tracker"), QStringLiteral("pose_modifier.tracker_"), -10);
	addDofRow(mg, 3, QStringLiteral("HMD"), QStringLiteral("pose_modifier.hmd_"), -10);
	v->addWidget(mod);
	v->addStretch(1);
	return page;
}

QWidget* MainWindow::buildAdvancedTab() {
	auto* page = new QWidget;
	auto* v = new QVBoxLayout(page);

	auto* comp = new QGroupBox(QStringLiteral("Compensation"));
	auto* cg = new QGridLayout(comp);
	enabled_ = boundCheck(QStringLiteral("Driver enabled (master switch)"), QStringLiteral("startup.enabled"), true);
	controllers_ = boundCheck(QStringLiteral("Compensate controllers / other trackers"),
	                          QStringLiteral("startup.compensate_controllers"), false);
	auto* rotation = boundCheck(QStringLiteral("Rotation compensation"), QStringLiteral("compensation.rotation"), true);
	rotation->setToolTip(QStringLiteral("Off = translation only"));
	auto* zero = boundCheck(QStringLiteral("Zero velocities"), QStringLiteral("compensation.zero_velocities"), false);
	zero->setToolTip(QStringLiteral("Report zero velocity for compensated devices (legacy option)"));
	auto* align = boundCheck(QStringLiteral("Align timestamps"), QStringLiteral("compensation.align_timestamps"), true);
	align->setToolTip(QStringLiteral("Extrapolate the reference to the timestamp of the compensated pose"));
	cg->addWidget(enabled_, 0, 0);
	cg->addWidget(controllers_, 0, 1);
	cg->addWidget(rotation, 1, 0);
	cg->addWidget(align, 1, 1);
	cg->addWidget(zero, 2, 0);
	v->addWidget(comp);

	auto* start = new QGroupBox(QStringLiteral("Startup"));
	auto* sg = new QGridLayout(start);
	sg->addWidget(boundCheck(QStringLiteral("Activate automatically"), QStringLiteral("startup.auto_activate"), false), 0, 0);
	auto* delayRow = new QHBoxLayout;
	delayRow->addWidget(new QLabel(QStringLiteral("after")));
	delayRow->addWidget(boundDouble(QStringLiteral("startup.auto_activate_delay"), 0, 3600, 1, 1, 10.0, QStringLiteral(" s")));
	delayRow->addStretch(1);
	sg->addLayout(delayRow, 0, 1);
	sg->addWidget(boundCheck(QStringLiteral("Audible countdown"), QStringLiteral("startup.auto_activate_countdown"), true), 1, 0);
	v->addWidget(start);

	auto* misc = new QGroupBox(QStringLiteral("Feedback and diagnostics"));
	auto* mg = new QGridLayout(misc);
	mg->addWidget(boundCheck(QStringLiteral("Audio feedback"), QStringLiteral("startup.audio_feedback"), true), 0, 0);
	mg->addWidget(boundCheck(QStringLiteral("Verbose logging"), QStringLiteral("debug.log_verbose"), false), 0, 1);
	auto* logPose = actionButton(QStringLiteral("Log tracker pose"), QStringLiteral("Write the current tracker pose to the driver log"));
	connect(logPose, &QPushButton::clicked, this, [this] { sendAction(Action::LogTrackerPose); });
	mg->addWidget(logPose, 1, 0);
	v->addWidget(misc);

	// Not part of pages_: stays usable while the driver is not running.
	auto* fileRow = new QHBoxLayout;
	auto* note = new QLabel(QStringLiteral("Changes apply immediately; \"Save config\" keeps them. Settings the driver does not "
	                                       "report are shown as stored in\n%1").arg(QDir::toNativeSeparators(iniPath_)));
	note->setWordWrap(true);
	note->setTextInteractionFlags(Qt::TextSelectableByMouse);
	auto* openFolder = new QPushButton(QStringLiteral("Open folder"));
	connect(openFolder, &QPushButton::clicked, this,
	        [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(iniPath_).absolutePath())); });
	fileRow->addWidget(note, 1);
	fileRow->addWidget(openFolder, 0, Qt::AlignBottom);

	auto* outer = new QWidget;
	auto* ov = new QVBoxLayout(outer);
	ov->setContentsMargins(0, 0, 0, 0);
	ov->addWidget(page);
	auto* fileBox = new QWidget;
	fileRow->setContentsMargins(11, 0, 11, 8);
	fileBox->setLayout(fileRow);
	ov->addWidget(fileBox);
	ov->addStretch(1);
	// `page` (the part that needs a driver) is what gets enabled/disabled; `outer` is the tab.
	pages_.append(page);
	return outer;
}

// ---------- bound widgets ----------

QCheckBox* MainWindow::boundCheck(const QString& text, const QString& key, bool def) {
	auto* box = new QCheckBox(text);
	bound_.append({Bound::Check, key, box, def ? 1.0 : 0.0});
	connect(box, &QCheckBox::clicked, this, [this, box, key](bool on) {
		markEdited(box);
		sendValue(key, on ? QStringLiteral("1") : QStringLiteral("0"));
	});
	return box;
}

QDoubleSpinBox* MainWindow::boundDouble(const QString& key, double min, double max, double step, int decimals, double def,
                                        const QString& suffix) {
	auto* spin = new QDoubleSpinBox;
	spin->setRange(min, max);
	spin->setSingleStep(step);
	spin->setDecimals(decimals);
	spin->setSuffix(suffix);
	spin->setKeyboardTracking(false); // typed values are sent when committed, not per keystroke
	spin->setValue(def);
	bound_.append({Bound::Double, key, spin, def});
	connect(spin, &QDoubleSpinBox::valueChanged, this, [this, spin, key](double value) {
		markEdited(spin);
		if (QSlider* slider = sliders_.value(spin)) {
			const QSignalBlocker block(slider);
			slider->setValue(sliderPosition(spin));
		}
		sendValue(key, number(value));
	});
	return spin;
}

QSpinBox* MainWindow::boundInt(const QString& key, int min, int max, int def) {
	auto* spin = new QSpinBox;
	spin->setRange(min, max);
	spin->setKeyboardTracking(false);
	spin->setValue(def);
	bound_.append({Bound::Int, key, spin, static_cast<double>(def)});
	connect(spin, &QSpinBox::valueChanged, this, [this, spin, key](int value) {
		markEdited(spin);
		sendValue(key, QString::number(value));
	});
	return spin;
}

QSlider* MainWindow::sliderFor(QDoubleSpinBox* spin) {
	auto* slider = new QSlider(Qt::Horizontal);
	slider->setRange(0, kSliderSteps);
	slider->setPageStep(kSliderSteps / 10);
	slider->setValue(sliderPosition(spin));
	sliders_.insert(spin, slider);
	connect(slider, &QSlider::valueChanged, this, [spin](int position) {
		spin->setValue(spin->minimum() + (spin->maximum() - spin->minimum()) * position / kSliderSteps);
	});
	return slider;
}

void MainWindow::addDofRow(QGridLayout* grid, int row, const QString& label, const QString& keyPrefix, double min) {
	grid->addWidget(new QLabel(label), row, 0);
	for (int i = 0; i < 6; ++i) {
		auto* spin = boundDouble(keyPrefix + QString::fromLatin1(kDofNames[i]), min, 10, 0.05, 2, 1.0);
		spin->setMinimumWidth(56);
		grid->addWidget(spin, row, i + 1);
	}
}

void MainWindow::setSpinSilently(QDoubleSpinBox* spin, double value) {
	{
		const QSignalBlocker block(spin);
		spin->setValue(value);
	}
	if (QSlider* slider = sliders_.value(spin)) {
		const QSignalBlocker block(slider);
		slider->setValue(sliderPosition(spin));
	}
}

void MainWindow::loadIni() {
	ini_.load(iniPath_); // a missing file simply leaves every widget at its default
	for (const Bound& b : bound_) {
		const bool has = ini_.contains(b.key);
		const QString text = ini_.value(b.key);
		switch (b.kind) {
		case Bound::Check: {
			auto* box = static_cast<QCheckBox*>(b.widget);
			box->setChecked(has ? parseBool(text, b.def != 0) : b.def != 0);
			break;
		}
		case Bound::Double: {
			bool ok = false;
			const double value = text.toDouble(&ok);
			setSpinSilently(static_cast<QDoubleSpinBox*>(b.widget), has && ok ? value : b.def);
			break;
		}
		case Bound::Int: {
			bool ok = false;
			const int value = text.toInt(&ok);
			auto* spin = static_cast<QSpinBox*>(b.widget);
			const QSignalBlocker block(spin);
			spin->setValue(has && ok ? value : static_cast<int>(b.def));
			break;
		}
		}
	}
	const int type = typeCombo_->findData(ini_.value(QStringLiteral("tracker.type")).toLower());
	typeCombo_->setCurrentIndex(type >= 0 ? type : 0);
	deviceCombo_->setEnabled(typeCombo_->currentIndex() == 0);
	wantedSerial_ = ini_.value(QStringLiteral("tracker.serial"));
	deviceSignature_.clear(); // rebuild the device list around the configured serial
	if (!running_) {
		const QSignalBlocker block(deviceCombo_);
		deviceCombo_->clear();
		deviceCombo_->addItem(wantedSerial_.isEmpty() ? QStringLiteral("(automatic: first tracker)") : wantedSerial_,
		                      wantedSerial_);
	}
}

// ---------- sending ----------

void MainWindow::sendValue(const QString& key, const QString& value) {
	if (!running_) return;
	for (auto& entry : pending_) {
		if (entry.first == key) {
			entry.second = value;
			return;
		}
	}
	if (pending_.isEmpty()) pendingSince_ = clock_.elapsed();
	pending_.append({key, value});
	if (!flushTimer_->isActive()) flushTimer_->start();
}

void MainWindow::flushPending() {
	while (!pending_.isEmpty() && running_) {
		const auto& entry = pending_.first();
		if (!client_.setValue(entry.first.toStdString(), entry.second.toStdString(), kSendTimeoutMs)) break;
		pending_.removeFirst();
	}
	if (pending_.isEmpty()) return;
	if (!running_ || clock_.elapsed() - pendingSince_ > 2000) { // queue stayed full / driver gone: give up
		noteSendResult(false, pending_.first().first);
		pending_.clear();
		return;
	}
	if (!flushTimer_->isActive()) flushTimer_->start(); // command queue momentarily full: retry shortly
}

void MainWindow::sendAction(Action action, bool fast) {
	flushPending(); // keep value changes ahead of actions such as "save"
	const char* name = actionName(action);
	noteSendResult(client_.sendAction(action, fast, kSendTimeoutMs), QString::fromLatin1(name ? name : "action"));
}

void MainWindow::noteSendResult(bool ok, const QString& what) {
	if (ok) statusBar()->clearMessage();
	else statusBar()->showMessage(QStringLiteral("Could not send \"%1\" to the driver").arg(what), 4000);
}

void MainWindow::markEdited(QWidget* w) { editedAt_[w] = clock_.elapsed(); }

bool MainWindow::recentlyEdited(const QWidget* w) const {
	const auto it = editedAt_.constFind(w);
	return it != editedAt_.constEnd() && clock_.elapsed() - it.value() < kEditHoldMs;
}

// ---------- status ----------

void MainWindow::poll() {
	const qint64 now = clock_.elapsed();

	if (!client_.connected() && now - lastConnectAttempt_ >= 500) {
		lastConnectAttempt_ = now;
		std::string error;
		if (client_.connect(&error)) {
			connectError_.clear();
			counterSeen_ = false;
			connectedAt_ = lastAdvance_ = now;
		} else {
			connectError_ = QString::fromStdString(error);
		}
	}

	Status st{};
	bool running = false;
	if (client_.connected()) {
		if (client_.status(st)) {
			// Only trust a mapping once its status counter has been seen moving.
			if (counterSeen_ && st.statusCounter != lastCounter_) lastAdvance_ = now;
			lastCounter_ = st.statusCounter;
			counterSeen_ = true;
			running = lastAdvance_ > connectedAt_ && now - lastAdvance_ <= kStaleMs;
			// Follow the backend that is really there: its settings live in its own folder.
			if (running && ((st.flags & kStatusOpenXr) != 0) != openXr_) {
				setBackend((st.flags & kStatusOpenXr) != 0);
				loadIni();
				statusBar()->showMessage(openXr_ ? QStringLiteral("Connected to the OpenXR layer (OXRMC AutoCal)")
				                                 : QStringLiteral("Connected to the SteamVR driver"), 8000);
			}
		}
		// Release the mapping of a dead or hung driver so a restarted one can create a fresh channel.
		if (!running && (!client_.driverAlive(3000) || now - lastAdvance_ > 3000)) {
			client_.disconnect();
			connectError_ = QStringLiteral("the driver is not responding");
		}
	}

	if (running != running_ || !everPolled_) {
		everPolled_ = true;
		running_ = running;
		if (running) loadIni(); // mirror the file whenever a driver appears
		else pending_.clear();
		setConnected(running);
	}
	if (!running) {
		const bool plainlyAbsent = connectError_.isEmpty() || connectError_.contains(QLatin1String("not found"));
		connectionLabel_->setText(plainlyAbsent ? (openXr_ ? QStringLiteral("Not running — the OpenXR layer runs while a VR game or the setup wizard is open")
		                                                   : QStringLiteral("Driver not running — start SteamVR"))
		                                        : QStringLiteral("Driver not running — %1").arg(connectError_));
		return;
	}
	if (iniReloadAt_ >= 0 && now >= iniReloadAt_) {
		iniReloadAt_ = -1;
		loadIni();
	}
	applyStatus(st);
}

void MainWindow::setConnected(bool running) {
	for (QWidget* page : pages_) page->setEnabled(running);
	if (!running) {
		for (QLabel* b : {badgeDriver_, badgeHooked_, badgeTracker_, badgeHmd_, badgeActive_, badgeCalibrated_})
			setBadge(b, false);
		clearReadout();
		messageLabel_->clear();
		iniReloadAt_ = -1;
	}
}

void MainWindow::setBadge(QLabel* badge, bool on, bool warnWhenOff) {
	const int state = !running_ ? (badge == badgeDriver_ ? 2 : 0) : on ? 1 : warnWhenOff ? 2 : 3;
	const QVariant old = badge->property("badgeState");
	if (old.isValid() && old.toInt() == state) return;
	badge->setProperty("badgeState", state);
	static const char* const kColors[][2] = {
		{"#ececec", "#a0a0a0"}, // unknown (no driver)
		{"#2e9d55", "#ffffff"}, // on
		{"#c8502f", "#ffffff"}, // off, needs attention
		{"#d4d4d4", "#505050"}, // off
	};
	badge->setStyleSheet(
	    QStringLiteral("QLabel { background: %1; color: %2; border-radius: 4px; padding: 3px 6px; font-weight: bold; }")
	        .arg(QLatin1String(kColors[state][0]), QLatin1String(kColors[state][1])));
}

void MainWindow::clearReadout() {
	for (auto& row : poseCells_)
		for (QLabel* cell : row) cell->setText(kDash);
	rateLabel_->setText(QStringLiteral("Pose rate: ") + kDash);
	hookLabel_->setText(QStringLiteral("Hook time: ") + kDash);
	uptimeLabel_->clear();
	lockLabel_->setText(QStringLiteral("Reference pose"));
}

void MainWindow::setPoseRow(int row, const PoseStatus& pose) {
	const Euler e = toEuler(normalize(Quat{pose.q[0], pose.q[1], pose.q[2], pose.q[3]}));
	const double values[6] = {pose.p[0] * 100, pose.p[1] * 100, pose.p[2] * 100,
	                          e.pitch * kRadToDeg, e.yaw * kRadToDeg, e.roll * kRadToDeg};
	for (int c = 0; c < 6; ++c) {
		const double v = std::isfinite(values[c]) && std::fabs(values[c]) >= 0.005 ? values[c] : 0.0; // no "-0.00"
		poseCells_[row][c]->setText(QString::number(v, 'f', 2));
	}
}

void MainWindow::syncCheck(QCheckBox* box, bool value) {
	if (box->isChecked() != value && !recentlyEdited(box)) box->setChecked(value);
}

void MainWindow::syncDouble(QDoubleSpinBox* spin, double value) {
	if (!std::isfinite(value) || recentlyEdited(spin)) return;
	const QSlider* slider = sliders_.value(spin);
	if (slider && slider->isSliderDown()) return;
	const QLineEdit* edit = spin->findChild<QLineEdit*>();
	if (spin->hasFocus() && edit && edit->isModified()) return; // the user is typing a value
	if (std::fabs(spin->value() - value) < 0.5 * std::pow(10.0, -spin->decimals())) return;
	setSpinSilently(spin, value);
}

void MainWindow::updateDevices(const Status& st) {
	if (recentlyEdited(deviceCombo_) || deviceCombo_->view()->isVisible()) return;
	struct Item {
		QString serial, text;
	};
	QVector<Item> items;
	QString signature = wantedSerial_ + QLatin1Char('\n');
	bool wantedListed = wantedSerial_.isEmpty();
	for (uint32_t i = 0; i < kMaxDevices; ++i) {
		const DeviceStatus& d = st.devices[i];
		if (!d.present || d.deviceClass == 1) continue; // the HMD cannot be its own reference
		const QString serial = fixedText(d.serial, sizeof(d.serial));
		if (serial.isEmpty()) continue;
		const bool inUse = d.role == static_cast<uint8_t>(DeviceRole::Reference);
		const QString text = QStringLiteral("%1  (%2%3)").arg(serial, QString::fromLatin1(deviceClassName(d.deviceClass)),
		                                                      inUse ? QStringLiteral(", in use") : QString());
		signature += text + QLatin1Char('\n');
		wantedListed = wantedListed || serial == wantedSerial_;
		items.append({serial, text});
	}
	if (signature == deviceSignature_) return;
	deviceSignature_ = signature;
	const QSignalBlocker block(deviceCombo_);
	deviceCombo_->clear();
	deviceCombo_->addItem(QStringLiteral("(automatic: first tracker)"), QString());
	if (!wantedListed) deviceCombo_->addItem(QStringLiteral("%1  (not connected)").arg(wantedSerial_), wantedSerial_);
	for (const Item& item : items) deviceCombo_->addItem(item.text, item.serial);
	const int index = deviceCombo_->findData(wantedSerial_);
	deviceCombo_->setCurrentIndex(index >= 0 ? index : 0);
}

void MainWindow::applyStatus(const Status& st) {
	const uint32_t f = st.flags;
	const auto has = [f](uint32_t bit) { return (f & bit) != 0; };
	const quint64 seconds = st.uptimeMs / 1000;
	connectionLabel_->setText(has(kStatusEnabled) ? QStringLiteral("Driver running")
	                                              : QStringLiteral("Driver running — disabled by the master switch"));
	uptimeLabel_->setText(QStringLiteral("up %1:%2:%3")
	                          .arg(seconds / 3600)
	                          .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'))
	                          .arg(seconds % 60, 2, 10, QLatin1Char('0')));

	setBadge(badgeDriver_, true);
	setBadge(badgeHooked_, has(kStatusHooked), true);
	setBadge(badgeTracker_, has(kStatusTrackerConnected), true);
	setBadge(badgeHmd_, has(kStatusHmdSeen), true);
	setBadge(badgeActive_, has(kStatusActive));
	setBadge(badgeCalibrated_, has(kStatusCalibrated));

	const bool active = has(kStatusActive);
	const QString activateText = active ? QStringLiteral("Deactivate")
	                             : has(kStatusAutoActivatePending) ? QStringLiteral("Activate (auto pending)")
	                                                               : QStringLiteral("Activate");
	if (activateButton_->text() != activateText || active != active_) {
		active_ = active;
		activateButton_->setText(activateText);
		activateButton_->setStyleSheet(active ? QStringLiteral("QPushButton:enabled { color: #b03a1e; }")
		                                      : QStringLiteral("QPushButton:enabled { color: #1f7a40; }"));
	}
	lockLabel_->setText(has(kStatusReferenceLocked) ? QStringLiteral("Reference pose: locked")
	                                                : QStringLiteral("Reference pose: not locked"));
	if (!recentlyEdited(recordButton_)) {
		const bool recording = has(kStatusRecording);
		if (recordButton_->isChecked() != recording) recordButton_->setChecked(recording);
		recordButton_->setText(recording ? QStringLiteral("Stop recording") : QStringLiteral("Record telemetry"));
	}

	if (!recentlyEdited(typeCombo_) && !typeCombo_->view()->isVisible()) {
		if (st.trackerType < 5 && typeCombo_->currentIndex() != static_cast<int>(st.trackerType))
			typeCombo_->setCurrentIndex(static_cast<int>(st.trackerType));
		deviceCombo_->setEnabled(typeCombo_->currentIndex() == 0);
	}
	updateDevices(st);

	syncDouble(translationStrength_, st.translationStrength);
	syncDouble(rotationStrength_, st.rotationStrength);
	syncDouble(stabilizerStrength_, st.stabilizerStrength);
	syncDouble(offsetForward_, st.offsetForward);
	syncDouble(offsetDown_, st.offsetDown);
	syncDouble(offsetRight_, st.offsetRight);
	syncDouble(offsetYaw_, st.offsetYaw);
	syncCheck(stabilizerEnabled_, has(kStatusStabilizer));
	syncCheck(modifierEnabled_, has(kStatusModifier));
	syncCheck(controllers_, has(kStatusControllers));
	syncCheck(enabled_, has(kStatusEnabled));

	setPoseRow(0, st.tracker);
	setPoseRow(1, st.reference);
	setPoseRow(2, st.delta);
	rateLabel_->setText(QStringLiteral("Pose rate: %1 Hz").arg(st.poseRateHz, 0, 'f', 0));
	hookLabel_->setText(QStringLiteral("Hook time: %1 µs avg, %2 µs max")
	                        .arg(st.hookMicrosAvg, 0, 'f', 1)
	                        .arg(st.hookMicrosMax, 0, 'f', 1));

	const QString message = fixedText(st.message, sizeof(st.message));
	if (messageLabel_->text() != message) messageLabel_->setText(message);
}
