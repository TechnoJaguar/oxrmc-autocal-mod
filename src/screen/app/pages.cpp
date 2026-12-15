// The pages of ovrmc-screen (members of MainWindow).
#include <QCheckBox>
#include <QComboBox>
#include <QAbstractItemView>
#include <QCompleter>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <filesystem>
#include <cmath>
#include <memory>
#include <utility>

#include "../../runtime/runtime.h"
#include "../model.h"
#include "../screen_presets.h"
#include "main_window.h"
#include "style.h"
#include "widgets.h"

namespace ovrmc::screen::ui {

namespace {

// The screen list of the "Your screen" box: a "Monitors" and a "TVs" heading over their models.
// While typing, a model shows when every typed word is in its name, and a heading while its
// group still has one. Roles: model index (-1 the empty row, -2 a heading) and group (0, 1).
constexpr int kModelRole = Qt::UserRole, kGroupRole = Qt::UserRole + 1;
class ScreenFilter : public QSortFilterProxyModel {
public:
	using QSortFilterProxyModel::QSortFilterProxyModel;
	void setQuery(const QString& text) {
		words_ = text.toLower().split(QLatin1Char(' '), Qt::SkipEmptyParts);
		invalidateFilter();
	}

protected:
	bool filterAcceptsRow(int row, const QModelIndex& parent) const override {
		const QAbstractItemModel* m = sourceModel();
		const int mi = m->index(row, 0, parent).data(kModelRole).toInt();
		if (mi >= 0) return matches(m->index(row, 0, parent));
		if (mi == -1) return false;
		const int group = m->index(row, 0, parent).data(kGroupRole).toInt();
		for (int r = row + 1; r < m->rowCount(parent); ++r) {
			const QModelIndex i = m->index(r, 0, parent);
			if (i.data(kGroupRole).toInt() != group) break;
			if (matches(i)) return true;
		}
		return false;
	}

private:
	bool matches(const QModelIndex& i) const {
		const QString name = i.data(Qt::DisplayRole).toString().toLower();
		for (const QString& w : words_)
			if (!name.contains(w)) return false;
		return true;
	}
	QStringList words_;
};

const char* const kDofNames[6] = {"Sway", "Surge", "Heave", "Yaw", "Roll", "Pitch"};
const char* const kDofUnits[6] = {"mm", "mm", "mm", "°", "°", "°"};
const char* const kAxisLong[6] = {"TX (left / right)", "TY (up / down)", "TZ (forward / back)", "Yaw", "Pitch", "Roll"};

QString unitOf(int axis) { return axis < 3 ? QStringLiteral("cm") : QStringLiteral("°"); }

Light::State lightOf(const OutputStatus& s) {
	switch (s.state) {
	case OutputState::Active: return Light::Ok;
	case OutputState::Error: return Light::Bad;
	default: return Light::Off;
	}
}

// For the 30 Hz live updates: setting a style sheet re-polishes the widget even when it is the same one.
void setCss(QWidget* w, const QString& css) {
	if (w->styleSheet() != css) w->setStyleSheet(css);
}

QPushButton* button(const QString& text, bool primary = false) {
	auto* b = new QPushButton(text);
	if (primary) b->setProperty("primary", true);
	b->setCursor(Qt::PointingHandCursor);
	return b;
}

} // namespace

// =================================================================== Home

// The whole setup as four big steps, each showing where it stands and leading to its page. It can be hidden
// once everything works, and brought back from the Home page.
QWidget* MainWindow::buildGuide() {
	auto* wrap = new QWidget();
	wrap->setObjectName(QStringLiteral("plain"));
	auto* outer = new QVBoxLayout(wrap);
	outer->setContentsMargins(0, 0, 0, 0);
	outer->setSpacing(8);

	auto* guide = new QWidget(wrap);
	guide->setObjectName(QStringLiteral("plain"));
	auto* gv = new QVBoxLayout(guide);
	gv->setContentsMargins(0, 0, 0, 0);
	gv->setSpacing(8);
	auto* head = new QHBoxLayout();
	auto* title = new QLabel(QStringLiteral("Quick start"));
	title->setObjectName(QStringLiteral("h2"));
	head->addWidget(title);
	head->addWidget(mutedLabel(QStringLiteral("Four steps, left to right. Each one opens its page.")), 1);
	auto* hide = new QPushButton(QStringLiteral("Hide"));
	hide->setObjectName(QStringLiteral("link"));
	hide->setCursor(Qt::PointingHandCursor);
	hide->setToolTip(QStringLiteral("Hide the quick start once everything works. It can be shown again from here."));
	head->addWidget(hide);
	gv->addLayout(head);

	auto* row = new QHBoxLayout();
	row->setSpacing(12);
	struct Step {
		const char* title;
		int page; // -1: start / stop
	};
	const Step steps[4] = {{"Pick your screen", 4}, {"Connect the game", 5}, {"Match your rig", 1}, {"Start", -1}};
	std::vector<QLabel*> states;
	for (int i = 0; i < 4; ++i) {
		auto* tile = new QPushButton();
		tile->setObjectName(QStringLiteral("tile"));
		tile->setCursor(Qt::PointingHandCursor);
		tile->setMinimumHeight(104);
		tile->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
		tile->setAccessibleName(QStringLiteral("Step %1: %2").arg(i + 1).arg(QString::fromLatin1(steps[i].title)));
		auto* tv = new QVBoxLayout(tile);
		tv->setContentsMargins(16, 12, 16, 12);
		tv->setSpacing(3);
		auto* num = new QLabel(QStringLiteral("STEP %1").arg(i + 1));
		num->setObjectName(QStringLiteral("tilenum"));
		auto* name = new QLabel(QString::fromLatin1(steps[i].title));
		name->setObjectName(QStringLiteral("tiletitle"));
		auto* state = mutedLabel(QString());
		state->setWordWrap(true);
		for (QLabel* l : {num, name, state}) {
			l->setAttribute(Qt::WA_TransparentForMouseEvents); // the tile itself takes the click
			tv->addWidget(l);
		}
		tv->addStretch(1);
		states.push_back(state);
		row->addWidget(tile, 1);
		const int page = steps[i].page;
		connect(tile, &QPushButton::clicked, this, [this, page] {
			if (page >= 0) showPage(page);
			else setOutputsRunning(!engine_->outputsRunning());
		});
	}
	gv->addLayout(row);
	outer->addWidget(guide);

	auto* show = new QPushButton(QStringLiteral("Show quick start"));
	show->setObjectName(QStringLiteral("link"));
	show->setCursor(Qt::PointingHandCursor);
	outer->addWidget(show, 0, Qt::AlignLeft);

	const auto apply = [this, guide, show] {
		guide->setVisible(settings_.showGuide);
		show->setVisible(!settings_.showGuide);
	};
	apply();
	connect(hide, &QPushButton::clicked, this, [this, apply] {
		settings_.showGuide = false;
		apply();
		scheduleSave();
	});
	connect(show, &QPushButton::clicked, this, [this, apply, guide] {
		settings_.showGuide = true;
		apply();
		fadeIn(guide);
		scheduleSave();
	});

	const auto mark = [](QLabel* l, bool done, const QString& text) {
		const QString html = QStringLiteral("<span style='color:%1'>%2</span> %3")
		                         .arg(done ? kOk.name() : kWarn.name(), done ? QStringLiteral("\u2713") : QStringLiteral("\u25CB"),
		                              text.toHtmlEscaped());
		if (l->text() != html) l->setText(html);
	};
	live_.push_back([this, states, mark](const EngineSnapshot& s) {
		if (!settings_.showGuide) return;
		const GeometrySettings& g = prof().geometry;
		if (g.screenWidth > 0 && g.eyeDistance > 0) {
			const char* kind = g.layout == ScreenLayout::Triple ? "triple" : (g.layout == ScreenLayout::Curved ? "curved" : "single");
			mark(states[0], true, QStringLiteral("%1 cm wide, %2, %3 cm away").arg(g.screenWidth, 0, 'f', 0).arg(QLatin1String(kind)).arg(g.eyeDistance, 0, 'f', 0));
		} else {
			mark(states[0], false, QStringLiteral("Choose your monitor or TV, or type its size."));
		}
		const OutputSettings& o = prof().outputs;
		QStringList on;
		if (o.freetrack) on << QStringLiteral("FreeTrack");
		if (o.trackir) on << QStringLiteral("TrackIR-compatible");
		if (o.vjoy) on << QStringLiteral("vJoy");
		if (o.udp) on << QStringLiteral("UDP");
		mark(states[1], !on.isEmpty(), on.isEmpty() ? QStringLiteral("Choose how the game receives head tracking.") : on.join(QStringLiteral(", ")));
		const bool lever = g.eyeForward != 0 || g.eyeUp != 0 || g.eyeRight != 0 || g.trimForward != 0 || g.trimUp != 0 || g.trimRight != 0;
		mark(states[2], lever, lever ? (g.fromVr ? QStringLiteral("Pivot taken from your VR calibration.") : QStringLiteral("Pivot position set."))
		                             : QStringLiteral("Import your VR calibration, or tune it by eye."));
		mark(states[3], s.outputsRunning, s.outputsRunning ? QStringLiteral("Running. Press to stop.") : QStringLiteral("Press here, then start the game."));
	});
	return wrap;
}

QWidget* MainWindow::buildHome() {
	QVBoxLayout* body = nullptr;
	QWidget* page = makePage(QStringLiteral("Home"), QStringLiteral("Keep the virtual cockpit locked to your rig"),
	                         QStringLiteral("Reads your motion software's rig telemetry and counter-moves the in-game camera "
	                                        "through head tracking, so the picture on your fixed screens moves with the cockpit."),
	                         &body);

	body->addWidget(buildGuide());

	// profile row
	auto* profileRow = new QHBoxLayout();
	profileRow->setSpacing(8);
	profileRow->addWidget(new QLabel(QStringLiteral("Profile")));
	profileCombo_ = new QComboBox();
	profileCombo_->setMinimumWidth(260);
	profileRow->addWidget(profileCombo_);
	auto* bNew = button(QStringLiteral("New"));
	auto* bDup = button(QStringLiteral("Duplicate"));
	auto* bRen = button(QStringLiteral("Rename"));
	auto* bDel = button(QStringLiteral("Delete"));
	for (QPushButton* b : {bNew, bDup, bRen, bDel}) profileRow->addWidget(b);
	profileRow->addStretch(1);
	body->addLayout(profileRow);
	refreshProfileList();
	connect(profileCombo_, &QComboBox::currentTextChanged, this, [this](const QString& name) {
		if (!loading_ && !name.isEmpty()) selectProfile(name);
	});
	connect(bNew, &QPushButton::clicked, this, [this] { newProfile(false); });
	connect(bDup, &QPushButton::clicked, this, [this] { newProfile(true); });
	connect(bRen, &QPushButton::clicked, this, [this] { renameProfile(); });
	connect(bDel, &QPushButton::clicked, this, [this] { deleteProfile(); });

	// per-game profiles
	auto* gameRow = new QHBoxLayout();
	gameRow->setSpacing(10);
	auto* autoSwitch = new QCheckBox(QStringLiteral("Switch profiles automatically for games"));
	autoSwitch->setToolTip(QStringLiteral("While a game listed in a profile runs, that profile is used; when the game "
	                                      "closes, the profile you chose before comes back."));
	autoSwitch->setChecked(settings_.autoSwitch);
	gameRow->addWidget(autoSwitch);
	auto* gameStatus = mutedLabel(QString());
	gameStatus->setWordWrap(true);
	gameRow->addWidget(gameStatus, 1);
	auto* bCreateGame = button(QString(), true);
	bCreateGame->setVisible(false);
	gameRow->addWidget(bCreateGame);
	body->addLayout(gameRow);
	connect(autoSwitch, &QCheckBox::toggled, this, [this](bool on) {
		settings_.autoSwitch = on;
		scheduleSave();
		if (on) pollGames();
	});
	connect(bCreateGame, &QPushButton::clicked, this, [this] { createGameProfile(); });
	live_.push_back([this, gameStatus, bCreateGame](const EngineSnapshot&) {
		QString text;
		if (!settings_.autoSwitch) {
			text = QStringLiteral("Off: the selected profile is used for every game.");
		} else if (!switcher_.matched().empty()) {
			const QString game = QString::fromStdString(switcher_.matched());
			if (switcher_.automatic())
				text = QStringLiteral("Game profile \"%1\" selected automatically; \"%2\" comes back when the game closes.")
				           .arg(game, QString::fromStdString(switcher_.returnTo()));
			else if (settings_.activeProfile == switcher_.matched())
				text = QStringLiteral("Game profile \"%1\" in use.").arg(game);
			else
				text = QStringLiteral("Game profile \"%1\" matches, but you chose \"%2\" by hand; it stays until the game closes.")
				           .arg(game, QString::fromStdString(settings_.activeProfile));
		} else {
			text = QStringLiteral("Waiting for a game listed in a profile.");
		}
		if (gameStatus->text() != text) gameStatus->setText(text);
		const bool suggest = suggestedPreset_ != nullptr;
		if (suggest) {
			const QString label = QStringLiteral("Create \"%1\" profile").arg(QString::fromLatin1(suggestedPreset_->name));
			if (bCreateGame->text() != label) {
				bCreateGame->setText(label);
				std::string inv;
				for (int i = 0; i < 6; ++i)
					if (suggestedPreset_->invert & axisBit(i)) inv += (inv.empty() ? "" : ", ") + std::string(axisName(i));
				bCreateGame->setToolTip(QStringLiteral("%1 is running. Copies your profile and inverts %2 for this game.")
				                            .arg(QString::fromLatin1(suggestedPreset_->name),
				                                 inv.empty() ? QStringLiteral("no axis") : QString::fromStdString(inv)));
			}
		}
		if (bCreateGame->isVisible() != suggest) bCreateGame->setVisible(suggest);
	});

	// start row
	QVBoxLayout* runBody = nullptr;
	QFrame* runCard = makeCard(QString(), &runBody);
	auto* runRow = new QHBoxLayout();
	runRow->setSpacing(14);
	startButton_ = new QPushButton();
	startButton_->setObjectName(QStringLiteral("start"));
	startButton_->setCursor(Qt::PointingHandCursor);
	connect(startButton_, &QPushButton::clicked, this, [this] { setOutputsRunning(!engine_->outputsRunning()); });
	runRow->addWidget(startButton_);
	auto* runText = new QVBoxLayout();
	auto* runState = new QLabel();
	runState->setObjectName(QStringLiteral("h2"));
	auto* runDetail = mutedLabel(QString());
	runText->addWidget(runState);
	runText->addWidget(runDetail);
	runRow->addLayout(runText, 1);
	auto* bCentre = button(QStringLiteral("Centre"));
	bCentre->setToolTip(QStringLiteral("Take the current pose as neutral (use it with the rig parked)."));
	auto* bPause = button(QStringLiteral("Pause"));
	bPause->setCheckable(true);
	bPause->setToolTip(QStringLiteral("Send the neutral pose while keeping the outputs open."));
	runRow->addWidget(bCentre);
	runRow->addWidget(bPause);
	runBody->addLayout(runRow);
	body->addWidget(runCard);

	// master gain
	QVBoxLayout* gainBody = nullptr;
	QFrame* gainCard = makeCard(QString(), &gainBody);
	auto* gainRow = new QHBoxLayout();
	gainRow->setSpacing(12);
	auto* gainLabel = new QLabel(QStringLiteral("Master gain"));
	gainLabel->setObjectName(QStringLiteral("h2"));
	gainRow->addWidget(gainLabel);
	auto* gainSlider = new QSlider(Qt::Horizontal);
	gainSlider->setRange(0, static_cast<int>(kMasterGainMax * 100));
	gainSlider->setSingleStep(1);
	gainSlider->setPageStep(static_cast<int>(kMasterGainStep * 100));
	gainSlider->setToolTip(QStringLiteral("Scales the whole compensation, every axis and the mixing. 100 % = physically correct."));
	gainRow->addWidget(gainSlider, 1);
	auto* gainSpin = new QSpinBox();
	gainSpin->setRange(0, static_cast<int>(kMasterGainMax * 100));
	gainSpin->setSuffix(QStringLiteral(" %"));
	gainSpin->setFixedWidth(110);
	gainRow->addWidget(gainSpin);
	auto* gainReset = button(QStringLiteral("100 %"));
	gainReset->setToolTip(QStringLiteral("Physically correct"));
	gainRow->addWidget(gainReset);
	gainBody->addLayout(gainRow);
	auto* gainHint = mutedLabel(QString());
	gainBody->addWidget(gainHint);
	body->addWidget(gainCard);
	const auto setGain = [this](int percent) {
		if (loading_) return;
		const double g = std::clamp(percent / 100.0, 0.0, kMasterGainMax);
		if (prof().masterGain == g) return;
		prof().masterGain = g;
		reload();
		changed();
	};
	connect(gainSlider, &QSlider::valueChanged, this, setGain);
	connect(gainSpin, qOverload<int>(&QSpinBox::valueChanged), this, setGain);
	connect(gainReset, &QPushButton::clicked, this, [setGain] { setGain(100); });
	loaders_.push_back([this, gainSlider, gainSpin, gainHint] {
		const int percent = static_cast<int>(std::lround(prof().masterGain * 100.0));
		gainSlider->setValue(percent);
		gainSpin->setValue(percent);
		gainHint->setText(QStringLiteral("Scales all compensation for this profile: 100 % = physically correct, 0 % = none. "
		                                 "Hotkeys %1 / %2 change it in %3 % steps while you drive.")
		                      .arg(QString::fromStdString(settings_.hotkeyGainUp), QString::fromStdString(settings_.hotkeyGainDown))
		                      .arg(static_cast<int>(kMasterGainStep * 100)));
	});
	connect(bCentre, &QPushButton::clicked, this, [this] { engine_->centre(); });
	connect(bPause, &QPushButton::toggled, this, [this](bool on) { engine_->setEnabled(!on); });
	live_.push_back([this, runState, runDetail, bPause](const EngineSnapshot& s) {
		if (bPause->isChecked() == s.enabled) {
			bPause->blockSignals(true);
			bPause->setChecked(!s.enabled);
			bPause->blockSignals(false);
		}
		if (!s.outputsRunning) {
			runState->setText(QStringLiteral("Outputs are stopped"));
			runDetail->setText(QStringLiteral("Press Start, then start the game. Telemetry and the model below are live either way."));
		} else {
			runState->setText(s.enabled ? QStringLiteral("Feeding the game") : QStringLiteral("Paused - sending the neutral pose"));
			QString d = s.gameId != 0 ? QStringLiteral("Game connected through the TrackIR-compatible interface: id %2 %1. ")
			                                .arg(QString::fromStdString(connectedGameName(runningExes_, s.gameId, s.gameName)))
			                                .arg(s.gameId)
			                          : QString();
			d += QStringLiteral("Updating at %1 Hz (profile: %2 Hz).")
			         .arg(s.tickRate, 0, 'f', 0)
			         .arg(prof().updateRate, 0, 'f', 0);
			if (s.testActive) d += QStringLiteral(" Test signal running.");
			runDetail->setText(d);
		}
	});

	auto* columns = new QHBoxLayout();
	columns->setSpacing(14);

	// source
	QVBoxLayout* srcBody = nullptr;
	QFrame* srcCard = makeCard(QStringLiteral("Rig telemetry"), &srcBody);
	auto* srcRow = new QHBoxLayout();
	auto* srcLight = new Light();
	auto* srcLabel = new QLabel();
	srcLabel->setWordWrap(true);
	srcRow->addWidget(srcLight);
	srcRow->addWidget(srcLabel, 1);
	srcBody->addLayout(srcRow);
	std::vector<BarWidget*> rigBars;
	for (int i = 0; i < 6; ++i) {
		auto* bar = new BarWidget(QString::fromLatin1(kDofNames[i]), QString::fromUtf8(kDofUnits[i]), i < 3 ? 100.0 : 15.0);
		srcBody->addWidget(bar);
		rigBars.push_back(bar);
	}
	srcBody->addStretch(1);
	live_.push_back([srcLight, srcLabel, rigBars](const EngineSnapshot& s) {
		if (s.sourceType == TrackerType::Physical) {
			srcLight->setState(Light::Off);
			srcLabel->setText(QStringLiteral("No telemetry mapping found. Start your motion software (SimHub, FlyPT Mover, SRS, ...)."));
		} else {
			srcLight->setState(s.telemetryConnected ? Light::Ok : Light::Warn);
			srcLabel->setText(QStringLiteral("%1 - %2")
			                      .arg(QString::fromLatin1(trackerTypeLabel(s.sourceType)),
			                           s.telemetryConnected ? QStringLiteral("live") : QStringLiteral("not publishing")));
		}
		for (size_t i = 0; i < 6; ++i) {
			rigBars[i]->setValue(s.dof[i]);
			rigBars[i]->setActive(s.telemetryConnected || s.testActive);
		}
	});
	columns->addWidget(srcCard, 1);

	// output values
	QVBoxLayout* outBody = nullptr;
	QFrame* outCard = makeCard(QStringLiteral("Head pose sent to the game"), &outBody);
	auto* outHint = mutedLabel(QStringLiteral("opentrack convention: TX/TY/TZ in cm, yaw/pitch/roll in degrees."));
	outBody->addWidget(outHint);
	std::vector<BarWidget*> outBars;
	for (int i = 0; i < 6; ++i) {
		auto* bar = new BarWidget(QString::fromLatin1(axisName(i)), unitOf(i), i < 3 ? 10.0 : 15.0);
		outBody->addWidget(bar);
		outBars.push_back(bar);
	}
	outBody->addStretch(1);
	live_.push_back([outBars](const EngineSnapshot& s) {
		for (size_t i = 0; i < 6; ++i) {
			outBars[i]->setValue(s.outputsRunning ? s.sent[i] : s.model.output[i]);
			outBars[i]->setActive(s.enabled);
		}
	});
	columns->addWidget(outCard, 1);

	// outputs
	QVBoxLayout* opBody = nullptr;
	QFrame* opCard = makeCard(QStringLiteral("Outputs"), &opBody);
	struct Row {
		Light* light;
		QLabel* text;
	};
	std::vector<Row> rows;
	const char* const names[4] = {"FreeTrack 2.0", "TrackIR-compatible", "vJoy", "UDP (opentrack)"};
	for (const char* n : names) {
		auto* h = new QHBoxLayout();
		auto* light = new Light();
		auto* text = new QLabel();
		text->setWordWrap(true);
		text->setTextFormat(Qt::RichText);
		h->addWidget(light, 0, Qt::AlignTop);
		h->addWidget(text, 1);
		opBody->addLayout(h);
		rows.push_back({light, text});
		text->setProperty("name", QString::fromLatin1(n));
	}
	opBody->addStretch(1);
	auto* toOutputs = button(QStringLiteral("Output settings"));
	opBody->addWidget(toOutputs, 0, Qt::AlignLeft);
	connect(toOutputs, &QPushButton::clicked, this, [this] { showPage(5); });
	live_.push_back([this, rows](const EngineSnapshot& s) {
		const OutputStatus* st[4] = {&s.freetrack, &s.trackir, &s.vjoy, &s.udp};
		const OutputSettings& o = prof().outputs;
		const bool wanted[4] = {o.freetrack, o.trackir, o.vjoy, o.udp};
		for (size_t i = 0; i < 4; ++i) {
			rows[i].light->setState(lightOf(*st[i]));
			const QString name = rows[i].text->property("name").toString();
			QString detail;
			if (st[i]->state == OutputState::Active) detail = QStringLiteral("active - ") + QString::fromStdString(st[i]->message);
			else if (st[i]->state == OutputState::Error) detail = QString::fromStdString(st[i]->message);
			else detail = wanted[i] ? (s.outputsRunning ? QStringLiteral("off") : QStringLiteral("selected, stopped"))
			                        : QStringLiteral("not selected in this profile");
			rows[i].text->setText(QStringLiteral("<b>%1</b><br><span style='color:%2'>%3</span>")
			                          .arg(name, st[i]->state == OutputState::Error ? kBad.name() : kMuted.name(),
			                               detail.toHtmlEscaped()));
		}
	});
	columns->addWidget(opCard, 1);
	body->addLayout(columns, 1);

	// notes
	QVBoxLayout* notesBody = nullptr;
	QFrame* notesCard = makeCard(QStringLiteral("Profile games and notes"), &notesBody);
	auto* gamesRow = new QHBoxLayout();
	gamesRow->setSpacing(8);
	gamesRow->addWidget(new QLabel(QStringLiteral("Use for games")));
	auto* exes = new QLineEdit();
	exes->setPlaceholderText(QStringLiteral("executables, e.g. acs.exe; AC2-Win64-Shipping.exe (empty: not a game profile)"));
	gamesRow->addWidget(exes, 3);
	gamesRow->addWidget(new QLabel(QStringLiteral("Game ids")));
	auto* ids = new QLineEdit();
	ids->setPlaceholderText(QStringLiteral("e.g. 1002"));
	ids->setToolTip(QStringLiteral("The id a game reports when it connects through the TrackIR-compatible interface (shown above while it runs)."));
	gamesRow->addWidget(ids, 1);
	auto* bAddConnected = button(QStringLiteral("Add connected game"));
	bAddConnected->setToolTip(QStringLiteral("Adds the id of the game connected right now."));
	gamesRow->addWidget(bAddConnected);
	notesBody->addLayout(gamesRow);
	loaders_.push_back([this, exes, ids] {
		exes->setText(QString::fromStdString(formatExeList(prof().gameExes)));
		ids->setText(QString::fromStdString(formatIdList(prof().gameIds)));
	});
	connect(exes, &QLineEdit::editingFinished, this, [this, exes] {
		if (loading_) return;
		prof().gameExes = parseExeList(exes->text().toStdString());
		exes->setText(QString::fromStdString(formatExeList(prof().gameExes)));
		scheduleSave();
		pollGames();
	});
	connect(ids, &QLineEdit::editingFinished, this, [this, ids] {
		if (loading_) return;
		prof().gameIds = parseIdList(ids->text().toStdString());
		ids->setText(QString::fromStdString(formatIdList(prof().gameIds)));
		scheduleSave();
		pollGames();
	});
	connect(bAddConnected, &QPushButton::clicked, this, [this, ids] {
		const int id = engine_->snapshot().gameId;
		if (id == 0) return;
		std::vector<int>& list = prof().gameIds;
		if (std::find(list.begin(), list.end(), id) == list.end()) list.push_back(id);
		ids->setText(QString::fromStdString(formatIdList(list)));
		scheduleSave();
		pollGames();
	});
	live_.push_back([bAddConnected](const EngineSnapshot& s) {
		if (bAddConnected->isEnabled() != (s.gameId != 0)) bAddConnected->setEnabled(s.gameId != 0);
	});
	auto* notes = new QPlainTextEdit();
	notes->setFixedHeight(64);
	notes->setPlaceholderText(QStringLiteral("Notes for this profile (game, in-game settings, what you tuned)."));
	notesBody->addWidget(notes);
	loaders_.push_back([this, notes] { notes->setPlainText(QString::fromStdString(prof().notes)); });
	connect(notes, &QPlainTextEdit::textChanged, this, [this, notes] {
		if (loading_) return;
		prof().notes = notes->toPlainText().toStdString();
		scheduleSave();
	});
	body->addWidget(notesCard);
	return page;
}

// =================================================================== Set up

QWidget* MainWindow::buildSetup() {
	QVBoxLayout* body = nullptr;
	QWidget* page = makePage(QStringLiteral("Set up"), QStringLiteral("Two ways to set up - pick one, or do A and fine-tune with B"),
	                         QString(), &body);
	auto* columns = new QHBoxLayout();
	columns->setSpacing(14);

	// ---- route A
	QVBoxLayout* a = nullptr;
	QFrame* cardA = makeCard(QStringLiteral("A   Use my VR calibration"), &a,
	                         QStringLiteral("If you ran the VR setup wizard, everything needed is already known: which telemetry "
	                                        "to read, its gains and latency, and where the rig's pivot sits relative to your "
	                                        "head. The headset stood where your eyes are now."));
	auto* importButton = button(QStringLiteral("Import from VR calibration"), true);
	importButton->setMinimumHeight(40);
	a->addWidget(importButton, 0, Qt::AlignLeft);
	setupImportResult_ = new QLabel();
	setupImportResult_->setWordWrap(true);
	a->addWidget(setupImportResult_);
	auto* leverNow = new QLabel();
	leverNow->setWordWrap(true);
	leverNow->setObjectName(QStringLiteral("value"));
	auto* leverMeans = mutedLabel(QString());
	a->addSpacing(6);
	a->addWidget(mutedLabel(QStringLiteral("Current geometry of this profile:")));
	a->addWidget(leverNow);
	a->addWidget(leverMeans);
	auto* mainInfo = mutedLabel(QString());
	a->addWidget(mainInfo);
	a->addStretch(1);
	connect(importButton, &QPushButton::clicked, this, [this] { importVrCalibration(); });
	derived_.push_back([this, leverNow, leverMeans, mainInfo] {
		leverNow->setText(leverWords());
		leverMeans->setText(leverImplication());
		const std::filesystem::path ini = calibrationConfigFile();
		mainInfo->setText(mainIniLoaded_ ? QStringLiteral("VR settings file: %1").arg(QString::fromStdWString(ini.wstring()))
		                                 : QStringLiteral("VR settings file not found yet (%1).").arg(QString::fromStdWString(ini.wstring())));
	});
	columns->addWidget(cardA, 4);

	// ---- route B
	QVBoxLayout* b = nullptr;
	QFrame* cardB = makeCard(QStringLiteral("B   Set up by eye"), &b);
	auto* stepTitle = new QLabel();
	stepTitle->setObjectName(QStringLiteral("eyebrow"));
	b->addWidget(stepTitle);
	auto* steps = new QStackedWidget();
	steps->setObjectName(QStringLiteral("plain"));
	b->addWidget(steps, 1);

	const auto testButtons = [this](int dof, double amplitude) {
		auto* row = new QHBoxLayout();
		auto* run = button(QStringLiteral("Run %1 test signal").arg(QString::fromLatin1(kDofNames[dof]).toLower()), true);
		auto* stop = button(QStringLiteral("Stop"));
		row->addWidget(run);
		row->addWidget(stop);
		row->addStretch(1);
		connect(run, &QPushButton::clicked, this, [this, dof, amplitude] {
			TestSignal s;
			s.target = TestSignal::Target::Rig;
			s.shape = TestSignal::Shape::Sine;
			s.axis = dof;
			s.amplitude = amplitude;
			s.period = 3.0;
			s.countdown = 3.0;
			s.duration = 30.0;
			startTestSignal(s);
		});
		connect(stop, &QPushButton::clicked, this, [this] { engine_->stopTest(); });
		return row;
	};
	const auto stepPage = [&](const QString& text) {
		auto* w = new QWidget();
		w->setObjectName(QStringLiteral("plain"));
		auto* v = new QVBoxLayout(w);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(10);
		auto* l = new QLabel(text);
		l->setWordWrap(true);
		v->addWidget(l);
		steps->addWidget(w);
		return v;
	};
	const auto factorRef = [](int axis) {
		return [axis](Profile& p) -> double& { return p.axes[static_cast<size_t>(axis)].factor; };
	};
	const auto pivotBelow = [this] {
		return stepper(QStringLiteral("Pivot below your eyes (\u2212 = above)"), 1.0, 0, QStringLiteral("cm"), -200, 200,
		               [](Profile& p) -> double& { return p.geometry.trimUp; },
		               [this](double v) { return prof().geometry.eyeUp + v; });
	};
	const auto pivotBehind = [this] {
		return stepper(QStringLiteral("Pivot behind your eyes (\u2212 = in front)"), 1.0, 0, QStringLiteral("cm"), -200, 200,
		               [](Profile& p) -> double& { return p.geometry.trimForward; },
		               [this](double v) { return prof().geometry.eyeForward + v; });
	};
	const QString watch = QStringLiteral("Move the rig with your motion software's own test for this axis and compare a cockpit "
	                                     "edge on screen with the real rig. (The built-in test signal below moves only the "
	                                     "picture - handy to see direction and size without moving the rig.)");

	{ // 1
		QVBoxLayout* v = stepPage(QStringLiteral("Choose how the game receives head tracking, press Start on the Home page and "
		                                         "enable head tracking in the game. FreeTrack / TrackIR need the client files "
		                                         "registered (Outputs page). For vJoy, bind the axes in the game's controls with "
		                                         "the output-axis pulse on the Test page."));
		v->addWidget(boundCheck(QStringLiteral("FreeTrack 2.0"), [](Profile& p) -> bool& { return p.outputs.freetrack; }));
		v->addWidget(boundCheck(QStringLiteral("TrackIR-compatible"), [](Profile& p) -> bool& { return p.outputs.trackir; }));
		v->addWidget(boundCheck(QStringLiteral("vJoy"), [](Profile& p) -> bool& { return p.outputs.vjoy; }));
		auto* row = new QHBoxLayout();
		auto* toOut = button(QStringLiteral("Outputs page"));
		auto* toTest = button(QStringLiteral("Test page"));
		row->addWidget(toOut);
		row->addWidget(toTest);
		row->addStretch(1);
		v->addLayout(row);
		v->addStretch(1);
		connect(toOut, &QPushButton::clicked, this, [this] { showPage(5); });
		connect(toTest, &QPushButton::clicked, this, [this] { showPage(6); });
	}
	{ // 2 roll
		QVBoxLayout* v = stepPage(watch + QStringLiteral("\n\nRoll test: if the picture tilts the wrong way or by the wrong amount, "
		                                                 "change the roll compensation (negative reverses). Then change the pivot "
		                                                 "height until the cockpit no longer slides sideways while the rig rolls."));
		v->addLayout(testButtons(kRoll, 4.0));
		v->addWidget(stepper(QStringLiteral("Roll compensation"), 0.05, 2, QStringLiteral("x"), -kFactorLimit, kFactorLimit, factorRef(kRollAxis)));
		v->addWidget(pivotBelow());
		v->addStretch(1);
	}
	{ // 3 pitch
		QVBoxLayout* v = stepPage(watch + QStringLiteral("\n\nPitch test: set the pitch compensation first. Then move the pivot fore / "
		                                                 "aft until the cockpit no longer rises and falls with the pitch; the "
		                                                 "pivot height changes how much it moves towards and away from you."));
		v->addLayout(testButtons(kPitch, 4.0));
		v->addWidget(stepper(QStringLiteral("Pitch compensation"), 0.05, 2, QStringLiteral("x"), -kFactorLimit, kFactorLimit, factorRef(kPitchAxis)));
		v->addWidget(pivotBehind());
		v->addWidget(pivotBelow());
		v->addStretch(1);
	}
	{ // 4 yaw
		QVBoxLayout* v = stepPage(watch + QStringLiteral("\n\nYaw test (rigs with a yaw or traction-loss axis): set the yaw "
		                                                 "compensation, then the fore / aft pivot position until the cockpit "
		                                                 "no longer slides sideways."));
		v->addLayout(testButtons(kYaw, 4.0));
		v->addWidget(stepper(QStringLiteral("Yaw compensation"), 0.05, 2, QStringLiteral("x"), -kFactorLimit, kFactorLimit, factorRef(kYawAxis)));
		v->addWidget(pivotBehind());
		v->addStretch(1);
	}
	{ // 5 translations
		QVBoxLayout* v = stepPage(watch + QStringLiteral("\n\nLinear axes (heave, sway, surge): set each compensation until the "
		                                                 "cockpit stays put. Games without positional head tracking: switch these "
		                                                 "off on the Axes page and use the mixing on the Geometry page."));
		auto* row = new QHBoxLayout();
		row->addLayout(testButtons(kHeave, 30.0));
		v->addLayout(row);
		v->addWidget(stepper(QStringLiteral("Up / down (TY) compensation"), 0.05, 2, QStringLiteral("x"), -kFactorLimit, kFactorLimit, factorRef(kTY)));
		v->addLayout(testButtons(kSway, 30.0));
		v->addWidget(stepper(QStringLiteral("Left / right (TX) compensation"), 0.05, 2, QStringLiteral("x"), -kFactorLimit, kFactorLimit, factorRef(kTX)));
		v->addLayout(testButtons(kSurge, 30.0));
		v->addWidget(stepper(QStringLiteral("Forward / back (TZ) compensation"), 0.05, 2, QStringLiteral("x"), -kFactorLimit, kFactorLimit, factorRef(kTZ)));
		v->addStretch(1);
	}
	const QStringList titles{QStringLiteral("STEP 1 OF 5   OUTPUT AND BINDING"), QStringLiteral("STEP 2 OF 5   ROLL"),
	                         QStringLiteral("STEP 3 OF 5   PITCH"), QStringLiteral("STEP 4 OF 5   YAW"),
	                         QStringLiteral("STEP 5 OF 5   HEAVE, SWAY, SURGE")};
	auto* navRow = new QHBoxLayout();
	auto* back = button(QStringLiteral("Back"));
	auto* next = button(QStringLiteral("Next"), true);
	auto* testState = mutedLabel(QString());
	navRow->addWidget(back);
	navRow->addWidget(next);
	navRow->addWidget(testState, 1);
	b->addLayout(navRow);
	const auto go = [this, steps, stepTitle, back, next, titles](int index) {
		const int was = steps->currentIndex();
		setupStep_ = std::clamp(index, 0, steps->count() - 1);
		steps->setCurrentIndex(setupStep_);
		if (was != setupStep_) fadeIn(steps->currentWidget());
		stepTitle->setText(titles[setupStep_]);
		back->setEnabled(setupStep_ > 0);
		next->setEnabled(setupStep_ + 1 < steps->count());
	};
	connect(back, &QPushButton::clicked, this, [this, go] { go(setupStep_ - 1); });
	connect(next, &QPushButton::clicked, this, [this, go] { go(setupStep_ + 1); });
	go(setupStep_);
	live_.push_back([testState](const EngineSnapshot& s) {
		if (!s.testActive) testState->setText(QString());
		else if (s.testCountdown > 0) testState->setText(QStringLiteral("Test signal starts in %1 s").arg(std::ceil(s.testCountdown), 0, 'f', 0));
		else testState->setText(QStringLiteral("Test signal: %1").arg(s.testValue, 0, 'f', 1));
	});
	columns->addWidget(cardB, 5);
	body->addLayout(columns, 1);
	return page;
}

// =================================================================== Axes

QWidget* MainWindow::buildAxes() {
	QVBoxLayout* body = nullptr;
	QWidget* page = makePage(QStringLiteral("Axes"), QStringLiteral("Per-axis compensation and mapping"),
	                         QStringLiteral("Order of operations per axis: compensation factor → source → centre → invert "
	                                        "→ smoothing → curve → zero offset → invert output → limit."),
	                         &body);
	auto* seg = new QHBoxLayout();
	seg->setSpacing(6);
	std::vector<QPushButton*> axisButtons;
	for (int i = 0; i < 6; ++i) {
		auto* b = new QPushButton(QString::fromLatin1(axisName(i)));
		b->setObjectName(QStringLiteral("seg"));
		b->setCheckable(true);
		b->setCursor(Qt::PointingHandCursor);
		seg->addWidget(b);
		axisButtons.push_back(b);
		connect(b, &QPushButton::clicked, this, [this, i] {
			axis_ = i;
			editAlt_ = false;
			reload();
		});
	}
	seg->addStretch(1);
	body->addLayout(seg);
	loaders_.push_back([this, axisButtons] {
		for (size_t i = 0; i < axisButtons.size(); ++i) axisButtons[i]->setChecked(static_cast<int>(i) == axis_);
	});

	auto* columns = new QHBoxLayout();
	columns->setSpacing(14);
	const auto ax = [this](Profile& p) -> AxisSettings& { return p.axes[static_cast<size_t>(axis_)]; };

	QVBoxLayout* left = nullptr;
	QFrame* leftCard = makeCard(QString(), &left);
	auto* axisTitle = new QLabel();
	axisTitle->setObjectName(QStringLiteral("h2"));
	left->addWidget(axisTitle);
	loaders_.push_back([this, axisTitle] { axisTitle->setText(QString::fromLatin1(kAxisLong[axis_])); });
	left->addWidget(boundCheck(QStringLiteral("Enabled"), [ax](Profile& p) -> bool& { return ax(p).enabled; }));
	auto* grid = new QGridLayout();
	grid->setHorizontalSpacing(12);
	grid->setVerticalSpacing(8);
	int r = 0;
	auto* factor = boundSpin(-kFactorLimit, kFactorLimit, 0.05, 2, QStringLiteral("x"), [ax](Profile& p) -> double& { return ax(p).factor; });
	factor->setToolTip(QStringLiteral("1 = physically correct, 0 = none, negative reverses the direction."));
	addRow(grid, r++, QStringLiteral("Compensation"), factor);
	std::vector<std::pair<QString, int>> sources;
	for (int i = 0; i < 6; ++i) sources.emplace_back(QString::fromLatin1(axisName(i)), i);
	sources.emplace_back(QStringLiteral("Disabled"), kSourceDisabled);
	addRow(grid, r++, QStringLiteral("Source"),
	       boundCombo(sources, [ax](Profile& p) { return ax(p).source; }, [ax](Profile& p, int v) { ax(p).source = v; }));
	auto* zero = boundSpin(-600, 600, 0.5, 2, QString(), [ax](Profile& p) -> double& { return ax(p).zero; });
	addRow(grid, r++, QStringLiteral("Zero offset"), zero);
	auto* limit = boundSpin(0, 600, 1, 1, QString(), [ax](Profile& p) -> double& { return ax(p).limit; });
	limit->setSpecialValueText(QStringLiteral("none"));
	addRow(grid, r++, QStringLiteral("Output limit ±"), limit);

	// max input / output: the choices depend on rotation vs translation
	auto* maxIn = new QComboBox();
	auto* maxOut = new QComboBox();
	addRow(grid, r++, QStringLiteral("Max input"), maxIn);
	addRow(grid, r++, QStringLiteral("Max output"), maxOut);
	loaders_.push_back([this, maxIn, maxOut, ax] {
		const bool rot = axis_ >= 3;
		maxIn->clear();
		maxOut->clear();
		const QString u = rot ? QStringLiteral("°") : QStringLiteral(" cm");
		if (rot) {
			for (int v : kRotationMaxInput) maxIn->addItem(QString::number(v) + u, v);
			for (int v : kRotationMaxOutput) maxOut->addItem(QString::number(v) + u, v);
		} else {
			for (int v : kTranslationMaxInput) maxIn->addItem(QString::number(v) + u, v);
			for (int v : kTranslationMaxOutput) maxOut->addItem(QString::number(v) + u, v);
		}
		maxIn->setCurrentIndex(std::max(0, maxIn->findData(ax(prof()).maxInput)));
		maxOut->setCurrentIndex(std::max(0, maxOut->findData(ax(prof()).maxOutput)));
	});
	connect(maxIn, &QComboBox::currentIndexChanged, this, [this, maxIn, ax](int) {
		if (loading_ || maxIn->currentIndex() < 0) return;
		ax(prof()).maxInput = maxIn->currentData().toInt();
		reload();
		changed();
	});
	connect(maxOut, &QComboBox::currentIndexChanged, this, [this, maxOut, ax](int) {
		if (loading_ || maxOut->currentIndex() < 0) return;
		ax(prof()).maxOutput = maxOut->currentData().toInt();
		reload();
		changed();
	});
	left->addLayout(grid);
	left->addWidget(boundCheck(QStringLiteral("Invert (before the curve)"), [ax](Profile& p) -> bool& { return ax(p).invertPre; }));
	left->addWidget(boundCheck(QStringLiteral("Invert output"), [ax](Profile& p) -> bool& { return ax(p).invertPost; }));
	auto* asym = new QCheckBox(QStringLiteral("Separate curve for negative input"));
	left->addWidget(asym);
	auto* liveText = new QLabel();
	liveText->setObjectName(QStringLiteral("value"));
	left->addSpacing(4);
	left->addWidget(mutedLabel(QStringLiteral("Live")));
	left->addWidget(liveText);
	left->addStretch(1);
	columns->addWidget(leftCard, 3);

	QVBoxLayout* right = nullptr;
	QFrame* rightCard = makeCard(QStringLiteral("Mapping curve"), &right);
	auto* curveRow = new QHBoxLayout();
	auto* editPos = new QPushButton(QStringLiteral("Positive input"));
	auto* editNeg = new QPushButton(QStringLiteral("Negative input"));
	for (QPushButton* bb : {editPos, editNeg}) {
		bb->setCheckable(true);
		bb->setObjectName(QStringLiteral("seg"));
		bb->setMinimumWidth(120);
		curveRow->addWidget(bb);
	}
	curveRow->addStretch(1);
	auto* reset = button(QStringLiteral("Reset to straight line"));
	curveRow->addWidget(reset);
	right->addLayout(curveRow);
	auto* curve = new CurveWidget();
	right->addWidget(curve, 1);
	auto* curveHint = mutedLabel(QStringLiteral("The curve is drawn for positive input and mirrored for negative input (odd symmetry). "
	                                            "Dashed line: 1:1. Green dot: the live value."));
	right->addWidget(curveHint);
	columns->addWidget(rightCard, 5);
	body->addLayout(columns, 1);

	const auto loadCurve = [this, curve, editPos, editNeg, asym, ax] {
		const AxisSettings& a = ax(prof());
		asym->setChecked(a.asymmetric);
		if (!a.asymmetric) editAlt_ = false;
		editPos->setVisible(a.asymmetric);
		editNeg->setVisible(a.asymmetric);
		editPos->setChecked(!editAlt_);
		editNeg->setChecked(editAlt_);
		curve->setCurve(editAlt_ ? a.pointsAlt : a.points, a.maxInput, a.maxOutput, unitOf(axis_));
	};
	loaders_.push_back(loadCurve);
	curve->onChanged = [this, curve, ax] {
		AxisSettings& a = ax(prof());
		(editAlt_ ? a.pointsAlt : a.points) = curve->points();
		changed();
	};
	connect(asym, &QCheckBox::toggled, this, [this, ax](bool on) {
		if (loading_) return;
		ax(prof()).asymmetric = on;
		reload();
		changed();
	});
	connect(editPos, &QPushButton::clicked, this, [this] {
		editAlt_ = false;
		reload();
	});
	connect(editNeg, &QPushButton::clicked, this, [this] {
		editAlt_ = true;
		reload();
	});
	connect(reset, &QPushButton::clicked, this, [this, ax] {
		AxisSettings& a = ax(prof());
		(editAlt_ ? a.pointsAlt : a.points).clear();
		reload();
		changed();
	});
	live_.push_back([this, curve, liveText, ax](const EngineSnapshot& s) {
		const size_t i = static_cast<size_t>(axis_);
		const AxisSettings& a = ax(prof());
		const double in = s.model.curveInput[i];
		const double out = s.model.output[i];
		const bool onThisCurve = !a.asymmetric || (in < 0) == editAlt_;
		const double zeroed = (a.invertPost ? -out : out) - a.zero * (a.invertPre ? -1 : 1);
		curve->setLive(onThisCurve && a.enabled ? std::fabs(in) : -1, std::fabs(zeroed));
		liveText->setText(QStringLiteral("%1 %3  →  %2 %3").arg(in, 0, 'f', 2).arg(out, 0, 'f', 2).arg(unitOf(axis_)));
	});
	return page;
}

// =================================================================== Smoothing

QWidget* MainWindow::buildSmoothing() {
	QVBoxLayout* body = nullptr;
	QWidget* page = makePage(QStringLiteral("Smoothing"), QStringLiteral("Filter the motion before it reaches the game"),
	                         QStringLiteral("Rig telemetry is usually clean, so start with no filter: every filter adds lag, and "
	                                        "lag shows up as the cockpit swimming against the rig. Use one if the picture jitters."),
	                         &body);
	QVBoxLayout* c = nullptr;
	QFrame* card = makeCard(QStringLiteral("Filter"), &c);
	auto* kind = boundCombo({{QStringLiteral("None"), static_cast<int>(FilterKind::None)},
	                         {QStringLiteral("Smoothness (simple low-pass)"), static_cast<int>(FilterKind::Smoothness)},
	                         {QStringLiteral("EWMA (adaptive, from opentrack)"), static_cast<int>(FilterKind::Ewma)},
	                         {QStringLiteral("Accela (from opentrack)"), static_cast<int>(FilterKind::Accela)}},
	                        [](Profile& p) { return static_cast<int>(p.filter.kind); },
	                        [](Profile& p, int v) { p.filter.kind = static_cast<FilterKind>(v); });
	kind->setMinimumWidth(300);
	c->addWidget(kind, 0, Qt::AlignLeft);
	auto* what = mutedLabel(QString());
	c->addWidget(what);
	body->addWidget(card);

	auto* columns = new QHBoxLayout();
	columns->setSpacing(14);
	const auto params = [&](const QString& title, const QString& sub, FilterKind k,
	                        std::vector<std::tuple<QString, QDoubleSpinBox*, QString>> rows) {
		QVBoxLayout* v = nullptr;
		QFrame* f = makeCard(title, &v, sub);
		auto* grid = new QGridLayout();
		grid->setHorizontalSpacing(12);
		grid->setVerticalSpacing(8);
		int r = 0;
		for (auto& [label, spin, hint] : rows) addRow(grid, r++, label, spin, hint);
		v->addLayout(grid);
		v->addStretch(1);
		columns->addWidget(f, 1);
		std::vector<QDoubleSpinBox*> spins;
		for (auto& row : rows) spins.push_back(std::get<1>(row));
		derived_.push_back([this, spins, k] {
			for (QDoubleSpinBox* s : spins) s->setEnabled(prof().filter.kind == k);
		});
	};
	params(QStringLiteral("Smoothness"), QStringLiteral("One-pole low-pass. The value is the time constant."), FilterKind::Smoothness,
	       {{QStringLiteral("Rotation"), boundSpin(0, 5, 0.01, 3, QStringLiteral("s"), [](Profile& p) -> double& { return p.filter.smoothRotation; }), QString()},
	        {QStringLiteral("Translation"), boundSpin(0, 5, 0.01, 3, QStringLiteral("s"), [](Profile& p) -> double& { return p.filter.smoothTranslation; }), QString()}});
	params(QStringLiteral("EWMA"), QStringLiteral("Smooths more when still, less when moving."), FilterKind::Ewma,
	       {{QStringLiteral("Min smoothing"), boundSpin(0.01, 1, 0.01, 2, QStringLiteral("s"), [](Profile& p) -> double& { return p.filter.ewmaMin; }), QString()},
	        {QStringLiteral("Max smoothing"), boundSpin(0.01, 1, 0.01, 2, QStringLiteral("s"), [](Profile& p) -> double& { return p.filter.ewmaMax; }), QString()},
	        {QStringLiteral("Curve"), boundSpin(0.1, 5, 0.1, 1, QString(), [](Profile& p) -> double& { return p.filter.ewmaCurve; }), QString()}});
	params(QStringLiteral("Accela"), QStringLiteral("Speed grows with the distance to the target; small moves inside the dead zone are ignored."),
	       FilterKind::Accela,
	       {{QStringLiteral("Rotation smoothing"), boundSpin(0.05, 2.5, 0.05, 2, QStringLiteral("°"), [](Profile& p) -> double& { return p.filter.accelaRotSensitivity; }), QString()},
	        {QStringLiteral("Translation smoothing"), boundSpin(0.05, 1.5, 0.05, 2, QStringLiteral("cm"), [](Profile& p) -> double& { return p.filter.accelaPosSensitivity; }), QString()},
	        {QStringLiteral("Rotation dead zone"), boundSpin(0, 0.2, 0.01, 2, QStringLiteral("°"), [](Profile& p) -> double& { return p.filter.accelaRotDeadzone; }), QString()},
	        {QStringLiteral("Translation dead zone"), boundSpin(0, 1, 0.05, 2, QStringLiteral("cm"), [](Profile& p) -> double& { return p.filter.accelaPosDeadzone; }), QString()}});
	body->addLayout(columns);
	body->addStretch(1);
	derived_.push_back([this, what] {
		switch (prof().filter.kind) {
		case FilterKind::None: what->setText(QStringLiteral("No filtering: the output follows the telemetry directly (after the configured latency).")); break;
		case FilterKind::Smoothness: what->setText(QStringLiteral("Simple and predictable; lag equals the time constant.")); break;
		case FilterKind::Ewma: what->setText(QStringLiteral("opentrack's EWMA filter: estimates the noise level and adapts the smoothing between the two limits.")); break;
		case FilterKind::Accela: what->setText(QStringLiteral("opentrack's Accela filter with its default response curves; lands softly on the target.")); break;
		}
	});
	return page;
}

// =================================================================== Geometry

QWidget* MainWindow::buildGeometry() {
	QVBoxLayout* body = nullptr;
	QWidget* page = makePage(QStringLiteral("Geometry"), QStringLiteral("Pivot, screen and telemetry source"), QString(), &body);
	auto* columns = new QHBoxLayout();
	columns->setSpacing(14);
	auto* leftCol = new QVBoxLayout();
	auto* rightCol = new QVBoxLayout();
	leftCol->setSpacing(14);
	rightCol->setSpacing(14);
	columns->addLayout(leftCol, 1);
	columns->addLayout(rightCol, 1);
	body->addLayout(columns, 1);

	{ // lever arm
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("Point of rotation"), &v,
		                        QStringLiteral("Where your eyes are relative to the rig's centre of rotation. When the rig "
		                                       "rotates, this lever arm is what moves your eyes relative to the screens."));
		auto* grid = new QGridLayout();
		grid->setHorizontalSpacing(12);
		grid->setVerticalSpacing(8);
		grid->addWidget(mutedLabel(QStringLiteral("Eyes are...")), 0, 0);
		grid->addWidget(mutedLabel(QStringLiteral("Measured / imported")), 0, 1);
		grid->addWidget(mutedLabel(QStringLiteral("Fine trim")), 0, 2);
		const auto row = [&](int r, const QString& label, std::function<double&(Profile&)> base, std::function<double&(Profile&)> trim) {
			grid->addWidget(new QLabel(label), r, 0);
			grid->addWidget(boundSpin(-500, 500, 1, 1, QStringLiteral("cm"), base), r, 1);
			grid->addWidget(boundSpin(-200, 200, 0.5, 1, QStringLiteral("cm"), trim), r, 2);
		};
		row(1, QStringLiteral("above the pivot"), [](Profile& p) -> double& { return p.geometry.eyeUp; },
		    [](Profile& p) -> double& { return p.geometry.trimUp; });
		row(2, QStringLiteral("in front of the pivot"), [](Profile& p) -> double& { return p.geometry.eyeForward; },
		    [](Profile& p) -> double& { return p.geometry.trimForward; });
		row(3, QStringLiteral("right of the pivot"), [](Profile& p) -> double& { return p.geometry.eyeRight; },
		    [](Profile& p) -> double& { return p.geometry.trimRight; });
		v->addLayout(grid);
		auto* words = new QLabel();
		words->setObjectName(QStringLiteral("value"));
		words->setWordWrap(true);
		auto* means = mutedLabel(QString());
		v->addWidget(words);
		v->addWidget(means);
		derived_.push_back([this, words, means] {
			words->setText(leverWords() + (prof().geometry.fromVr ? QStringLiteral("  (from the VR calibration)") : QString()));
			means->setText(leverImplication());
		});
		leftCol->addWidget(card);
	}
	{ // source
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("Telemetry source"), &v);
		auto* grid = new QGridLayout();
		grid->setHorizontalSpacing(12);
		grid->setVerticalSpacing(8);
		addRow(grid, 0, QStringLiteral("Source"),
		       boundCombo({{QStringLiteral("Automatic"), static_cast<int>(SourceType::Auto)},
		                   {QStringLiteral("Same as the VR setup"), static_cast<int>(SourceType::Main)},
		                   {QStringLiteral("FlyPT Mover / SimHub"), static_cast<int>(SourceType::FlyPt)},
		                   {QStringLiteral("Sim Racing Studio"), static_cast<int>(SourceType::Srs)},
		                   {QStringLiteral("Yaw VR"), static_cast<int>(SourceType::Yaw)},
		                   {QStringLiteral("Roto VR"), static_cast<int>(SourceType::RotoVr)}},
		                  [](Profile& p) { return static_cast<int>(p.source.type); },
		                  [](Profile& p, int v2) { p.source.type = static_cast<SourceType>(v2); }));
		addRow(grid, 1, QStringLiteral("Latency"),
		       boundSpin(-1, 1, 0.005, 3, QStringLiteral("s"), [](Profile& p) -> double& { return p.source.latency; }),
		       QStringLiteral("how long the rig lags the telemetry"));
		addRow(grid, 2, QStringLiteral("Constant pitch"),
		       boundSpin(-180, 180, 0.5, 1, QStringLiteral("°"), [](Profile& p) -> double& { return p.source.constantPitch; }));
		v->addLayout(grid);
		v->addWidget(mutedLabel(QStringLiteral("Telemetry gains (1 = as published, negative inverts):")));
		auto* gains = new QGridLayout();
		gains->setHorizontalSpacing(10);
		gains->setVerticalSpacing(6);
		for (int i = 0; i < 6; ++i) {
			gains->addWidget(new QLabel(QString::fromLatin1(kDofNames[i])), i / 3 * 2, i % 3);
			auto* s = boundSpin(-100, 100, 0.05, 3, QString(), [i](Profile& p) -> double& { return p.source.gain[static_cast<size_t>(i)]; });
			s->setMinimumWidth(90);
			gains->addWidget(s, i / 3 * 2 + 1, i % 3);
		}
		v->addLayout(gains);
		leftCol->addWidget(card);
	}
	leftCol->addStretch(1);
	{ // screen
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("Screen and game camera"), &v,
		                        QStringLiteral("Used for the mixing below, and to tell you whether the game's field of view matches "
		                                       "your real screen - only then do 5° of rig motion look like 5° on screen."));
		{ // pick a screen: type any part of a name, then a size; fills width, height, bezel and curve
			auto* row = new QHBoxLayout();
			row->setSpacing(6);
			auto* pickLabel = new QLabel(QStringLiteral("Your screen"));
			row->addWidget(pickLabel);
			auto* pick = new QComboBox();
			pick->setObjectName(QStringLiteral("screenpick")); // found by --screenshot
			pick->setEditable(true);
			pick->setInsertPolicy(QComboBox::NoInsert);
			pick->setMaxVisibleItems(16);
			pick->setMinimumWidth(320);
			auto* list = new QStandardItemModel(pick);
			{
				auto* blank = new QStandardItem(QString());
				blank->setData(-1, kModelRole);
				blank->setData(-1, kGroupRole);
				list->appendRow(blank);
				for (int group = 0; group < 2; ++group) {
					auto* head = new QStandardItem(group ? QStringLiteral("TVs") : QStringLiteral("Monitors"));
					head->setData(-2, kModelRole);
					head->setData(group, kGroupRole);
					head->setFlags(Qt::NoItemFlags);
					QFont f = head->font();
					f.setBold(true);
					f.setCapitalization(QFont::AllUppercase);
					f.setLetterSpacing(QFont::AbsoluteSpacing, 1.0);
					f.setPointSizeF(f.pointSizeF() * 0.85);
					head->setFont(f);
					head->setForeground(kAccent);
					list->appendRow(head);
					for (std::size_t i = 0; i < screenModelCount(); ++i) {
						const ScreenModel& m = screenModels()[i];
						if (m.tv != (group == 1)) continue;
						auto* it = new QStandardItem(QString::fromUtf8(m.name));
						it->setData(static_cast<int>(i), kModelRole);
						it->setData(group, kGroupRole);
						QStringList sold;
						for (std::size_t j = 0; j < m.sizeCount; ++j) sold << QString::number(m.sizes[j].soldAs);
						it->setToolTip(sold.join(QStringLiteral(" · ")) + QStringLiteral("\""));
						list->appendRow(it);
					}
				}
			}
			pick->setModel(list);
			pick->setCurrentIndex(0);
			pick->lineEdit()->setPlaceholderText(QStringLiteral("Search top rated monitors and TVs"));
			pick->lineEdit()->setClearButtonEnabled(true);
			// Search: our filter (whole words, headings kept) behind an unfiltered completer popup.
			auto* filter = new ScreenFilter(pick);
			filter->setSourceModel(list);
			auto* search = new QCompleter(filter, pick);
			search->setCompletionMode(QCompleter::UnfilteredPopupCompletion);
			search->setCaseSensitivity(Qt::CaseInsensitive);
			search->setMaxVisibleItems(16);
			pick->setCompleter(search);
			// the popup is a window of its own, out of reach of the window's style sheet: same look as a combo list
			search->popup()->setStyleSheet(QStringLiteral(
			    "QAbstractItemView { background: #1c2129; color: #eceef1; border: 1px solid #333c49; outline: none;"
			    "  selection-background-color: #2f81f7; selection-color: #ffffff; font-family: 'Segoe UI'; font-size: 14px; }"
			    "QAbstractItemView::item { padding: 4px 8px; }"));
			connect(pick->lineEdit(), &QLineEdit::textEdited, this, [filter, search](const QString& text) {
				filter->setQuery(text);
				if (!text.trimmed().isEmpty()) search->complete();
			});
			const QString tip = QStringLiteral(
			    "Top rated monitors and TVs, in RTINGS rank order. Picking one fills in the screen width and height, the "
			    "bezel gap and the curve radius: bezel and curve are RTINGS measurements, sizes are the makers'. "
			    "Check them against your own screen.");
			pickLabel->setToolTip(tip);
			pick->setToolTip(tip);
			row->addWidget(pick, 1);
			v->addLayout(row);
			// sizes on a line of their own under the box: [42] [48] [55] [65] [77] [83]
			auto* sizes = new QWidget();
			auto* sizeRow = new QHBoxLayout(sizes);
			sizeRow->setContentsMargins(0, 0, 0, 0);
			sizeRow->setSpacing(4);
			v->addWidget(sizes);

			// What is picked right now (model index, size index), or -1 once a value no longer matches.
			auto picked = std::make_shared<std::pair<int, int>>(-1, -1);
			auto showSizes = std::make_shared<std::function<void()>>();
			const auto apply = [this, picked, showSizes](int model, int size) {
				const ScreenModel& m = screenModels()[model];
				*picked = {model, size};
				applyScreenSize(prof().geometry, m.sizes[size]);
				reload();
				changed();
				(*showSizes)();
			};
			*showSizes = [sizes, sizeRow, picked, apply] {
				while (QLayoutItem* it = sizeRow->takeAt(0)) { // later: the clicked button may be one of them
					if (QWidget* w = it->widget()) {
						w->hide();
						w->deleteLater();
					}
					delete it;
				}
				const int mi = picked->first;
				if (mi < 0 || screenModels()[mi].sizeCount < 2) {
					sizes->hide();
					return;
				}
				const ScreenModel& m = screenModels()[mi];
				sizeRow->addWidget(new QLabel(QStringLiteral("Size")));
				for (std::size_t j = 0; j < m.sizeCount; ++j) {
					auto* b = new QPushButton(QString::number(m.sizes[j].soldAs));
					b->setObjectName(QStringLiteral("seg"));
					b->setCheckable(true);
					b->setChecked(static_cast<int>(j) == picked->second);
					b->setToolTip(QStringLiteral("%1\" viewable").arg(m.sizes[j].diagonal, 0, 'f', 1));
					b->setMinimumWidth(0);
					b->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
					QObject::connect(b, &QPushButton::clicked, b, [apply, mi, j] { apply(mi, static_cast<int>(j)); });
					sizeRow->addWidget(b);
				}
				sizeRow->addStretch(1);
				sizes->show();
			};
			sizes->hide();
			const auto choose = [this, pick, apply](int index) {
				const int mi = index >= 0 ? pick->itemData(index).toInt() : -1;
				if (mi < 0) return;
				const ScreenModel& m = screenModels()[mi];
				// keep the size closest to the one already entered
				const double now = geometryDiagonal(prof().geometry, m.sizes[0].aspectW, m.sizes[0].aspectH);
				const ScreenSize& z = nearestScreenSize(m, now);
				apply(mi, static_cast<int>(&z - m.sizes));
			};
			connect(pick, &QComboBox::activated, this, choose);
			connect(search, qOverload<const QString&>(&QCompleter::activated), this,
			        [pick, choose](const QString& text) { choose(pick->findText(text)); });
			// A picked screen stays picked until one of the values it set is changed (or another
			// profile is shown); then the box goes back to empty.
			derived_.push_back([this, pick, picked, showSizes] {
				if (picked->first < 0) return;
				GeometrySettings want = prof().geometry;
				applyScreenSize(want, screenModels()[picked->first].sizes[picked->second]);
				const GeometrySettings& g = prof().geometry;
				const auto same = [](double a, double b) { return std::fabs(a - b) < 0.05; };
				if (same(g.screenWidth, want.screenWidth) && same(g.screenHeight, want.screenHeight) &&
				    same(g.bezel, want.bezel) && same(g.curveRadius, want.curveRadius))
					return;
				*picked = {-1, -1};
				pick->setCurrentIndex(0);
				pick->setEditText(QString());
				(*showSizes)();
			});
		}
		auto* grid = new QGridLayout();
		grid->setHorizontalSpacing(12);
		grid->setVerticalSpacing(8);
		addRow(grid, 0, QStringLiteral("Screens"),
		       boundCombo({{QStringLiteral("One flat screen"), static_cast<int>(ScreenLayout::Single)},
		                   {QStringLiteral("Triple screens"), static_cast<int>(ScreenLayout::Triple)},
		                   {QStringLiteral("One curved screen"), static_cast<int>(ScreenLayout::Curved)}},
		                  [](Profile& p) { return static_cast<int>(p.geometry.layout); },
		                  [](Profile& p, int v2) { p.geometry.layout = static_cast<ScreenLayout>(v2); }));
		// Own labels (not addRow) so rows can be renamed and hidden per layout; hints are tooltips.
		const auto ownRow = [grid](int r, const QString& label, QWidget* field, const QString& tip) {
			auto* l = new QLabel(label);
			l->setToolTip(tip);
			field->setToolTip(tip);
			grid->addWidget(l, r, 0);
			grid->addWidget(field, r, 1);
			return l;
		};
		auto* widthLabel = ownRow(1, QStringLiteral("Screen width"),
		                          boundSpin(0, 2000, 1, 1, QStringLiteral("cm"), [](Profile& p) -> double& { return p.geometry.screenWidth; }),
		                          QStringLiteral("Visible picture width. Triple: one screen. Curved: measured straight from edge to edge."));
		ownRow(2, QStringLiteral("Screen height"),
		       boundSpin(0, 2000, 1, 1, QStringLiteral("cm"), [](Profile& p) -> double& { return p.geometry.screenHeight; }),
		       QStringLiteral("Visible picture height. Needed when the game's FOV is vertical."));
		ownRow(3, QStringLiteral("Eye-to-screen distance"),
		       boundSpin(0, 2000, 1, 1, QStringLiteral("cm"), [](Profile& p) -> double& { return p.geometry.eyeDistance; }),
		       QStringLiteral("From your eyes to the middle of the (centre) screen."));
		auto* bezel = boundSpin(0, 50, 0.1, 1, QStringLiteral("cm"), [](Profile& p) -> double& { return p.geometry.bezel; });
		auto* bezelLabel = ownRow(4, QStringLiteral("Bezel gap"), bezel,
		                          QStringLiteral("Gap between the pictures of two neighbouring screens (both bezels together)."));
		auto* side = boundSpin(0, 89, 1, 1, QStringLiteral("°"), [](Profile& p) -> double& { return p.geometry.sideAngle; });
		auto* sideLabel = ownRow(5, QStringLiteral("Side screen angle"), side,
		                         QStringLiteral("How far the side screens are turned towards you. 0 = all three in one line."));
		auto* radius = boundSpin(0, 10000, 10, 0, QStringLiteral("cm"), [](Profile& p) -> double& { return p.geometry.curveRadius; });
		auto* radiusLabel = ownRow(6, QStringLiteral("Curve radius"), radius,
		                           QStringLiteral("From the monitor's spec: 1000R = 100 cm, 1500R = 150 cm, 1800R = 180 cm."));
		auto* fovType = boundCombo({{QStringLiteral("Horizontal, one screen"), static_cast<int>(FovType::Horizontal)},
		                            {QStringLiteral("Horizontal, across all three screens"), static_cast<int>(FovType::HorizontalTotal)},
		                            {QStringLiteral("Vertical"), static_cast<int>(FovType::Vertical)}},
		                           [](Profile& p) { return static_cast<int>(p.geometry.fovType); },
		                           [](Profile& p, int v2) { p.geometry.fovType = static_cast<FovType>(v2); });
		addRow(grid, 7, QStringLiteral("Game FOV is"), fovType);
		addRow(grid, 8, QStringLiteral("In-game FOV"),
		       boundSpin(0, 179, 1, 1, QStringLiteral("°"), [](Profile& p) -> double& { return p.geometry.gameFov; }));
		v->addLayout(grid);
		auto* fovInfo = new QLabel();
		fovInfo->setWordWrap(true);
		v->addWidget(fovInfo);
		auto* coverInfo = mutedLabel(QString());
		coverInfo->setWordWrap(true);
		v->addWidget(coverInfo);
		derived_.push_back([this, fovInfo, coverInfo, widthLabel, bezel, bezelLabel, side, sideLabel, radius, radiusLabel] {
			const GeometrySettings& g = prof().geometry;
			const bool triple = g.layout == ScreenLayout::Triple, curved = g.layout == ScreenLayout::Curved;
			for (QWidget* w : {static_cast<QWidget*>(bezel), static_cast<QWidget*>(bezelLabel), static_cast<QWidget*>(side),
			                   static_cast<QWidget*>(sideLabel)})
				w->setVisible(triple);
			radius->setVisible(curved);
			radiusLabel->setVisible(curved);
			widthLabel->setText(triple ? QStringLiteral("Width of one screen")
			                           : curved ? QStringLiteral("Width, edge to edge") : QStringLiteral("Screen width"));
			const ScreenView sv = screenView(g);
			const QString kind = g.fovType == FovType::Vertical ? QStringLiteral("vertical")
			                     : g.fovType == FovType::HorizontalTotal && triple ? QStringLiteral("horizontal (all three screens)")
			                                                                        : QStringLiteral("horizontal");
			if (sv.coverage > 0) {
				QString c = QStringLiteral("Your screens cover %1° of your view horizontally.").arg(sv.coverage, 0, 'f', 0);
				if (triple && g.fovType == FovType::Horizontal)
					c += QStringLiteral(" In the game's triple-screen settings use a side angle of %1°, a bezel of %2 cm and the "
					                    "%3° FOV per screen above.")
					         .arg(g.sideAngle, 0, 'f', 0)
					         .arg(g.bezel, 0, 'f', 1)
					         .arg(sv.correctFov, 0, 'f', 1);
				else if (triple && g.fovType == FovType::HorizontalTotal && g.sideAngle > 0)
					c += QStringLiteral(" One wide image on angled side screens is only life size in the middle; the side "
					                    "screens look stretched. Use the game's triple-screen mode if it has one.");
				else if (curved)
					c += QStringLiteral(" On a curved screen the game image is life size in the middle and slightly "
					                    "compressed towards the edges.");
				coverInfo->setText(c);
			} else {
				coverInfo->setText(QString());
			}
			if (sv.gameDistance <= 0 || sv.correctFov <= 0) {
				fovInfo->setStyleSheet(colorCss(kMuted));
				fovInfo->setText(g.fovType == FovType::Vertical && !(g.screenHeight > 0)
				                     ? QStringLiteral("A vertical FOV needs the screen height.")
				                     : QStringLiteral("Enter the screen size, distance and in-game FOV to compare the game's "
				                                      "FOV with the physically correct one."));
				return;
			}
			const bool ok = std::fabs(sv.scale - 1.0) < 0.1;
			fovInfo->setStyleSheet(colorCss(ok ? kOk : kWarn));
			fovInfo->setText(QStringLiteral("Physically correct %1 FOV: %2°. The game renders as if you sat %3 cm "
			                                "from the screen (you sit at %4 cm): on-screen motion is %5x life size%6")
			                     .arg(kind)
			                     .arg(sv.correctFov, 0, 'f', 1)
			                     .arg(sv.gameDistance, 0, 'f', 0)
			                     .arg(g.eyeDistance, 0, 'f', 0)
			                     .arg(sv.scale, 0, 'f', 2)
			                     .arg(ok ? QStringLiteral(" - good.")
			                             : QStringLiteral(". Set the game FOV to the correct value, or compensate with the factors on the Axes page.")));
		});
		rightCol->addWidget(card);
	}
	{ // mixing
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("Translation → rotation mixing"), &v,
		                        QStringLiteral("For games that only accept head rotation: the eye's sideways and vertical movement "
		                                       "is turned into a little yaw and pitch, yaw −= atan(dₓ / D), "
		                                       "pitch −= atan(dᵧ / D), with D from the screen size and game FOV."));
		v->addWidget(boundCheck(QStringLiteral("Mix sideways / vertical eye movement into yaw / pitch"),
		                        [](Profile& p) -> bool& { return p.geometry.mixEnabled; }));
		auto* grid = new QGridLayout();
		grid->setHorizontalSpacing(12);
		grid->setVerticalSpacing(8);
		addRow(grid, 0, QStringLiteral("Sideways → yaw"),
		       boundSpin(-kFactorLimit, kFactorLimit, 0.05, 2, QStringLiteral("x"), [](Profile& p) -> double& { return p.geometry.mixYaw; }));
		addRow(grid, 1, QStringLiteral("Vertical → pitch"),
		       boundSpin(-kFactorLimit, kFactorLimit, 0.05, 2, QStringLiteral("x"), [](Profile& p) -> double& { return p.geometry.mixPitch; }));
		v->addLayout(grid);
		auto* mixInfo = mutedLabel(QString());
		v->addWidget(mixInfo);
		derived_.push_back([this, mixInfo] {
			const GeometrySettings& g = prof().geometry;
			const double dg = screenView(g).gameDistance;
			if (dg <= 0) mixInfo->setText(QStringLiteral("Needs the screen size and the in-game FOV above."));
			else mixInfo->setText(QStringLiteral("D = %1 cm: 1 cm of eye movement becomes %2°.").arg(dg, 0, 'f', 0).arg(std::atan(1.0 / dg) * kRadToDeg, 0, 'f', 2));
		});
		rightCol->addWidget(card);
	}
	{ // live
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("Live eye displacement"), &v);
		auto* d = new QLabel();
		d->setObjectName(QStringLiteral("value"));
		v->addWidget(d);
		live_.push_back([d](const EngineSnapshot& s) {
			const Vec3 e = s.model.eyeDisplacement;
			d->setText(QStringLiteral("right %1 mm   up %2 mm   forward %3 mm").arg(e.x * 1000, 0, 'f', 1).arg(e.y * 1000, 0, 'f', 1).arg(-e.z * 1000, 0, 'f', 1));
		});
		rightCol->addWidget(card);
	}
	rightCol->addStretch(1);
	return page;
}

// =================================================================== Outputs

QWidget* MainWindow::buildOutputs() {
	QVBoxLayout* body = nullptr;
	QWidget* page = makePage(QStringLiteral("Outputs"), QStringLiteral("How the game receives the head pose"),
	                         QStringLiteral("Any combination. A failing output is reported here and does not stop the others."), &body);
	const auto header = [this](QVBoxLayout* v, QCheckBox* check, OutputStatus EngineSnapshot::*member) {
		auto* row = new QHBoxLayout();
		auto* light = new Light();
		auto* msg = mutedLabel(QString());
		row->addWidget(light);
		row->addWidget(check);
		row->addWidget(msg, 1);
		v->addLayout(row);
		live_.push_back([light, msg, member](const EngineSnapshot& s) {
			const OutputStatus& st = s.*member;
			light->setState(lightOf(st));
			setCss(msg, colorCss(st.state == OutputState::Error ? kBad : kMuted));
			msg->setText(QString::fromStdString(st.message));
		});
	};

	{ // update rate
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("Update rate"), &v,
		                        QStringLiteral("How many times per second the telemetry is read and a pose is sent. Best at the "
		                                       "game's own physics or frame rate, e.g. 333 Hz for Assetto Corsa. Saved per profile."));
		auto* row = new QHBoxLayout();
		auto* rate = boundSpin(kMinUpdateRate, kMaxUpdateRate, 1, 0, QStringLiteral("Hz"),
		                       [](Profile& pr) -> double& { return pr.updateRate; });
		rate->setFixedWidth(140);
		row->addWidget(rate);
		auto* measured = mutedLabel(QString());
		row->addWidget(measured, 1);
		v->addLayout(row);
		live_.push_back([measured](const EngineSnapshot& s) {
			measured->setText(QStringLiteral("measured %1 Hz").arg(s.tickRate, 0, 'f', 0));
		});
		body->addWidget(card);
	}

	{ // FreeTrack + TrackIR
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("FreeTrack 2.0 and TrackIR-compatible"), &v,
		                        QStringLiteral("Both use the same shared memory. A game finds the tracker through a registry entry "
		                                       "pointing at the client files next to this program."));
		header(v, boundCheck(QStringLiteral("FreeTrack 2.0"), [](Profile& p) -> bool& { return p.outputs.freetrack; }), &EngineSnapshot::freetrack);
		auto* tirCheck = boundCheck(QStringLiteral("TrackIR-compatible interface (NPClient)"),
		                            [](Profile& p) -> bool& { return p.outputs.trackir; });
		auto* tirProcess = boundCheck(QStringLiteral("Also start a TrackIR.exe stand-in (only for games that look for that process)"),
		                              [](Profile& p) -> bool& { return p.outputs.trackirProcess; });
#ifndef OVRMC_HAVE_NPCLIENT
		tirCheck->setEnabled(false);
		tirCheck->setToolTip(QStringLiteral("This build does not include the TrackIR client pieces (OVRMC_BUILD_NPCLIENT=OFF)."));
#endif
		header(v, tirCheck, &EngineSnapshot::trackir);
		v->addWidget(tirProcess);
		{ // per-game keys: none shipped; the user may fetch opentrack's list
			auto* row = new QHBoxLayout();
			row->setSpacing(10);
			auto* state = mutedLabel(QString());
			state->setWordWrap(true);
			auto* fetch = button(QStringLiteral("Get the game list from opentrack…"));
			auto* drop = button(QStringLiteral("Remove it"));
			row->addWidget(state, 1);
			row->addWidget(fetch);
			row->addWidget(drop);
			v->addLayout(row);
			const auto refresh = [state, drop] {
				std::error_code ec;
				const bool have = std::filesystem::exists(userGameListPath(), ec);
				state->setText(have ? QStringLiteral("Game list: yours, fetched from opentrack. Games that expect a per-game key get it.")
				                    : QStringLiteral("Game list: none. Games are served key-free, which most accept. A few (for example rFactor 2, "
				                                     "Project CARS 2, DCS, Elite Dangerous) expect a per-game key; this program ships none."));
				drop->setVisible(have);
			};
			loaders_.push_back(refresh);
			connect(fetch, &QPushButton::clicked, this, [this, refresh] {
				fetchGameList();
				refresh();
			});
			connect(drop, &QPushButton::clicked, this, [this, refresh] {
				removeGameList();
				refresh();
			});
#ifndef OVRMC_HAVE_NPCLIENT
			tirProcess->setEnabled(false);
			fetch->setEnabled(false);
#endif
		}
		auto* game = mutedLabel(QString());
		v->addWidget(game);
		live_.push_back([game](const EngineSnapshot& s) {
			game->setText(s.gameId != 0 ? QStringLiteral("Game connected through the TrackIR-compatible interface: id %2 %1").arg(QString::fromStdString(s.gameName)).arg(s.gameId)
			                            : QString());
			game->setVisible(s.gameId != 0);
		});
		auto* line = new QFrame();
		line->setFixedHeight(1);
		line->setStyleSheet(QStringLiteral("background: #333c49;"));
		v->addWidget(line);
		auto* regRow = new QHBoxLayout();
		regRow->setSpacing(10);
		regRow->addWidget(new QLabel(QStringLiteral("Register client files")));
		auto* mode = new QComboBox();
		mode->addItem(QStringLiteral("Never (I register myself)"), 0);
		mode->addItem(QStringLiteral("Only while outputs run (restore afterwards)"), 1);
		mode->addItem(QStringLiteral("Permanently"), 2);
		mode->setMinimumWidth(310);
		regRow->addWidget(mode);
		auto* regFt = new QCheckBox(QStringLiteral("FreeTrack"));
		auto* regNp = new QCheckBox(QStringLiteral("TrackIR-compatible"));
		regRow->addWidget(regFt);
		regRow->addWidget(regNp);
		regRow->addStretch(1);
		v->addLayout(regRow);
		auto* regButtons = new QHBoxLayout();
		regButtons->setSpacing(10);
		auto* regNow = button(QStringLiteral("Register now"));
		auto* unreg = button(QStringLiteral("Unregister / restore previous"));
		regButtons->addWidget(regNow);
		regButtons->addWidget(unreg);
		regButtons->addStretch(1);
		v->addLayout(regButtons);
		registrationStatus_ = new QLabel();
		registrationStatus_->setWordWrap(true);
		registrationStatus_->setTextFormat(Qt::RichText);
		v->addWidget(registrationStatus_);
		loaders_.push_back([this, mode, regFt, regNp] {
			mode->setCurrentIndex(static_cast<int>(settings_.registration));
			regFt->setChecked(settings_.registerFreetrack);
			regNp->setChecked(settings_.registerNpclient);
		});
		connect(mode, &QComboBox::currentIndexChanged, this, [this](int i) {
			if (loading_) return;
			settings_.registration = static_cast<RegistrationMode>(i);
			scheduleSave();
		});
		connect(regFt, &QCheckBox::toggled, this, [this](bool on) {
			if (loading_) return;
			settings_.registerFreetrack = on;
			scheduleSave();
		});
		connect(regNp, &QCheckBox::toggled, this, [this](bool on) {
			if (loading_) return;
			settings_.registerNpclient = on;
			scheduleSave();
		});
		regNow->setEnabled(!options_.sandbox);
		unreg->setEnabled(!options_.sandbox);
		connect(regNow, &QPushButton::clicked, this, [this] { registerClients(); });
		connect(unreg, &QPushButton::clicked, this, [this] { unregisterClients(); });
		body->addWidget(card);
	}

	auto* columns = new QHBoxLayout();
	columns->setSpacing(14);
	{ // vJoy
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("vJoy virtual joystick"), &v);
		header(v, boundCheck(QStringLiteral("vJoy"), [](Profile& p) -> bool& { return p.outputs.vjoy; }), &EngineSnapshot::vjoy);
		auto* grid = new QGridLayout();
		grid->setHorizontalSpacing(12);
		grid->setVerticalSpacing(8);
		auto* dev = new QSpinBox();
		dev->setRange(1, 16);
		loaders_.push_back([this, dev] { dev->setValue(prof().outputs.vjoyDevice); });
		connect(dev, &QSpinBox::valueChanged, this, [this](int n) {
			if (loading_) return;
			prof().outputs.vjoyDevice = n;
			changed();
		});
		auto* devStatus = mutedLabel(QString());
		grid->addWidget(new QLabel(QStringLiteral("Device")), 0, 0);
		grid->addWidget(dev, 0, 1);
		grid->addWidget(devStatus, 0, 2, 1, 2);
		derived_.push_back([this, devStatus] {
			if (!vjoyProbe_) {
				devStatus->setText(QStringLiteral("vJoy is not installed"));
				return;
			}
			// status queries only; the device is acquired when the outputs start
			const int st = vjoyProbe_->enabled() ? vjoyProbe_->status(static_cast<unsigned>(prof().outputs.vjoyDevice)) : kVjoyUnknown;
			devStatus->setText(QStringLiteral("device %1 is %2").arg(prof().outputs.vjoyDevice).arg(QString::fromLatin1(vjoyStatusText(st))));
		});
		const std::vector<std::pair<QString, int>> ranges{{QStringLiteral("±180°"), 180}, {QStringLiteral("±90°"), 90},
		                                                  {QStringLiteral("±45°"), 45},   {QStringLiteral("±30°"), 30},
		                                                  {QStringLiteral("±20°"), 20},   {QStringLiteral("±10°"), 10}};
		const std::vector<std::pair<QString, int>> tranges{{QStringLiteral("±50 cm"), 50}, {QStringLiteral("±25 cm"), 25},
		                                                   {QStringLiteral("±10 cm"), 10}, {QStringLiteral("±5 cm"), 5}};
		grid->addWidget(new QLabel(QStringLiteral("Rotation range")), 1, 0);
		grid->addWidget(boundCombo(ranges, [](Profile& p) { return static_cast<int>(std::lround(p.outputs.vjoyRotationRange)); },
		                           [](Profile& p, int x) { p.outputs.vjoyRotationRange = x; }),
		                1, 1);
		grid->addWidget(new QLabel(QStringLiteral("Translation range")), 1, 2);
		grid->addWidget(boundCombo(tranges, [](Profile& p) { return static_cast<int>(std::lround(p.outputs.vjoyTranslationRange)); },
		                           [](Profile& p, int x) { p.outputs.vjoyTranslationRange = x; }),
		                1, 3);
		v->addLayout(grid);
		v->addWidget(mutedLabel(QStringLiteral("Axis map (full deflection = the range above; smaller range = finer resolution):")));
		auto* map = new QGridLayout();
		map->setHorizontalSpacing(10);
		map->setVerticalSpacing(6);
		std::vector<std::pair<QString, int>> targets{{QStringLiteral("none"), -1}};
		for (int i = 0; i < 6; ++i) targets.emplace_back(QString::fromLatin1(vjoyAxisName(i)), i);
		for (int i = 0; i < 6; ++i) {
			map->addWidget(new QLabel(QString::fromLatin1(axisName(i)) + QStringLiteral(" →")), i / 3, (i % 3) * 2);
			map->addWidget(boundCombo(targets, [i](Profile& p) { return p.outputs.vjoyAxis[static_cast<size_t>(i)]; },
			                          [i](Profile& p, int x) { p.outputs.vjoyAxis[static_cast<size_t>(i)] = x; }),
			               i / 3, (i % 3) * 2 + 1);
		}
		v->addLayout(map);
		v->addStretch(1);
		columns->addWidget(card, 3);
	}
	{ // UDP
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("UDP (opentrack format)"), &v,
		                        QStringLiteral("Six doubles x, y, z (cm), yaw, pitch, roll (°) per packet - what opentrack's "
		                                       "\"UDP over network\" input and several games accept."));
		header(v, boundCheck(QStringLiteral("UDP"), [](Profile& p) -> bool& { return p.outputs.udp; }), &EngineSnapshot::udp);
		auto* grid = new QGridLayout();
		grid->setHorizontalSpacing(12);
		grid->setVerticalSpacing(8);
		auto* host = new QLineEdit();
		loaders_.push_back([this, host] { host->setText(QString::fromStdString(prof().outputs.udpHost)); });
		connect(host, &QLineEdit::editingFinished, this, [this, host] {
			if (loading_ || host->text().trimmed().isEmpty()) return;
			prof().outputs.udpHost = host->text().trimmed().toStdString();
			changed();
		});
		auto* port = new QSpinBox();
		port->setRange(1, 65535);
		loaders_.push_back([this, port] { port->setValue(prof().outputs.udpPort); });
		connect(port, &QSpinBox::valueChanged, this, [this](int n) {
			if (loading_) return;
			prof().outputs.udpPort = n;
			changed();
		});
		addRow(grid, 0, QStringLiteral("Host"), host);
		addRow(grid, 1, QStringLiteral("Port"), port);
		v->addLayout(grid);
		v->addStretch(1);
		columns->addWidget(card, 2);
	}
	body->addLayout(columns);
	body->addStretch(1);
	return page;
}

// =================================================================== Test

QWidget* MainWindow::buildTest() {
	QVBoxLayout* body = nullptr;
	QWidget* page = makePage(QStringLiteral("Test"), QStringLiteral("Test signal generator"),
	                         QStringLiteral("Replaces the telemetry with a synthetic movement on one axis, after a countdown that "
	                                        "gives you time to switch to the game."),
	                         &body);
	auto* columns = new QHBoxLayout();
	columns->setSpacing(14);
	QVBoxLayout* v = nullptr;
	QFrame* card = makeCard(QStringLiteral("Signal"), &v);
	auto* grid = new QGridLayout();
	grid->setHorizontalSpacing(12);
	grid->setVerticalSpacing(8);
	auto* target = new QComboBox();
	target->addItem(QStringLiteral("Rig motion (through the whole model)"), 0);
	target->addItem(QStringLiteral("Output axis (for binding vJoy axes in a game)"), 1);
	auto* axis = new QComboBox();
	auto* shape = new QComboBox();
	shape->addItem(QStringLiteral("Pulse: +A, 0, −A, 0"), 0);
	shape->addItem(QStringLiteral("Sine sweep"), 1);
	auto* amplitude = new QDoubleSpinBox();
	amplitude->setRange(0.1, 500);
	amplitude->setDecimals(1);
	auto* period = new QDoubleSpinBox();
	period->setRange(0.2, 60);
	period->setDecimals(1);
	period->setSuffix(QStringLiteral(" s"));
	auto* countdown = new QDoubleSpinBox();
	countdown->setRange(0, 60);
	countdown->setDecimals(0);
	countdown->setSuffix(QStringLiteral(" s"));
	auto* duration = new QDoubleSpinBox();
	duration->setRange(0, 3600);
	duration->setDecimals(0);
	duration->setSuffix(QStringLiteral(" s"));
	duration->setSpecialValueText(QStringLiteral("until stopped"));
	addRow(grid, 0, QStringLiteral("Drive"), target);
	addRow(grid, 1, QStringLiteral("Axis"), axis);
	addRow(grid, 2, QStringLiteral("Shape"), shape);
	addRow(grid, 3, QStringLiteral("Amplitude"), amplitude);
	addRow(grid, 4, QStringLiteral("Period"), period);
	addRow(grid, 5, QStringLiteral("Countdown"), countdown);
	addRow(grid, 6, QStringLiteral("Duration"), duration);
	v->addLayout(grid);
	auto* row = new QHBoxLayout();
	auto* start = button(QStringLiteral("Start test signal"), true);
	start->setMinimumHeight(38);
	auto* stop = button(QStringLiteral("Stop"));
	stop->setMinimumHeight(38);
	row->addWidget(start);
	row->addWidget(stop);
	row->addStretch(1);
	v->addLayout(row);
	v->addStretch(1);
	columns->addWidget(card, 1);

	QVBoxLayout* sv = nullptr;
	QFrame* state = makeCard(QStringLiteral("Now"), &sv);
	auto* big = new QLabel(QStringLiteral("idle"));
	big->setObjectName(QStringLiteral("big"));
	sv->addWidget(big);
	auto* hint = mutedLabel(QString());
	sv->addWidget(hint);
	sv->addStretch(1);
	columns->addWidget(state, 1);
	body->addLayout(columns);
	body->addStretch(1);

	const auto fillAxes = [this, target, axis, amplitude, hint] {
		const bool output = target->currentData().toInt() == 1;
		axis->clear();
		if (output) {
			for (int i = 0; i < 6; ++i) axis->addItem(QString::fromLatin1(kAxisLong[i]), i);
			axis->setCurrentIndex(std::clamp(testSignal_.axis, 0, 5));
			hint->setText(QStringLiteral("Output-axis pulse: all other axes are held at zero, so a game's \"move the axis you want "
			                             "to bind\" prompt sees exactly one axis. Start the outputs first (Home page), open the "
			                             "game's control binding, click the function to bind, then start the pulse here - the "
			                             "countdown gives you time to switch back."));
		} else {
			for (int i = 0; i < 6; ++i) axis->addItem(QString::fromLatin1(kDofNames[i]), i);
			axis->setCurrentIndex(std::clamp(testSignal_.axis, 0, 5));
			hint->setText(QStringLiteral("Rig motion: a pretend rig movement goes through geometry, factors, smoothing and curves, so "
			                             "you see on screen what the game would do - without moving the rig. Amplitude is in the "
			                             "telemetry's units: mm for sway / surge / heave, degrees for yaw / roll / pitch."));
		}
		const bool linear = !output && axis->currentData().toInt() < 3;
		amplitude->setSuffix(output ? (axis->currentData().toInt() < 3 ? QStringLiteral(" cm") : QStringLiteral(" °"))
		                            : (linear ? QStringLiteral(" mm") : QStringLiteral(" °")));
	};
	testSignal_.axis = kPitch;
	target->setCurrentIndex(0);
	shape->setCurrentIndex(0);
	amplitude->setValue(testSignal_.amplitude);
	period->setValue(testSignal_.period);
	countdown->setValue(testSignal_.countdown);
	duration->setValue(testSignal_.duration);
	fillAxes();
	connect(target, &QComboBox::currentIndexChanged, this, [this, fillAxes, amplitude, target](int) {
		testSignal_.axis = target->currentData().toInt() == 1 ? static_cast<int>(kYawAxis) : static_cast<int>(kPitch);
		fillAxes();
		amplitude->setValue(target->currentData().toInt() == 1 ? 20.0 : 5.0);
	});
	connect(axis, &QComboBox::currentIndexChanged, this, [this, axis, target, amplitude](int) {
		if (axis->currentIndex() < 0) return;
		testSignal_.axis = axis->currentData().toInt();
		const bool output = target->currentData().toInt() == 1;
		const bool linear = testSignal_.axis < 3;
		amplitude->setSuffix(output ? (linear ? QStringLiteral(" cm") : QStringLiteral(" °")) : (linear ? QStringLiteral(" mm") : QStringLiteral(" °")));
	});
	connect(start, &QPushButton::clicked, this, [this, target, axis, shape, amplitude, period, countdown, duration] {
		testSignal_.target = target->currentData().toInt() == 1 ? TestSignal::Target::Output : TestSignal::Target::Rig;
		testSignal_.axis = axis->currentData().toInt();
		testSignal_.shape = shape->currentData().toInt() == 1 ? TestSignal::Shape::Sine : TestSignal::Shape::Pulse;
		testSignal_.amplitude = amplitude->value();
		testSignal_.period = period->value();
		testSignal_.countdown = countdown->value();
		testSignal_.duration = duration->value();
		startTestSignal(testSignal_);
	});
	connect(stop, &QPushButton::clicked, this, [this] { engine_->stopTest(); });
	live_.push_back([big](const EngineSnapshot& s) {
		if (!s.testActive) {
			setCss(big, colorCss(kMuted));
			big->setText(QStringLiteral("idle"));
		} else if (s.testCountdown > 0) {
			setCss(big, colorCss(kWarn));
			big->setText(QStringLiteral("starts in %1").arg(std::ceil(s.testCountdown), 0, 'f', 0));
		} else {
			setCss(big, colorCss(kOk));
			big->setText(QStringLiteral("%1").arg(s.testValue, 0, 'f', 1));
		}
	});
	return page;
}

// =================================================================== Options

QWidget* MainWindow::buildOptions() {
	QVBoxLayout* body = nullptr;
	QWidget* page = makePage(QStringLiteral("Options"), QStringLiteral("Start-up and hotkeys"), QString(), &body);
	{
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("Start-up"), &v);
		auto* minimized = new QCheckBox(QStringLiteral("Start minimised to the tray"));
		auto* autostart = new QCheckBox(QStringLiteral("Start the outputs when the program starts"));
		v->addWidget(minimized);
		v->addWidget(autostart);
		v->addWidget(mutedLabel(QStringLiteral("Command line: --start, --minimized, --profile <name>, --selftest [seconds], --screenshot <dir>.")));
		loaders_.push_back([this, minimized, autostart] {
			minimized->setChecked(settings_.startMinimized);
			autostart->setChecked(settings_.autoStart);
		});
		connect(minimized, &QCheckBox::toggled, this, [this](bool on) {
			if (loading_) return;
			settings_.startMinimized = on;
			scheduleSave();
		});
		connect(autostart, &QCheckBox::toggled, this, [this](bool on) {
			if (loading_) return;
			settings_.autoStart = on;
			scheduleSave();
		});
		body->addWidget(card);
	}
	{
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("Global hotkeys"), &v,
		                        QStringLiteral("Work while the game has the focus. Write them like CTRL+ALT+C, SHIFT+F9, CTRL+NUM5; "
		                                       "NONE switches a hotkey off."));
		auto* grid = new QGridLayout();
		grid->setHorizontalSpacing(12);
		grid->setVerticalSpacing(8);
		auto* centre = new QLineEdit();
		auto* toggle = new QLineEdit();
		auto* gainUp = new QLineEdit();
		auto* gainDown = new QLineEdit();
		for (QLineEdit* e : {centre, toggle, gainUp, gainDown}) e->setMaximumWidth(240);
		addRow(grid, 0, QStringLiteral("Centre"), centre, QStringLiteral("take the current pose as neutral"));
		addRow(grid, 1, QStringLiteral("Enable / disable"), toggle, QStringLiteral("pause: send the neutral pose"));
		addRow(grid, 2, QStringLiteral("Master gain +"), gainUp, QStringLiteral("more compensation, 5 % per press"));
		addRow(grid, 3, QStringLiteral("Master gain -"), gainDown, QStringLiteral("less compensation, 5 % per press"));
		v->addLayout(grid);
		auto* apply = button(QStringLiteral("Apply hotkeys"));
		v->addWidget(apply, 0, Qt::AlignLeft);
		hotkeyStatus_ = new QLabel();
		hotkeyStatus_->setWordWrap(true);
		v->addWidget(hotkeyStatus_);
		if (options_.sandbox) hotkeyStatus_->setText(QStringLiteral("(review mode: hotkeys are not registered)"));
		loaders_.push_back([this, centre, toggle, gainUp, gainDown] {
			centre->setText(QString::fromStdString(settings_.hotkeyCentre));
			toggle->setText(QString::fromStdString(settings_.hotkeyToggle));
			gainUp->setText(QString::fromStdString(settings_.hotkeyGainUp));
			gainDown->setText(QString::fromStdString(settings_.hotkeyGainDown));
		});
		connect(apply, &QPushButton::clicked, this, [this, centre, toggle, gainUp, gainDown] {
			settings_.hotkeyCentre = centre->text().trimmed().toUpper().toStdString();
			settings_.hotkeyToggle = toggle->text().trimmed().toUpper().toStdString();
			settings_.hotkeyGainUp = gainUp->text().trimmed().toUpper().toStdString();
			settings_.hotkeyGainDown = gainDown->text().trimmed().toUpper().toStdString();
			applyHotkeys();
			reload();
			scheduleSave();
		});
		body->addWidget(card);
	}
	{
		QVBoxLayout* v = nullptr;
		QFrame* card = makeCard(QStringLiteral("About"), &v);
		v->addWidget(mutedLabel(QStringLiteral("Settings file: %1").arg(QString::fromStdWString(screenConfigPath().wstring()))));
		v->addWidget(mutedLabel(QStringLiteral("Mapping curves, the Accela and EWMA filters, the FreeTrack writer and client are ported "
		                                       "from opentrack (ISC licence); no game list is included. The TrackIR-compatible client is our "
		                                       "own. See THIRD-PARTY.md next to the program. Not affiliated with NaturalPoint, "
		                                       "Qubic System or the opentrack project.")));
		body->addWidget(card);
	}
	body->addStretch(1);
	return page;
}

} // namespace ovrmc::screen::ui
