#include "wizard_widget.h"

#include <QCloseEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QVBoxLayout>

namespace ovrmc::wizard {
namespace {

const QColor kBackground(0x12, 0x15, 0x1a);
const QColor kPanel(0x1c, 0x21, 0x29);
const QColor kPanelHover(0x26, 0x2e, 0x3a);
const QColor kBorder(0x33, 0x3c, 0x49);
const QColor kText(0xec, 0xee, 0xf1);
const QColor kMuted(0x9a, 0xa6, 0xb5);
const QColor kAccent(0x4d, 0xa3, 0xff);
const QColor kOk(0x5f, 0xd3, 0x8a);
const QColor kWarn(0xf2, 0xb8, 0x4b);
const QColor kBad(0xf2, 0x66, 0x5e);

QString qs(const std::string& s) { return QString::fromUtf8(s.c_str(), static_cast<qsizetype>(s.size())); }

QFont uiFont(int pixelSize, bool bold = false) {
	QFont f(QStringLiteral("Segoe UI"));
	f.setPixelSize(pixelSize);
	f.setBold(bold);
	return f;
}

QColor kindColor(Line::Kind kind) {
	switch (kind) {
	case Line::Ok: return kOk;
	case Line::Warn: return kWarn;
	case Line::Bad: return kBad;
	case Line::Pending: return kAccent;
	default: return kMuted;
	}
}

QString kindGlyph(Line::Kind kind) {
	switch (kind) {
	case Line::Ok: return QStringLiteral("✓");
	case Line::Warn: return QStringLiteral("!");
	case Line::Bad: return QStringLiteral("✕");
	case Line::Pending: return QStringLiteral("…");
	case Line::Bullet: return QStringLiteral("•");
	default: return QString();
	}
}

QString lineHtml(const Line& line) {
	const QString glyph = kindGlyph(line.kind);
	const QString text = qs(line.text).toHtmlEscaped();
	if (glyph.isEmpty()) return text;
	return QStringLiteral("<table cellspacing='0' cellpadding='0'><tr><td width='40' style='color:%1; font-weight:bold'>%2</td><td>%3</td></tr></table>")
		.arg(kindColor(line.kind).name(), glyph, text);
}

} // namespace

// Thin progress strip under the header.
class ProgressStrip : public QWidget {
public:
	explicit ProgressStrip(QWidget* parent) : QWidget(parent) { setFixedHeight(6); }
	void setValue(double v) {
		if (v == value_) return;
		value_ = v;
		update();
	}

protected:
	void paintEvent(QPaintEvent*) override {
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		p.setPen(Qt::NoPen);
		p.setBrush(kPanel);
		p.drawRoundedRect(rect(), 3, 3);
		if (value_ > 0) {
			p.setBrush(kAccent);
			p.drawRoundedRect(QRectF(0, 0, width() * qBound(0.0, value_, 1.0), height()), 3, 3);
		}
	}

private:
	double value_ = -1;
};

// Label, bar and value on one line.
class BarWidget : public QWidget {
public:
	explicit BarWidget(QWidget* parent) : QWidget(parent) { setFixedHeight(52); }
	void setBar(const Bar& bar) {
		bar_ = bar;
		update();
	}

protected:
	void paintEvent(QPaintEvent*) override {
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		const int labelWidth = 400, valueWidth = 150;
		p.setFont(uiFont(26));
		p.setPen(kText);
		p.drawText(QRect(0, 0, labelWidth, height()), Qt::AlignVCenter | Qt::AlignLeft, qs(bar_.label));
		const QRectF track(labelWidth, height() / 2.0 - 9, width() - labelWidth - valueWidth - 20, 18);
		p.setPen(Qt::NoPen);
		p.setBrush(kPanel);
		p.drawRoundedRect(track, 9, 9);
		const double f = qBound(0.0, bar_.fraction, 1.0);
		if (f > 0) {
			p.setBrush(bar_.done ? kOk : kAccent);
			p.drawRoundedRect(QRectF(track.left(), track.top(), qMax(18.0, track.width() * f), track.height()), 9, 9);
		}
		p.setPen(bar_.done ? kOk : kText);
		p.setFont(uiFont(26, true));
		p.drawText(QRect(width() - valueWidth, 0, valueWidth, height()), Qt::AlignVCenter | Qt::AlignRight,
		           (bar_.done ? QStringLiteral("✓ ") : QString()) + qs(bar_.value));
	}

private:
	Bar bar_;
};

// A big option: title, one explanatory sentence, optional on/off switch.
class ChoiceButton : public QPushButton {
public:
	explicit ChoiceButton(QWidget* parent) : QPushButton(parent) {
		setFocusPolicy(Qt::NoFocus);
		setCursor(Qt::PointingHandCursor);
		setAttribute(Qt::WA_Hover);
	}
	void setChoice(const Choice& choice) {
		choice_ = choice;
		setEnabled(choice.enabled);
		setFixedHeight(heightFor(choice));
		update();
	}

protected:
	void paintEvent(QPaintEvent*) override {
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		const bool hot = isEnabled() && (underMouse() || isDown());
		p.setPen(QPen(hot ? kAccent : kBorder, hot ? 3 : 1.5));
		p.setBrush(isDown() ? kBorder : (hot ? kPanelHover : kPanel));
		p.drawRoundedRect(QRectF(rect()).adjusted(2, 2, -2, -2), 14, 14);
		const int left = 28, right = choice_.toggle ? 130 : 28;
		const bool compact = choice_.compact;
		p.setOpacity(isEnabled() ? 1.0 : 0.45);
		p.setPen(kText);
		p.setFont(uiFont(compact ? 24 : 28, true));
		p.drawText(QRect(left, compact ? 6 : 12, width() - left - right, compact ? 34 : 40), Qt::AlignVCenter | Qt::AlignLeft, qs(choice_.title));
		p.setPen(kMuted);
		p.setFont(uiFont(compact ? 18 : 20));
		p.drawText(QRect(left, compact ? 40 : 54, width() - left - right, height() - (compact ? 44 : 62)),
		           Qt::AlignTop | Qt::AlignLeft | (compact ? Qt::TextSingleLine : Qt::TextWordWrap), qs(choice_.detail));
		if (choice_.toggle) {
			const QRectF track(width() - 106, height() / 2.0 - 18, 72, 36);
			p.setPen(Qt::NoPen);
			p.setBrush(choice_.checked ? kAccent : kBorder);
			p.drawRoundedRect(track, 18, 18);
			p.setBrush(kText);
			p.drawEllipse(QPointF(choice_.checked ? track.right() - 18 : track.left() + 18, track.center().y()), 13, 13);
		}
	}

private:
	static int heightFor(const Choice& choice) {
		if (choice.compact) return 66;
		// one detail line holds roughly 105 characters at this width
		const int lines = choice.detail.empty() ? 0 : 1 + static_cast<int>(choice.detail.size()) / 105;
		return 64 + lines * 28 + 8;
	}
	Choice choice_;
};

// Small on/off button; several sit in one row.
class ChipButton : public QPushButton {
public:
	explicit ChipButton(QWidget* parent) : QPushButton(parent) {
		setFocusPolicy(Qt::NoFocus);
		setCursor(Qt::PointingHandCursor);
		setAttribute(Qt::WA_Hover);
		setFixedHeight(54);
		setFont(uiFont(20, true));
	}
	void setChip(const Chip& chip) {
		if (text() != qs(chip.label)) {
			setText(qs(chip.label));
			setMinimumWidth(fontMetrics().horizontalAdvance(text()) + 36);
		}
		on_ = chip.checked;
		setEnabled(chip.enabled);
		update();
	}

protected:
	void paintEvent(QPaintEvent*) override {
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		const bool hot = isEnabled() && (underMouse() || isDown());
		p.setOpacity(isEnabled() ? 1.0 : 0.45);
		p.setPen(QPen(hot || on_ ? kAccent : kBorder, hot ? 3 : 2));
		p.setBrush(on_ ? QColor(0x1f, 0x4f, 0x8f) : (hot ? kPanelHover : kPanel));
		p.drawRoundedRect(QRectF(rect()).adjusted(2, 2, -2, -2), 12, 12);
		p.setPen(on_ ? QColor(Qt::white) : kMuted);
		p.setFont(font());
		p.drawText(rect(), Qt::AlignCenter, text());
	}

private:
	bool on_ = false;
};

// Transparent layer on top of everything: the gaze cursor and its dwell progress ring.
class GazeLayer : public QWidget {
public:
	explicit GazeLayer(QWidget* parent) : QWidget(parent) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		setAttribute(Qt::WA_NoSystemBackground);
	}
	bool set(bool valid, const QPointF& position, double progress, bool muted) {
		if (valid == valid_ && (!valid || (position == position_ && progress == progress_ && muted == muted_))) return false;
		valid_ = valid;
		position_ = position;
		progress_ = progress;
		muted_ = muted;
		update();
		return true;
	}

protected:
	void paintEvent(QPaintEvent*) override {
		if (!valid_) return;
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		QColor ring = muted_ ? kMuted : kText;
		ring.setAlpha(muted_ ? 110 : 200);
		p.setPen(QPen(ring, 3));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(position_, 16, 16);
		p.setPen(Qt::NoPen);
		p.setBrush(ring);
		p.drawEllipse(position_, 3, 3);
		if (progress_ > 0) {
			p.setPen(QPen(kOk, 7, Qt::SolidLine, Qt::RoundCap));
			p.setBrush(Qt::NoBrush);
			const QRectF arc(position_.x() - 26, position_.y() - 26, 52, 52);
			p.drawArc(arc, 90 * 16, -static_cast<int>(360 * 16 * qBound(0.0, progress_, 1.0)));
		}
	}

private:
	bool valid_ = false, muted_ = false;
	QPointF position_;
	double progress_ = 0;
};

WizardWidget::WizardWidget(bool vrMode, QWidget* parent) : QWidget(parent), vrMode_(vrMode) {
	setFixedSize(kWidth, kHeight);
	setWindowTitle(QStringLiteral("OpenVR Motion Compensation - Setup"));
	setFocusPolicy(Qt::StrongFocus);
	setStyleSheet(QStringLiteral(
		"QLabel { color: #eceef1; background: transparent; }"
		"QPushButton#action { font-family: 'Segoe UI'; font-size: 26px; font-weight: 600; border-radius: 14px; padding: 16px 38px;"
		"  min-height: 40px; min-width: 150px; color: #eceef1; background: #262e3a; border: 2px solid #333c49; }"
		"QPushButton#action:hover { background: #303a48; border-color: #4da3ff; }"
		"QPushButton#action:pressed { background: #1c2129; }"
		"QPushButton#action:disabled { color: #5c6673; background: #1a1e25; border-color: #232a33; }"
		"QPushButton#action[primary=\"true\"] { background: #2f81f7; border-color: #2f81f7; color: white; }"
		"QPushButton#action[primary=\"true\"]:hover { background: #4d95f9; border-color: #a5cdff; }"
		"QPushButton#action[primary=\"true\"]:pressed { background: #1f6ad8; }"
		"QPushButton#action[primary=\"true\"]:disabled { background: #1d2b40; border-color: #1d2b40; color: #5c6673; }"
		"QPushButton#step { font-family: 'Segoe UI'; font-size: 30px; font-weight: 700; border-radius: 12px; min-width: 64px; max-width: 64px;"
		"  min-height: 48px; max-height: 48px; color: #eceef1; background: #262e3a; border: 2px solid #333c49; }"
		"QPushButton#step:hover { background: #303a48; border-color: #4da3ff; }"
		"QPushButton#step:pressed { background: #1c2129; }"
		"QPushButton#step:disabled { color: #5c6673; background: #1a1e25; border-color: #232a33; }"
		"QPushButton#link { font-family: 'Segoe UI'; font-size: 20px; color: #9aa6b5; background: transparent; border: 1px solid #333c49;"
		"  border-radius: 10px; padding: 10px 20px; }"
		"QPushButton#link:hover { color: #eceef1; border-color: #4da3ff; }"));

	auto* root = new QVBoxLayout(this);
	root->setContentsMargins(64, 44, 64, 40);
	root->setSpacing(0);

	step_ = new QLabel(this);
	step_->setFont(uiFont(20, true));
	step_->setStyleSheet(QStringLiteral("color: #4da3ff; letter-spacing: 2px;"));
	root->addWidget(step_);
	title_ = new QLabel(this);
	title_->setFont(uiFont(46, true));
	root->addWidget(title_);
	root->addSpacing(14);
	strip_ = new ProgressStrip(this);
	root->addWidget(strip_);
	root->addSpacing(22);

	content_ = new QWidget(this);
	contentLayout_ = new QVBoxLayout(content_);
	contentLayout_->setContentsMargins(0, 0, 0, 0);
	contentLayout_->setSpacing(12);
	root->addWidget(content_, 1);

	status_ = new QLabel(this);
	status_->setFont(uiFont(24));
	status_->setWordWrap(true);
	status_->setMinimumHeight(64);
	status_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	root->addWidget(status_);
	root->addSpacing(10);

	footer_ = new QWidget(this);
	footerLayout_ = new QHBoxLayout(footer_);
	footerLayout_->setContentsMargins(0, 0, 0, 0);
	footerLayout_->setSpacing(18);
	root->addWidget(footer_);

	gaze_ = new GazeLayer(this);
	gaze_->setGeometry(0, 0, kWidth, kHeight);
	gaze_->raise();
}

QString WizardWidget::shapeOf(const ViewModel& m) {
	QString shape = QStringLiteral("%1/%2/%3/%4/%5/%6/%7/%8/").arg(m.serial).arg(m.intro.size()).arg(m.lines.size()).arg(m.bars.size())
		.arg(m.choices.size()).arg(m.steppers.size()).arg(m.chips.size()).arg(m.big.empty() ? 0 : 1);
	for (const Button& b : m.buttons) shape += QString::number(b.id) + (b.primary ? QLatin1String("p,") : QLatin1String(","));
	return shape;
}

void WizardWidget::setModel(const ViewModel& model) {
	// Called 20 times a second. An unchanged page (the dashboard home page for hours) needs no new picture:
	// each one is a full render of the page and an upload to the headset.
	if (modelSet_ && model == model_) return;
	modelSet_ = true;
	const QString shape = shapeOf(model);
	if (shape != shape_) {
		shape_ = shape;
		rebuild(model);
	}
	refresh(model);
	model_ = model;
}

void WizardWidget::rebuild(const ViewModel& model) {
	// The old page goes away completely; widgets are deleted later so a click handler may still be running in one.
	while (QLayoutItem* item = contentLayout_->takeAt(0)) {
		if (QWidget* w = item->widget()) {
			w->hide();
			w->deleteLater();
		}
		delete item;
	}
	while (QLayoutItem* item = footerLayout_->takeAt(0)) {
		if (QWidget* w = item->widget()) {
			w->hide();
			w->deleteLater();
		}
		delete item;
	}
	introLabels_.clear();
	chipButtons_.clear();
	stepButtons_.clear();
	stepperBars_.clear();
	big_ = nullptr;
	lineLabels_.clear();
	barWidgets_.clear();
	choiceButtons_.clear();
	buttons_.clear();
	dwellTarget_ = nullptr;
	firedTarget_ = nullptr;
	dwellTime_ = 0;
	armDelay_ = 0.8; // a new page: give the eyes a moment before dwell can press anything

	for (size_t i = 0; i < model.intro.size(); ++i) {
		auto* label = new QLabel(content_);
		label->setFont(uiFont(28));
		label->setWordWrap(true);
		contentLayout_->addWidget(label);
		introLabels_.append(label);
	}
	if (!model.intro.empty()) contentLayout_->addSpacing(8);
	for (size_t i = 0; i < model.bars.size(); ++i) {
		auto* bar = new BarWidget(content_);
		contentLayout_->addWidget(bar);
		barWidgets_.append(bar);
	}
	for (size_t i = 0; i < model.choices.size(); ++i) {
		auto* button = new ChoiceButton(content_);
		const int id = model.choices[i].id;
		connect(button, &QPushButton::clicked, this, [this, id] {
			if (onCommand) onCommand(id);
		});
		button->installEventFilter(this);
		contentLayout_->addWidget(button);
		choiceButtons_.append(button);
	}
	if (!model.big.empty()) { // countdown digit
		big_ = new QLabel(content_);
		big_->setFont(uiFont(220, true));
		big_->setAlignment(Qt::AlignCenter);
		big_->setStyleSheet(QStringLiteral("color: #4da3ff;"));
		contentLayout_->addWidget(big_, 1);
	}
	for (size_t i = 0; i < model.steppers.size(); ++i) {
		auto* row = new QWidget(content_);
		auto* layout = new QHBoxLayout(row);
		layout->setContentsMargins(0, 0, 0, 0);
		layout->setSpacing(16);
		auto* bar = new BarWidget(row);
		auto step = [&](const QString& text, int id) {
			auto* button = new QPushButton(text, row);
			button->setObjectName(QStringLiteral("step"));
			button->setFocusPolicy(Qt::NoFocus);
			button->setProperty("dwell", 1.0);
			connect(button, &QPushButton::clicked, this, [this, id] {
				if (onCommand) onCommand(id);
			});
			button->installEventFilter(this);
			stepButtons_.append(button);
			return button;
		};
		layout->addWidget(bar, 1);
		layout->addWidget(step(QStringLiteral("\u2212"), model.steppers[i].minusId));
		layout->addWidget(step(QStringLiteral("+"), model.steppers[i].plusId));
		contentLayout_->addWidget(row);
		stepperBars_.append(bar);
	}
	if (!model.chips.empty()) {
		auto* row = new QWidget(content_);
		auto* layout = new QHBoxLayout(row);
		layout->setContentsMargins(0, 0, 0, 0);
		layout->setSpacing(10);
		for (const Chip& chip : model.chips) {
			auto* button = new ChipButton(row);
			button->setProperty("dwell", 1.0);
			const int id = chip.id;
			connect(button, &QPushButton::clicked, this, [this, id] {
				if (onCommand) onCommand(id);
			});
			button->installEventFilter(this);
			layout->addWidget(button);
			chipButtons_.append(button);
		}
		layout->addStretch(1);
		contentLayout_->addWidget(row);
	}
	for (size_t i = 0; i < model.lines.size(); ++i) {
		auto* label = new QLabel(content_);
		label->setFont(uiFont(24));
		label->setWordWrap(true);
		label->setTextFormat(Qt::RichText);
		contentLayout_->addWidget(label);
		lineLabels_.append(label);
	}
	if (model.big.empty()) contentLayout_->addStretch(1);

	if (vrMode_ && model.page != Page::Home && model.page != Page::Filters) {
		auto* recenter = new QPushButton(QStringLiteral("Re-centre panel"), footer_);
		recenter->setObjectName(QStringLiteral("link"));
		recenter->setFocusPolicy(Qt::NoFocus);
		recenter->setProperty("dwell", 1.5);
		connect(recenter, &QPushButton::clicked, this, [this] {
			if (onRecenter) onRecenter();
		});
		recenter->installEventFilter(this);
		footerLayout_->addWidget(recenter);
	}
	footerLayout_->addStretch(1);
	for (const Button& b : model.buttons) {
		auto* button = new QPushButton(footer_);
		button->setObjectName(QStringLiteral("action"));
		button->setProperty("primary", b.primary);
		button->setProperty("commandId", b.id);
		button->setFocusPolicy(Qt::NoFocus);
		button->setCursor(Qt::PointingHandCursor);
		const int id = b.id;
		connect(button, &QPushButton::clicked, this, [this, id] {
			if (onCommand) onCommand(id);
		});
		button->installEventFilter(this);
		footerLayout_->addWidget(button);
		buttons_.append(button);
	}
	gaze_->raise();
	dirty_ = true;
}

void WizardWidget::refresh(const ViewModel& m) {
	const QString step = m.step > 0 && m.page != Page::Problem ? QStringLiteral("STEP %1 OF %2").arg(m.step).arg(m.stepCount) : QStringLiteral(" ");
	if (step_->text() != step) step_->setText(step);
	if (title_->text() != qs(m.title)) title_->setText(qs(m.title));
	strip_->setValue(m.progress >= 0 ? m.progress : (m.step > 0 && m.stepCount > 0 ? static_cast<double>(m.step - 1) / m.stepCount : 0.0));
	for (qsizetype i = 0; i < introLabels_.size(); ++i) {
		const QString t = qs(m.intro[static_cast<size_t>(i)]);
		if (introLabels_[i]->text() != t) introLabels_[i]->setText(t);
	}
	for (qsizetype i = 0; i < lineLabels_.size(); ++i) {
		const QString t = lineHtml(m.lines[static_cast<size_t>(i)]);
		if (lineLabels_[i]->text() != t) lineLabels_[i]->setText(t);
	}
	for (qsizetype i = 0; i < barWidgets_.size(); ++i) static_cast<BarWidget*>(barWidgets_[i])->setBar(m.bars[static_cast<size_t>(i)]);
	for (qsizetype i = 0; i < choiceButtons_.size(); ++i) {
		auto* button = static_cast<ChoiceButton*>(choiceButtons_[i]);
		button->setChoice(m.choices[static_cast<size_t>(i)]);
		button->setProperty("dwell", 1.5);
	}
	if (big_ && big_->text() != qs(m.big)) big_->setText(qs(m.big));
	for (qsizetype i = 0; i < stepperBars_.size(); ++i) {
		const Stepper& s = m.steppers[static_cast<size_t>(i)];
		Bar bar;
		bar.label = s.label;
		bar.value = s.value;
		bar.fraction = s.fraction;
		static_cast<BarWidget*>(stepperBars_[i])->setBar(bar);
		stepButtons_[2 * i]->setEnabled(s.enabled && s.fraction > 0.001);
		stepButtons_[2 * i + 1]->setEnabled(s.enabled && s.fraction < 0.999);
	}
	for (qsizetype i = 0; i < chipButtons_.size(); ++i) static_cast<ChipButton*>(chipButtons_[i])->setChip(m.chips[static_cast<size_t>(i)]);
	for (qsizetype i = 0; i < buttons_.size(); ++i) {
		const Button& b = m.buttons[static_cast<size_t>(i)];
		if (buttons_[i]->text() != qs(b.label)) buttons_[i]->setText(qs(b.label));
		buttons_[i]->setEnabled(b.enabled);
		buttons_[i]->setProperty("dwell", b.dwellSeconds);
	}
	QString status;
	if (!m.status.text.empty()) {
		status = QStringLiteral("<span style='color:%1'>%2</span>")
			.arg(m.status.kind == Line::Text ? kMuted.name() : kindColor(m.status.kind).name(), qs(m.status.text).toHtmlEscaped());
	} else if (m.handsFree) {
		status = QStringLiteral("<span style='color:%1'>Hands-free: this step continues by itself.</span>").arg(kMuted.name());
	}
	if (status_->text() != status) status_->setText(status);
	dirty_ = true;
}

void WizardWidget::pressButton(bool primary) {
	for (QAbstractButton* b : buttons_) {
		const bool isPrimary = b->property("primary").toBool();
		const bool isBack = b->property("commandId").toInt() == kBack;
		if (b->isEnabled() && (primary ? isPrimary : isBack)) {
			b->click();
			return;
		}
	}
}

void WizardWidget::keyPressEvent(QKeyEvent* event) {
	switch (event->key()) {
	case Qt::Key_Return:
	case Qt::Key_Enter:
	case Qt::Key_Space: pressButton(true); break;
	case Qt::Key_Backspace: pressButton(false); break;
	case Qt::Key_Escape:
		if (onCloseRequest) onCloseRequest();
		break;
	default: QWidget::keyPressEvent(event);
	}
}

void WizardWidget::closeEvent(QCloseEvent* event) {
	// Never just vanish: the rig may have to be brought back to rest first.
	event->ignore();
	if (onCloseRequest) onCloseRequest();
}

void WizardWidget::paintEvent(QPaintEvent*) {
	QPainter p(this);
	p.fillRect(rect(), kBackground);
}

bool WizardWidget::eventFilter(QObject* watched, QEvent* event) {
	switch (event->type()) {
	case QEvent::Enter:
	case QEvent::Leave:
	case QEvent::MouseButtonPress:
	case QEvent::MouseButtonRelease:
	case QEvent::HoverEnter:
	case QEvent::HoverLeave: dirty_ = true; break;
	default: break;
	}
	return QWidget::eventFilter(watched, event);
}

void WizardWidget::setGaze(bool valid, const QPointF& position, double dt) {
	if (armDelay_ > 0) armDelay_ -= dt;
	QAbstractButton* target = nullptr;
	if (valid && !model_.handsFree && armDelay_ <= 0) {
		for (QWidget* w = childAt(position.toPoint()); w && w != this; w = w->parentWidget()) {
			if (auto* button = qobject_cast<QAbstractButton*>(w)) {
				if (button->isEnabled() && button->isVisible()) target = button;
				break;
			}
		}
	}
	if (firedTarget_ && target != firedTarget_) firedTarget_ = nullptr; // looked away: the button may be pressed again
	double progress = 0;
	if (target && target != firedTarget_) {
		if (target != dwellTarget_) {
			dwellTarget_ = target;
			dwellTime_ = 0;
		}
		dwellTime_ += dt;
		const double need = qMax(0.5, target->property("dwell").toDouble());
		progress = dwellTime_ / need;
		if (progress >= 1.0) {
			firedTarget_ = target;
			dwellTarget_ = nullptr;
			dwellTime_ = 0;
			progress = 0;
			target->click(); // may rebuild the page
		}
	} else {
		dwellTarget_ = nullptr;
		dwellTime_ = 0;
	}
	if (gaze_->set(valid, position, progress, model_.handsFree)) dirty_ = true;
}

QImage WizardWidget::renderImage() {
	QImage image(kWidth, kHeight, QImage::Format_RGBA8888);
	image.fill(kBackground);
	render(&image);
	return image;
}

bool WizardWidget::takeDirty() {
	const bool d = dirty_;
	dirty_ = false;
	return d;
}

} // namespace ovrmc::wizard
