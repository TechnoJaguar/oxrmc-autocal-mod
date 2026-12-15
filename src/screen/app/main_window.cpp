#include "main_window.h"

#include <algorithm>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDir>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QVBoxLayout>

#include <windows.h>
#include <urlmon.h>

#include <cmath>
#include <functional>

#include "../../runtime/runtime.h"
#include "../../shared/updater.h"
#include "../model.h"
#include "style.h"
#include "widgets.h"

namespace ovrmc::screen::ui {

namespace {

constexpr int kHotkeyCentre = 1, kHotkeyToggle = 2, kHotkeyGainUp = 3, kHotkeyGainDown = 4;

QIcon appIcon() {
	QPixmap pm(64, 64);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(kPanel);
	p.drawRoundedRect(QRectF(2, 2, 60, 60), 12, 12);
	p.setPen(QPen(kAccent, 5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.setBrush(Qt::NoBrush);
	p.drawRoundedRect(QRectF(13, 15, 38, 26), 4, 4); // a monitor
	p.drawLine(QPointF(24, 50), QPointF(40, 50));
	p.setPen(QPen(kOk, 4, Qt::SolidLine, Qt::RoundCap));
	p.drawLine(QPointF(22, 34), QPointF(42, 22)); // tilted horizon
	return QIcon(pm);
}

// Qt style sheets can only take glyphs from image files: paint the three we need into the temp folder.
QString makeStyleIcons() {
	const QString dir = QDir::tempPath() + QStringLiteral("/ovrmc-screen-ui");
	QDir().mkpath(dir);
	const auto save = [&](const QString& name, int size, const std::function<void(QPainter&)>& draw) {
		QPixmap pm(size, size);
		pm.fill(Qt::transparent);
		QPainter p(&pm);
		p.setRenderHint(QPainter::Antialiasing);
		draw(p);
		p.end();
		pm.save(dir + QLatin1Char('/') + name);
	};
	save(QStringLiteral("check.png"), 32, [](QPainter& p) {
		p.setPen(QPen(Qt::white, 4.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.drawPolyline(QPolygonF({QPointF(7, 17), QPointF(13.5, 23), QPointF(25, 9)}));
	});
	save(QStringLiteral("up.png"), 20, [](QPainter& p) {
		p.setPen(Qt::NoPen);
		p.setBrush(kMuted);
		p.drawPolygon(QPolygonF({QPointF(3, 14), QPointF(10, 5), QPointF(17, 14)}));
	});
	save(QStringLiteral("down.png"), 20, [](QPainter& p) {
		p.setPen(Qt::NoPen);
		p.setBrush(kMuted);
		p.drawPolygon(QPolygonF({QPointF(3, 6), QPointF(10, 15), QPointF(17, 6)}));
	});
	return dir;
}

// "CTRL+ALT+C" -> RegisterHotKey arguments. Returns false for unparsable text; "NONE"/"" = unbound.
bool parseHotkey(const QString& textIn, UINT& mods, UINT& vk, bool& bound) {
	mods = 0;
	vk = 0;
	bound = false;
	const QString text = textIn.trimmed().toUpper();
	if (text.isEmpty() || text == QStringLiteral("NONE")) return true;
	const QStringList parts = text.split(QLatin1Char('+'), Qt::SkipEmptyParts);
	for (const QString& raw : parts) {
		const QString t = raw.trimmed();
		if (t == QStringLiteral("CTRL") || t == QStringLiteral("CONTROL")) mods |= MOD_CONTROL;
		else if (t == QStringLiteral("ALT")) mods |= MOD_ALT;
		else if (t == QStringLiteral("SHIFT")) mods |= MOD_SHIFT;
		else if (t == QStringLiteral("WIN")) mods |= MOD_WIN;
		else if (vk != 0) return false; // two keys
		else if (t.size() == 1 && ((t[0] >= QLatin1Char('A') && t[0] <= QLatin1Char('Z')) ||
		                           (t[0] >= QLatin1Char('0') && t[0] <= QLatin1Char('9'))))
			vk = static_cast<UINT>(t[0].unicode());
		else if (t.size() >= 2 && t[0] == QLatin1Char('F') && t.mid(1).toInt() >= 1 && t.mid(1).toInt() <= 24)
			vk = static_cast<UINT>(VK_F1 + t.mid(1).toInt() - 1);
		else if (t.startsWith(QStringLiteral("NUM")) && t.size() == 4 && t[3].isDigit())
			vk = static_cast<UINT>(VK_NUMPAD0 + t[3].digitValue());
		else {
			static const struct {
				const char* name;
				UINT vk;
			} names[] = {{"SPACE", VK_SPACE}, {"HOME", VK_HOME},   {"END", VK_END},     {"INS", VK_INSERT},
			             {"INSERT", VK_INSERT}, {"DEL", VK_DELETE}, {"DELETE", VK_DELETE}, {"PGUP", VK_PRIOR},
			             {"PGDN", VK_NEXT},   {"UP", VK_UP},       {"DOWN", VK_DOWN},   {"LEFT", VK_LEFT},
			             {"RIGHT", VK_RIGHT}, {"PAUSE", VK_PAUSE}, {"TAB", VK_TAB},     {"BACKSPACE", VK_BACK}};
			bool found = false;
			for (const auto& n : names) {
				if (t == QLatin1String(n.name)) {
					vk = n.vk;
					found = true;
				}
			}
			if (!found) return false;
		}
	}
	if (vk == 0) return false;
	bound = true;
	return true;
}

Profile demoProfile() {
	Profile p;
	p.name = "Demo (screenshots)";
	p.notes = "Example values used for the --screenshot review pages. Not saved.";
	p.geometry.eyeUp = 47;
	p.geometry.eyeForward = -23;
	p.geometry.fromVr = true;
	p.geometry.layout = ScreenLayout::Triple; // three 32" 16:9 screens
	p.geometry.screenWidth = 70.8;
	p.geometry.screenHeight = 39.8;
	p.geometry.eyeDistance = 75;
	p.geometry.bezel = 1.5;
	p.geometry.sideAngle = 50;
	p.geometry.fovType = FovType::Vertical;
	p.geometry.gameFov = 30;
	p.axes[kYawAxis].maxInput = 30;
	p.axes[kYawAxis].maxOutput = 90;
	p.axes[kYawAxis].points = {{3, 0}, {12, 9}, {22, 24}, {30, 30}};
	p.filter.kind = FilterKind::Accela;
	p.outputs.trackir = true;
	return p;
}

} // namespace

MainWindow::MainWindow(const WindowOptions& options, QWidget* parent)
	: QWidget(parent), options_(options), registration_(L"Software") {
	setObjectName(QStringLiteral("root"));
	setWindowTitle(QStringLiteral("OVRMC Screen Correction"));
	setWindowIcon(appIcon());
	setStyleSheet(appStyleSheet(makeStyleIcons()));
	resize(1200, 860);
	setMinimumSize(1040, 700);

	// ---- settings
	if (options_.sandbox) {
		settings_.profiles = starterProfiles();
		settings_.profiles.insert(settings_.profiles.begin(), demoProfile());
		settings_.activeProfile = settings_.profiles.front().name;
	} else {
		std::string err;
		if (!loadScreenSettings(settings_, screenConfigPath(), &err)) {
			// The file is there but could not be read (locked by a sync or antivirus tool, say). Saving now would
			// replace the user's profiles with the starter ones.
			saveBlocked_ = true;
			saveError_ = QStringLiteral("Settings could not be read (%1). Nothing is saved this session; close and "
			                            "start again.").arg(QString::fromStdString(err));
		}
	}
	if (!options_.profile.isEmpty() && settings_.find(options_.profile.toStdString()))
		settings_.activeProfile = options_.profile.toStdString();
	settings_.active();
	switcher_.noteManualSelection(settings_.activeProfile); // the profile to return to after a game

	// The main ini is only read (never created) here: it belongs to the VR driver.
	std::error_code ec;
	const std::filesystem::path mainIni = calibrationConfigFile();
	if (!mainIni.empty() && std::filesystem::exists(mainIni, ec)) mainIniLoaded_ = loadConfig(mainSettings_);

	// ---- engine
	EngineOptions eo;
	eo.appDir = appDir();
	if (!options_.sandbox) eo.userGameList = userGameListPath();
	if (options_.sandbox) {
		const std::string suffix = std::to_string(GetCurrentProcessId());
		eo.ftNames.mapping = "OVRMC_Sandbox_FT_SharedMem_" + suffix;
		eo.ftNames.mutex = "OVRMC_Sandbox_FT_Mutext_" + suffix;
		eo.dryOutputs = true;
	}
	engine_ = std::make_unique<Engine>(eo);
	if (mainIniLoaded_) engine_->setMainTracker(mainSettings_.tracker);
	engine_->setProfile(prof());
	engine_->start();
	vjoyProbe_ = loadVjoy();

	// ---- layout: sidebar + pages
	auto* root = new QHBoxLayout(this);
	root->setContentsMargins(0, 0, 0, 0);
	root->setSpacing(0);

	auto* sidebar = new QFrame(this);
	sidebar->setObjectName(QStringLiteral("sidebar"));
	sidebar->setFixedWidth(206);
	auto* side = new QVBoxLayout(sidebar);
	side->setContentsMargins(14, 18, 14, 14);
	side->setSpacing(4);
	auto* brand = new QLabel(QStringLiteral("SCREEN CORRECTION"), sidebar);
	brand->setObjectName(QStringLiteral("eyebrow"));
	side->addWidget(brand);
	auto* brand2 = new QLabel(QStringLiteral("OpenVR Motion\nCompensation"), sidebar);
	brand2->setObjectName(QStringLiteral("h2"));
	side->addWidget(brand2);
	side->addSpacing(18);

	stack_ = new QStackedWidget(this);
	stack_->setObjectName(QStringLiteral("pages"));
	struct PageDef {
		const char* name;
		QWidget* (MainWindow::*build)();
	};
	const PageDef pages[] = {{"Home", &MainWindow::buildHome},           {"Set up", &MainWindow::buildSetup},
	                         {"Axes", &MainWindow::buildAxes},           {"Smoothing", &MainWindow::buildSmoothing},
	                         {"Geometry", &MainWindow::buildGeometry},   {"Outputs", &MainWindow::buildOutputs},
	                         {"Test", &MainWindow::buildTest},           {"Options", &MainWindow::buildOptions}};
	for (const PageDef& def : pages) {
		const int index = stack_->count();
		auto* scroll = new QScrollArea(stack_);
		scroll->setWidgetResizable(true);
		scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		scroll->setWidget((this->*def.build)());
		stack_->addWidget(scroll);
		pageNames_.push_back(QString::fromLatin1(def.name));
		auto* b = new QPushButton(QString::fromLatin1(def.name), sidebar);
		b->setObjectName(QStringLiteral("nav"));
		b->setCheckable(true);
		b->setCursor(Qt::PointingHandCursor);
		connect(b, &QPushButton::clicked, this, [this, index] { showPage(index); });
		side->addWidget(b);
		nav_.push_back(b);
	}
	side->addStretch(1);
	auto* statusRow = new QHBoxLayout();
	sidebarLight_ = new Light(sidebar);
	statusRow->addWidget(sidebarLight_);
	sidebarStatus_ = new QLabel(QStringLiteral("Stopped"), sidebar);
	sidebarStatus_->setObjectName(QStringLiteral("muted"));
	sidebarStatus_->setWordWrap(true);
	statusRow->addWidget(sidebarStatus_, 1);
	side->addLayout(statusRow);

	root->addWidget(sidebar);
	root->addWidget(stack_, 1);

	// ---- timers
	liveTimer_ = new QTimer(this);
	liveTimer_->setInterval(33);
	connect(liveTimer_, &QTimer::timeout, this, [this] { refreshLive(); });
	liveTimer_->start();
	saveTimer_ = new QTimer(this);
	saveTimer_->setSingleShot(true);
	saveTimer_->setInterval(600);
	connect(saveTimer_, &QTimer::timeout, this, [this] { saveNow(); });
	gameTimer_ = new QTimer(this);
	gameTimer_->setInterval(2000);
	connect(gameTimer_, &QTimer::timeout, this, [this] { pollGames(); });
	if (!options_.sandbox) gameTimer_->start();

	reload();
	showPage(0);

	if (!options_.sandbox) {
		showMessage_ = RegisterWindowMessageW(kShowMessageName);
		(void)winId(); // a native window must exist to receive the broadcast and the hotkeys
		// A previous run that died while "only while running" was registered: put the old values back.
		if (settings_.regSaved && settings_.registration != RegistrationMode::Permanent) unregisterClients();

		if (QSystemTrayIcon::isSystemTrayAvailable()) {
			tray_ = new QSystemTrayIcon(appIcon(), this);
			tray_->setToolTip(QStringLiteral("OVRMC Screen Correction"));
			auto* menu = new QMenu(this);
			menu->addAction(QStringLiteral("Show"), this, [this] {
				showNormal();
				raise();
				activateWindow();
			});
			menu->addAction(QStringLiteral("Start / stop outputs"), this,
			                [this] { setOutputsRunning(!engine_->outputsRunning()); });
			menu->addAction(QStringLiteral("Centre"), this, [this] { engine_->centre(); });
			menu->addAction(QStringLiteral("Check for updates (v%1)").arg(ovrmc::updater::currentVersion()), this,
			                [this] { ovrmc::updater::checkForUpdates(this, tray_, true); });
			menu->addSeparator();
			menu->addAction(QStringLiteral("Quit"), this, [this] {
				shutdown();
				QApplication::quit();
			});
			tray_->setContextMenu(menu);
			connect(tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
				if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick) {
					showNormal();
					raise();
					activateWindow();
				}
			});
			tray_->show();
		}
		applyHotkeys();
		QTimer::singleShot(5000, this, [this] { ovrmc::updater::checkForUpdates(this, tray_); });
	}
	refreshRegistration();
	if (options_.startOutputs || (!options_.sandbox && settings_.autoStart)) setOutputsRunning(true);
	pollGames();
}

MainWindow::~MainWindow() { shutdown(); }

void MainWindow::shutdown() {
	if (shutDown_) return;
	shutDown_ = true;
	if (liveTimer_) liveTimer_->stop();
	if (engine_) {
		if (engine_->outputsRunning()) setOutputsRunning(false);
		engine_->stop();
	}
	if (!options_.sandbox) {
		UnregisterHotKey(reinterpret_cast<HWND>(winId()), kHotkeyCentre);
		UnregisterHotKey(reinterpret_cast<HWND>(winId()), kHotkeyToggle);
		UnregisterHotKey(reinterpret_cast<HWND>(winId()), kHotkeyGainUp);
		UnregisterHotKey(reinterpret_cast<HWND>(winId()), kHotkeyGainDown);
		if (settings_.regSaved && settings_.registration != RegistrationMode::Permanent) unregisterClients();
		saveNow();
	}
	if (tray_) tray_->hide();
}

std::filesystem::path MainWindow::appDir() const {
	return std::filesystem::path(QCoreApplication::applicationDirPath().toStdWString());
}

int MainWindow::pageCount() const { return stack_->count(); }
QString MainWindow::pageName(int index) const { return pageNames_[static_cast<size_t>(index)]; }

// A short fade when a page or step comes in. Off in the sandbox (screenshots, self-test) and when Windows'
// "animation effects" setting is off.
void MainWindow::fadeIn(QWidget* w) {
	if (options_.sandbox || !w || !isVisible()) return;
	BOOL animations = TRUE;
	if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0) && !animations) return;
	auto* effect = new QGraphicsOpacityEffect(w);
	w->setGraphicsEffect(effect);
	auto* a = new QPropertyAnimation(effect, "opacity", effect);
	a->setDuration(170);
	a->setStartValue(0.0);
	a->setEndValue(1.0);
	a->setEasingCurve(QEasingCurve::OutCubic);
	// The effect goes away afterwards: a page drawn through one is slower and its text less sharp.
	connect(a, &QPropertyAnimation::finished, w, [w, effect] {
		if (w->graphicsEffect() == effect) w->setGraphicsEffect(nullptr);
	});
	a->start();
}

void MainWindow::showPage(int index) {
	if (stack_->currentIndex() != index) fadeIn(stack_->widget(index));
	stack_->setCurrentIndex(index);
	for (size_t i = 0; i < nav_.size(); ++i) nav_[i]->setChecked(static_cast<int>(i) == index);
	refreshRegistration();
}

void MainWindow::refreshNow() {
	for (const auto& f : derived_) f();
	refreshLive();
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result) {
	const MSG* msg = static_cast<const MSG*>(message);
	if (msg && showMessage_ != 0 && msg->message == showMessage_) {
		showNormal();
		raise();
		activateWindow();
		return true;
	}
	if (msg && msg->message == WM_HOTKEY && engine_) {
		if (msg->wParam == kHotkeyCentre) engine_->centre();
		else if (msg->wParam == kHotkeyToggle) engine_->setEnabled(!engine_->enabled());
		else if (msg->wParam == kHotkeyGainUp || msg->wParam == kHotkeyGainDown) {
			const double step = msg->wParam == kHotkeyGainUp ? kMasterGainStep : -kMasterGainStep;
			prof().masterGain = std::clamp(std::round((prof().masterGain + step) * 100.0) / 100.0, 0.0, kMasterGainMax);
			reload();
			changed();
		}
		return true;
	}
	return QWidget::nativeEvent(eventType, message, result);
}

void MainWindow::closeEvent(QCloseEvent* event) {
	shutdown();
	event->accept();
	QApplication::quit();
}

void MainWindow::changeEvent(QEvent* event) {
	QWidget::changeEvent(event);
	// minimise to the tray
	if (event->type() == QEvent::WindowStateChange && isMinimized() && tray_ && tray_->isVisible())
		QTimer::singleShot(0, this, [this] { hide(); });
}

// ---------- layout helpers ----------

QWidget* MainWindow::makePage(const QString& eyebrow, const QString& title, const QString& intro, QVBoxLayout** body) {
	auto* page = new QWidget();
	page->setObjectName(QStringLiteral("page"));
	auto* v = new QVBoxLayout(page);
	v->setContentsMargins(28, 22, 28, 22);
	v->setSpacing(14);
	auto* e = new QLabel(eyebrow.toUpper(), page);
	e->setObjectName(QStringLiteral("eyebrow"));
	v->addWidget(e);
	auto* t = new QLabel(title, page);
	t->setObjectName(QStringLiteral("h1"));
	v->addWidget(t);
	if (!intro.isEmpty()) {
		auto* i = mutedLabel(intro);
		v->addWidget(i);
	}
	*body = v;
	return page;
}

QFrame* MainWindow::makeCard(const QString& title, QVBoxLayout** body, const QString& subtitle) {
	auto* card = new QFrame();
	card->setObjectName(QStringLiteral("card"));
	auto* v = new QVBoxLayout(card);
	v->setContentsMargins(18, 14, 18, 16);
	v->setSpacing(10);
	if (!title.isEmpty()) {
		auto* t = new QLabel(title, card);
		t->setObjectName(QStringLiteral("h2"));
		v->addWidget(t);
	}
	if (!subtitle.isEmpty()) v->addWidget(mutedLabel(subtitle));
	*body = v;
	return card;
}

QLabel* MainWindow::mutedLabel(const QString& text) {
	auto* l = new QLabel(text);
	l->setObjectName(QStringLiteral("muted"));
	l->setWordWrap(true);
	return l;
}

void MainWindow::addRow(QGridLayout* grid, int row, const QString& label, QWidget* field, const QString& hint) {
	auto* l = new QLabel(label);
	grid->addWidget(l, row, 0, Qt::AlignVCenter | Qt::AlignLeft);
	grid->addWidget(field, row, 1);
	if (!hint.isEmpty()) grid->addWidget(mutedLabel(hint), row, 2);
}

// ---------- bound controls ----------

Profile& MainWindow::prof() { return settings_.active(); }

void MainWindow::changed() {
	if (loading_) return;
	engine_->setProfile(prof());
	for (const auto& f : derived_) f();
	scheduleSave();
}

void MainWindow::reload() {
	loading_ = true;
	for (const auto& f : loaders_) f();
	loading_ = false;
	for (const auto& f : derived_) f();
}

QDoubleSpinBox* MainWindow::boundSpin(double lo, double hi, double step, int decimals, const QString& suffix,
                                      std::function<double&(Profile&)> ref) {
	auto* s = new QDoubleSpinBox();
	s->setRange(lo, hi);
	s->setSingleStep(step);
	s->setDecimals(decimals);
	if (!suffix.isEmpty()) s->setSuffix(QStringLiteral(" ") + suffix);
	s->setMinimumWidth(110);
	s->setKeyboardTracking(false);
	loaders_.push_back([this, s, ref] { s->setValue(ref(prof())); });
	connect(s, &QDoubleSpinBox::valueChanged, this, [this, ref](double v) {
		if (loading_) return;
		ref(prof()) = v;
		changed();
	});
	return s;
}

QCheckBox* MainWindow::boundCheck(const QString& text, std::function<bool&(Profile&)> ref) {
	auto* c = new QCheckBox(text);
	loaders_.push_back([this, c, ref] { c->setChecked(ref(prof())); });
	connect(c, &QCheckBox::toggled, this, [this, ref](bool on) {
		if (loading_) return;
		ref(prof()) = on;
		changed();
	});
	return c;
}

QComboBox* MainWindow::boundCombo(const std::vector<std::pair<QString, int>>& items, std::function<int(Profile&)> get,
                                  std::function<void(Profile&, int)> set) {
	auto* c = new QComboBox();
	for (const auto& [text, value] : items) c->addItem(text, value);
	loaders_.push_back([this, c, get] {
		const int idx = c->findData(get(prof()));
		c->setCurrentIndex(idx < 0 ? 0 : idx);
	});
	connect(c, &QComboBox::currentIndexChanged, this, [this, c, set](int) {
		if (loading_) return;
		set(prof(), c->currentData().toInt());
		changed();
	});
	return c;
}

QWidget* MainWindow::stepper(const QString& caption, double step, int decimals, const QString& unit, double lo, double hi,
                             std::function<double&(Profile&)> ref, std::function<double(double)> display) {
	auto* w = new QWidget();
	w->setObjectName(QStringLiteral("plain"));
	auto* h = new QHBoxLayout(w);
	h->setContentsMargins(0, 0, 0, 0);
	h->setSpacing(10);
	auto* cap = new QLabel(caption, w);
	cap->setMinimumWidth(210);
	h->addWidget(cap);
	auto* minus = new QPushButton(QStringLiteral("−"), w);
	minus->setObjectName(QStringLiteral("step"));
	minus->setAutoRepeat(true);
	auto* value = new QLabel(w);
	value->setObjectName(QStringLiteral("value"));
	value->setAlignment(Qt::AlignCenter);
	value->setMinimumWidth(110);
	auto* plus = new QPushButton(QStringLiteral("+"), w);
	plus->setObjectName(QStringLiteral("step"));
	plus->setAutoRepeat(true);
	h->addWidget(minus);
	h->addWidget(value);
	h->addWidget(plus);
	h->addStretch(1);
	const auto show = [this, value, ref, decimals, unit, display] {
		const double v = ref(prof());
		value->setText(QStringLiteral("%1 %2").arg(display ? display(v) : v, 0, 'f', decimals).arg(unit));
	};
	derived_.push_back(show);
	const auto bump = [this, ref, lo, hi, step](double dir) {
		double& v = ref(prof());
		v = std::clamp(std::round((v + dir * step) / step) * step, lo, hi);
		reload();
		changed();
	};
	connect(minus, &QPushButton::clicked, this, [bump] { bump(-1); });
	connect(plus, &QPushButton::clicked, this, [bump] { bump(+1); });
	return w;
}

// ---------- actions ----------

void MainWindow::setOutputsRunning(bool on) {
	if (on) {
		if (!options_.sandbox && settings_.registration == RegistrationMode::WhileRunning) registerClients();
		engine_->startOutputs();
	} else {
		engine_->stopOutputs();
		if (!options_.sandbox && settings_.registration == RegistrationMode::WhileRunning) unregisterClients();
	}
	refreshLive();
	refreshRegistration();
}

QString MainWindow::leverWords() const {
	const GeometrySettings& g = const_cast<MainWindow*>(this)->prof().geometry;
	const double up = g.eyeUp + g.trimUp, fwd = g.eyeForward + g.trimForward, right = g.eyeRight + g.trimRight;
	if (std::fabs(up) < 0.05 && std::fabs(fwd) < 0.05 && std::fabs(right) < 0.05)
		return QStringLiteral("The pivot is at your eyes (no lever arm): only rotations are corrected.");
	QStringList parts;
	if (std::fabs(up) >= 0.05)
		parts << QStringLiteral("%1 cm %2").arg(std::fabs(up), 0, 'f', 1).arg(up > 0 ? QStringLiteral("below") : QStringLiteral("above"));
	if (std::fabs(fwd) >= 0.05)
		parts << QStringLiteral("%1 cm %2").arg(std::fabs(fwd), 0, 'f', 1).arg(fwd > 0 ? QStringLiteral("behind") : QStringLiteral("in front of"));
	if (std::fabs(right) >= 0.05)
		parts << QStringLiteral("%1 cm to the %2 of").arg(std::fabs(right), 0, 'f', 1).arg(right > 0 ? QStringLiteral("left") : QStringLiteral("right"));
	QString s = QStringLiteral("The pivot is ") + parts.join(QStringLiteral(", "));
	if (!s.endsWith(QStringLiteral(" of"))) s += QStringLiteral(" ");
	else s += QStringLiteral(" ");
	return s + QStringLiteral("your eyes.");
}

QString MainWindow::leverImplication() const {
	const Vec3 L = leverArm(const_cast<MainWindow*>(this)->prof().geometry);
	const double a = 5.0 * kDegToRad;
	const double pitch = 2 * std::sqrt(L.y * L.y + L.z * L.z) * std::sin(a / 2) * 1000;
	const double roll = 2 * std::sqrt(L.x * L.x + L.y * L.y) * std::sin(a / 2) * 1000;
	const double yaw = 2 * std::sqrt(L.x * L.x + L.z * L.z) * std::sin(a / 2) * 1000;
	return QStringLiteral("At 5° pitch your eyes move %1 mm, at 5° roll %2 mm, at 5° yaw %3 mm relative to the screens.")
		.arg(pitch, 0, 'f', 0)
		.arg(roll, 0, 'f', 0)
		.arg(yaw, 0, 'f', 0);
}

void MainWindow::importVrCalibration() {
	std::error_code ec;
	const std::filesystem::path mainIni = calibrationConfigFile();
	QString result;
	if (mainIni.empty() || !std::filesystem::exists(mainIni, ec) || !loadConfig(mainSettings_)) {
		mainIniLoaded_ = false;
		result = QStringLiteral("No VR calibration found (%1 does not exist). Run the VR setup wizard first, or use "
		                        "\"Set up by eye\".")
		             .arg(QString::fromStdWString(mainIni.wstring()));
		if (setupImportResult_) {
			setupImportResult_->setStyleSheet(colorCss(kWarn));
			setupImportResult_->setText(result);
		}
		return;
	}
	mainIniLoaded_ = true;
	engine_->setMainTracker(mainSettings_.tracker);
	const TrackerSettings& ts = mainSettings_.tracker;
	if (ts.type == TrackerType::Physical) {
		result = QStringLiteral("The VR setup uses a physical tracker as its reference, so it has no telemetry calibration "
		                        "(centre of rotation, gains, latency) to import. Use \"Set up by eye\".");
		if (setupImportResult_) {
			setupImportResult_->setStyleSheet(colorCss(kWarn));
			setupImportResult_->setText(result);
		}
		return;
	}
	Profile& p = prof();
	switch (ts.type) {
	case TrackerType::Yaw: p.source.type = SourceType::Yaw; break;
	case TrackerType::Srs: p.source.type = SourceType::Srs; break;
	case TrackerType::RotoVr: p.source.type = SourceType::RotoVr; break;
	default: p.source.type = SourceType::FlyPt; break;
	}
	p.source.gain = ts.gain;
	p.source.latency = ts.latency;
	p.source.constantPitch = ts.constantPitch;
	setLeverArm(p.geometry, leverArmFromTracker(ts), true);
	reload();
	changed();
	result = QStringLiteral("Imported from the VR calibration: source %1, latency %2 ms, gains %3 / %4 / %5 / %6 / %7 / %8 "
	                        "(sway, surge, heave, yaw, roll, pitch).\n%9\n%10")
	             .arg(QString::fromLatin1(trackerTypeLabel(ts.type)))
	             .arg(ts.latency * 1000, 0, 'f', 0)
	             .arg(ts.gain[0], 0, 'f', 2)
	             .arg(ts.gain[1], 0, 'f', 2)
	             .arg(ts.gain[2], 0, 'f', 2)
	             .arg(ts.gain[3], 0, 'f', 2)
	             .arg(ts.gain[4], 0, 'f', 2)
	             .arg(ts.gain[5], 0, 'f', 2)
	             .arg(leverWords(), leverImplication());
	if (ts.offsetForward == 0 && ts.offsetDown == 0 && ts.offsetRight == 0)
		result += QStringLiteral("\nNote: all centre-of-rotation offsets in the VR setup are zero - has the wizard been run?");
	if (setupImportResult_) {
		setupImportResult_->setStyleSheet(colorCss(kOk));
		setupImportResult_->setText(result);
	}
}

void MainWindow::refreshProfileList() {
	if (!profileCombo_) return;
	const bool was = loading_;
	loading_ = true;
	profileCombo_->clear();
	for (const Profile& p : settings_.profiles) profileCombo_->addItem(QString::fromStdString(p.name));
	profileCombo_->setCurrentText(QString::fromStdString(settings_.activeProfile));
	loading_ = was;
}

void MainWindow::selectProfile(const QString& name, bool manual) {
	if (!settings_.find(name.toStdString())) return;
	if (manual) switcher_.noteManualSelection(name.toStdString());
	settings_.activeProfile = name.toStdString();
	engine_->setProfile(prof());
	engine_->clearCentre();
	reload();
	scheduleSave();
}

void MainWindow::newProfile(bool duplicate) {
	bool ok = false;
	QString name = QInputDialog::getText(this, QStringLiteral("New profile"), QStringLiteral("Profile name:"), QLineEdit::Normal,
	                                     duplicate ? QString::fromStdString(prof().name) + QStringLiteral(" copy") : QString(), &ok);
	name = name.trimmed().remove(QLatin1Char('[')).remove(QLatin1Char(']'));
	if (!ok || name.isEmpty()) return;
	if (settings_.find(name.toStdString())) {
		QMessageBox::information(this, windowTitle(), QStringLiteral("A profile with that name already exists."));
		return;
	}
	Profile p = duplicate ? prof() : Profile{};
	p.name = name.toStdString();
	if (!duplicate) p.notes.clear();
	settings_.profiles.push_back(p);
	refreshProfileList();
	selectProfile(name);
	refreshProfileList();
}

void MainWindow::renameProfile() {
	bool ok = false;
	const std::string oldName = prof().name;
	QString name = QInputDialog::getText(this, QStringLiteral("Rename profile"), QStringLiteral("Profile name:"),
	                                     QLineEdit::Normal, QString::fromStdString(prof().name), &ok);
	name = name.trimmed().remove(QLatin1Char('[')).remove(QLatin1Char(']'));
	if (!ok || name.isEmpty() || settings_.find(name.toStdString())) return;
	// The dialog ran its own event loop: a game starting meanwhile may have switched the profile.
	Profile* const target = settings_.find(oldName);
	if (!target) return;
	const bool wasActive = settings_.activeProfile == oldName;
	switcher_.renamed(oldName, name.toStdString());
	target->name = name.toStdString();
	if (wasActive) settings_.activeProfile = name.toStdString();
	refreshProfileList();
	scheduleSave();
}

void MainWindow::deleteProfile() {
	if (settings_.profiles.size() <= 1) return;
	const std::string name = settings_.activeProfile; // before the dialog: a game may switch profiles while it is open
	if (QMessageBox::question(this, windowTitle(),
	                          QStringLiteral("Delete the profile \"%1\"?").arg(QString::fromStdString(prof().name))) !=
	    QMessageBox::Yes)
		return;
	if (settings_.profiles.size() <= 1 || !settings_.find(name)) return;
	const bool wasActive = settings_.activeProfile == name;
	std::erase_if(settings_.profiles, [&](const Profile& p) { return p.name == name; });
	if (wasActive) settings_.activeProfile = settings_.profiles.front().name;
	refreshProfileList();
	selectProfile(QString::fromStdString(settings_.activeProfile));
}

void MainWindow::scheduleSave() {
	if (options_.sandbox || !saveTimer_) return;
	saveTimer_->start();
}

void MainWindow::saveNow() {
	if (options_.sandbox || saveBlocked_) return;
	std::string err;
	// While a game profile is selected automatically, the file keeps the profile to return to, so the
	// next start does not begin on a game's profile.
	AppSettings toSave = settings_;
	if (switcher_.automatic() && toSave.find(switcher_.returnTo())) toSave.activeProfile = switcher_.returnTo();
	// Kept until a save works: the live status line would replace it within a moment.
	saveError_ = saveScreenSettings(toSave, screenConfigPath(), &err)
	                 ? QString() : QStringLiteral("Could not save settings: ") + QString::fromStdString(err);
}

// ---------- per-game profiles ----------

void MainWindow::pollGames() {
	if (options_.sandbox || !engine_) return;
	runningExes_ = runningExecutables();
	const int trackirId = engine_->snapshot().gameId;
	if (settings_.autoSwitch) {
		const AutoSwitcher::Decision d = switcher_.update(settings_.profiles, settings_.activeProfile, runningExes_, trackirId);
		if (d.change && settings_.find(d.profile)) {
			selectProfile(QString::fromStdString(d.profile), false);
			refreshProfileList();
			switchStatus_ = QStringLiteral("Switched to \"%1\" (%2).")
			                    .arg(QString::fromStdString(d.profile), QString::fromStdString(d.reason));
		}
	}
	suggestedPreset_ = nullptr;
	if (const GamePreset* preset = findPreset(runningExes_, trackirId)) {
		const bool covered = std::any_of(settings_.profiles.begin(), settings_.profiles.end(), [&](const Profile& p) {
			return profileMatches(p, runningExes_, trackirId);
		});
		if (!covered) suggestedPreset_ = preset;
	}
}

void MainWindow::createGameProfile() {
	const GamePreset* preset = suggestedPreset_;
	if (!preset) return;
	// Derive from the profile the user chose (not from another game's profile).
	const std::string baseName = switcher_.automatic() ? switcher_.returnTo() : settings_.activeProfile;
	const Profile* base = settings_.find(baseName);
	if (!base) base = &prof();
	std::string name = preset->name;
	for (int n = 2; settings_.find(name); ++n) name = std::string(preset->name) + " " + std::to_string(n);
	settings_.profiles.push_back(profileFromPreset(*base, *preset, name));
	refreshProfileList();
	scheduleSave();
	pollGames(); // switches to it right away when automatic switching is on
	if (!settings_.autoSwitch) {
		selectProfile(QString::fromStdString(name));
		refreshProfileList();
	}
}

void MainWindow::refreshLive() {
	if (!engine_) return;
	const EngineSnapshot s = engine_->snapshot();
	++liveCounter_;
	// Hidden in the tray or minimised: nobody sees the pages, so leave them alone (30 times a second otherwise).
	const bool unseen = !options_.sandbox && (isHidden() || isMinimized());
	engine_->setIdle(unseen && !s.outputsRunning && !s.testActive);
	if (!unseen)
		for (const auto& f : live_) f(s);

	// sidebar summary
	int errors = 0, active = 0;
	for (const OutputStatus* o : {&s.freetrack, &s.trackir, &s.vjoy, &s.udp}) {
		if (o->state == OutputState::Error) ++errors;
		if (o->state == OutputState::Active) ++active;
	}
	QString text;
	Light::State light = Light::Off;
	if (!s.outputsRunning) {
		text = QStringLiteral("Stopped");
	} else if (!s.enabled) {
		text = QStringLiteral("Paused (neutral pose)");
		light = Light::Warn;
	} else if (errors > 0 || active == 0) {
		text = active == 0 ? QStringLiteral("Running - no output active") : QStringLiteral("Running - %1 output error(s)").arg(errors);
		light = active == 0 ? Light::Bad : Light::Warn;
	} else if (!s.telemetryConnected && !s.testActive) {
		text = QStringLiteral("Running - waiting for telemetry");
		light = Light::Warn;
	} else {
		text = QStringLiteral("Running");
		light = Light::Ok;
	}
	if (!saveError_.isEmpty()) {
		text = saveError_;
		light = Light::Bad;
	}
	if (sidebarStatus_->text() != text) sidebarStatus_->setText(text);
	sidebarLight_->setState(light);
	if (startButton_) {
		const bool running = s.outputsRunning;
		if (startButton_->property("running").toBool() != running || startButton_->text().isEmpty()) {
			startButton_->setProperty("running", running);
			startButton_->setProperty("primary", !running);
			startButton_->setProperty("danger", running);
			startButton_->setText(running ? QStringLiteral("Stop") : QStringLiteral("Start"));
			startButton_->style()->unpolish(startButton_);
			startButton_->style()->polish(startButton_);
		}
	}
	if (liveCounter_ % 30 == 0 && stack_->currentIndex() == 5) refreshRegistration();
}

// ---------- client DLL registration ----------

void MainWindow::registerClients() {
	if (options_.sandbox) return;
	const std::string dir = ClientRegistration::directoryString(appDir());
	const RegistryState cur = registration_.query();
	if (!settings_.regSaved) {
		// Remember what was there - unless it already is us (then "previous" stays "nothing").
		const bool ftOurs = cur.ftPresent && ClientRegistration::samePath(cur.ft, dir);
		const bool npOurs = cur.npPresent && ClientRegistration::samePath(cur.np, dir);
		settings_.regPrevFtPresent = cur.ftPresent && !ftOurs;
		settings_.regPrevFt = settings_.regPrevFtPresent ? cur.ft : std::string();
		settings_.regPrevNpPresent = cur.npPresent && !npOurs;
		settings_.regPrevNp = settings_.regPrevNpPresent ? cur.np : std::string();
		settings_.regSaved = true;
	}
	std::string err;
	if (!registration_.apply(dir, settings_.registerFreetrack, settings_.registerNpclient, &err) && registrationStatus_)
		registrationStatus_->setText(QStringLiteral("Registration failed: ") + QString::fromStdString(err));
	saveNow();
	refreshRegistration();
}

void MainWindow::unregisterClients() {
	if (options_.sandbox) return;
	const std::string dir = ClientRegistration::directoryString(appDir());
	const RegistryState cur = registration_.query();
	RegistryState prev;
	if (settings_.regSaved) {
		prev.ftPresent = settings_.regPrevFtPresent;
		prev.ft = settings_.regPrevFt;
		prev.npPresent = settings_.regPrevNpPresent;
		prev.np = settings_.regPrevNp;
	}
	// Only touch values that still point at us: somebody else may have registered meanwhile.
	const bool ftOurs = cur.ftPresent && ClientRegistration::samePath(cur.ft, dir);
	const bool npOurs = cur.npPresent && ClientRegistration::samePath(cur.np, dir);
	std::string err;
	registration_.restore(prev, ftOurs, npOurs, &err);
	settings_.regSaved = false;
	settings_.regPrevFtPresent = settings_.regPrevNpPresent = false;
	settings_.regPrevFt.clear();
	settings_.regPrevNp.clear();
	saveNow();
	refreshRegistration();
}

void MainWindow::refreshRegistration() {
	if (!registrationStatus_) return;
	const std::string dir = ClientRegistration::directoryString(appDir());
	const RegistryState cur = registration_.query(); // read-only
	const auto line = [&](const QString& api, bool present, const std::string& path) {
		if (!present || path.empty())
			return QStringLiteral("<b>%1</b>: <span style='color:#9aa6b5'>not registered - games will not find a tracker</span>").arg(api);
		if (ClientRegistration::samePath(path, dir))
			return QStringLiteral("<b>%1</b>: <span style='color:#5fd38a'>registered to this program</span>").arg(api);
		return QStringLiteral("<b>%1</b>: <span style='color:#f2b84b'>another tracker is registered</span> (%2) - games will "
		                      "talk to that one, not to this program")
			.arg(api, QString::fromStdString(path).toHtmlEscaped());
	};
	std::error_code ec;
	const std::filesystem::path d = appDir();
	QStringList dlls;
	for (const char* name : {"freetrackclient64.dll", "freetrackclient.dll", "NPClient64.dll", "NPClient.dll", "TrackIR.exe"})
		dlls << QStringLiteral("<span style='color:%1'>%2</span>")
					.arg(std::filesystem::exists(d / name, ec) ? QStringLiteral("#5fd38a") : QStringLiteral("#f2665e"),
		                 QString::fromLatin1(name));
	QString text = line(QStringLiteral("FreeTrack 2.0"), cur.ftPresent, cur.ft) + QStringLiteral("<br>") +
	               line(QStringLiteral("TrackIR-compatible (NPClient)"), cur.npPresent, cur.np) +
	               QStringLiteral("<br><span style='color:#9aa6b5'>Client files in %1: </span>%2")
	                   .arg(QString::fromStdString(dir).toHtmlEscaped(), dlls.join(QStringLiteral(", ")));
	if (options_.sandbox) text += QStringLiteral("<br><span style='color:#9aa6b5'>(review mode: the registry is only read)</span>");
	registrationStatus_->setText(text);
}

// ---------- hotkeys ----------

void MainWindow::applyHotkeys() {
	if (options_.sandbox) return;
	const HWND hwnd = reinterpret_cast<HWND>(winId());
	UnregisterHotKey(hwnd, kHotkeyCentre);
	UnregisterHotKey(hwnd, kHotkeyToggle);
	UnregisterHotKey(hwnd, kHotkeyGainUp);
	UnregisterHotKey(hwnd, kHotkeyGainDown);
	QStringList problems;
	const auto bind = [&](int id, const std::string& text, const QString& what) {
		UINT mods = 0, vk = 0;
		bool bound = false;
		if (!parseHotkey(QString::fromStdString(text), mods, vk, bound)) {
			problems << QStringLiteral("%1: \"%2\" is not a key combination").arg(what, QString::fromStdString(text));
			return;
		}
		if (bound && !RegisterHotKey(hwnd, id, mods | MOD_NOREPEAT, vk))
			problems << QStringLiteral("%1: %2 is already used by another program").arg(what, QString::fromStdString(text));
	};
	bind(kHotkeyCentre, settings_.hotkeyCentre, QStringLiteral("Centre"));
	bind(kHotkeyToggle, settings_.hotkeyToggle, QStringLiteral("Enable/disable"));
	bind(kHotkeyGainUp, settings_.hotkeyGainUp, QStringLiteral("Master gain +"));
	bind(kHotkeyGainDown, settings_.hotkeyGainDown, QStringLiteral("Master gain -"));
	if (hotkeyStatus_) {
		hotkeyStatus_->setStyleSheet(colorCss(problems.isEmpty() ? kOk : kWarn));
		hotkeyStatus_->setText(problems.isEmpty() ? QStringLiteral("Hotkeys active.") : problems.join(QStringLiteral("\n")));
	}
}

void MainWindow::startTestSignal(const TestSignal& signal) { engine_->startTest(signal); }

// ---------------------------------------------------------------- game list (per-game keys)

std::filesystem::path MainWindow::userGameListPath() {
	const std::filesystem::path dir = configDirectory();
	return dir.empty() ? dir : dir / L"trackir-game-list.csv";
}

// No per-game keys are shipped with this program. On the user's request, and after saying what it is and where it
// comes from, the list the opentrack project publishes is downloaded into the user's own settings folder.
void MainWindow::fetchGameList() {
	static const wchar_t kUrl[] = L"https://raw.githubusercontent.com/opentrack/opentrack/master/settings/facetracknoir%20supported%20games.csv";
	QMessageBox ask(this);
	ask.setWindowTitle(QStringLiteral("Game list"));
	ask.setIcon(QMessageBox::Question);
	ask.setText(QStringLiteral("Download the game list from the opentrack project?"));
	ask.setInformativeText(QStringLiteral(
		"Some games expect head-tracking data to be scrambled with a key of their own. This program ships no such keys.\n\n"
		"The opentrack project publishes a list of them. If you continue, that file is downloaded from opentrack's "
		"repository on GitHub\n(github.com/opentrack/opentrack, settings/facetracknoir supported games.csv)\n"
		"into your settings folder and used from then on. It is their file, under their terms; you can remove it here "
		"at any time.\n\nMost games do not need it."));
	QPushButton* yes = ask.addButton(QStringLiteral("Download"), QMessageBox::AcceptRole);
	ask.addButton(QMessageBox::Cancel);
	ask.exec();
	if (ask.clickedButton() != yes) return;

	const std::filesystem::path target = userGameListPath();
	if (target.empty()) return;
	std::filesystem::path partial = target;
	partial += L".download";
	QApplication::setOverrideCursor(Qt::WaitCursor);
	const HRESULT hr = URLDownloadToFileW(nullptr, kUrl, partial.c_str(), 0, nullptr);
	QApplication::restoreOverrideCursor();
	GameTable check;
	std::error_code ec;
	if (FAILED(hr) || !check.load(partial) || check.size() < 100) {
		std::filesystem::remove(partial, ec);
		QMessageBox::warning(this, QStringLiteral("Game list"),
		                     QStringLiteral("The game list could not be downloaded (or is not what was expected). Nothing was changed.\n\n"
		                                    "You can also copy the file yourself to\n%1").arg(QString::fromStdWString(target.wstring())));
		return;
	}
	std::filesystem::remove(target, ec);
	std::filesystem::rename(partial, target, ec);
	if (ec) {
		QMessageBox::warning(this, QStringLiteral("Game list"), QStringLiteral("The downloaded file could not be stored."));
		return;
	}
	if (engine_ && engine_->outputsRunning()) { // read it now
		engine_->stopOutputs();
		engine_->startOutputs();
	}
	QMessageBox::information(this, QStringLiteral("Game list"), QStringLiteral("Game list downloaded from opentrack (%1 games).").arg(check.size()));
}

void MainWindow::removeGameList() {
	std::error_code ec;
	std::filesystem::remove(userGameListPath(), ec);
	if (engine_ && engine_->outputsRunning()) {
		engine_->stopOutputs();
		engine_->startOutputs();
	}
}
} // namespace ovrmc::screen::ui
