// Visual language of ovrmc-screen: the setup wizard's dark palette, scaled for a desktop tool.
#pragma once
#include <QColor>
#include <QFont>
#include <QString>

namespace ovrmc::screen::ui {

inline const QColor kBackground(0x12, 0x15, 0x1a);
inline const QColor kPanel(0x1c, 0x21, 0x29);
inline const QColor kPanelHover(0x26, 0x2e, 0x3a);
inline const QColor kBorder(0x33, 0x3c, 0x49);
inline const QColor kText(0xec, 0xee, 0xf1);
inline const QColor kMuted(0x9a, 0xa6, 0xb5);
inline const QColor kAccent(0x4d, 0xa3, 0xff);
inline const QColor kOk(0x5f, 0xd3, 0x8a);
inline const QColor kWarn(0xf2, 0xb8, 0x4b);
inline const QColor kBad(0xf2, 0x66, 0x5e);

inline QFont uiFont(int pixelSize, bool bold = false) {
	QFont f(QStringLiteral("Segoe UI"));
	f.setPixelSize(pixelSize);
	f.setBold(bold);
	return f;
}

// `icons`: folder (forward slashes) holding check.png, up.png and down.png, see makeStyleIcons().
inline QString appStyleSheet(const QString& icons) {
	return QStringLiteral(
		"QWidget { color: #eceef1; font-family: 'Segoe UI'; font-size: 14px; }"
		"QWidget#root, QWidget#page, QStackedWidget#pages, QScrollArea, QScrollArea > QWidget > QWidget { background: #12151a; }"
		"QWidget#plain, QStackedWidget#plain { background: transparent; }"
		"QScrollArea { border: none; }"
		"QFrame#card { background: #1c2129; border: 1px solid #333c49; border-radius: 10px; }"
		"QFrame#sidebar { background: #171b22; border: none; border-right: 1px solid #333c49; }"
		// Dialogs (message boxes, the update and game-list questions) are top-level windows: without a background
		// of their own they stay white under the light text colour above and cannot be read.
		"QDialog, QMessageBox, QProgressDialog { background: #1c2129; }"
		"QLabel { background: transparent; }"
		"QLabel#h1 { font-size: 24px; font-weight: 600; }"
		"QLabel#h2 { font-size: 16px; font-weight: 600; }"
		"QLabel#eyebrow { font-size: 12px; font-weight: 600; color: #4da3ff; letter-spacing: 1px; }"
		"QLabel#muted { color: #9aa6b5; }"
		"QLabel#value { font-size: 15px; font-weight: 600; }"
		"QLabel#big { font-size: 30px; font-weight: 600; }"
		"QPushButton { background: #262e3a; border: 1px solid #333c49; border-radius: 7px; padding: 6px 14px; min-height: 20px; }"
		"QPushButton:hover { background: #303a48; border-color: #4da3ff; }"
		"QPushButton:pressed { background: #1c2129; }"
		"QPushButton:disabled { color: #5c6673; background: #1a1e25; border-color: #232a33; }"
		"QPushButton:checked { background: #1d3557; border-color: #4da3ff; }"
		"QPushButton[primary=\"true\"] { background: #2f81f7; border-color: #2f81f7; color: white; font-weight: 600; }"
		"QPushButton[primary=\"true\"]:hover { background: #4d95f9; border-color: #a5cdff; }"
		"QPushButton[primary=\"true\"]:pressed { background: #1f6ad8; }"
		"QPushButton[primary=\"true\"]:disabled { background: #1d2b40; border-color: #1d2b40; color: #5c6673; }"
		"QPushButton[danger=\"true\"] { background: #5a2623; border-color: #f2665e; color: white; font-weight: 600; }"
		"QPushButton[danger=\"true\"]:hover { background: #73302c; }"
		"QPushButton#start { font-size: 22px; font-weight: 600; border-radius: 12px; padding: 14px 30px; min-width: 190px; }"
		"QPushButton#step { font-size: 22px; font-weight: 600; min-width: 46px; max-width: 46px; min-height: 40px; padding: 0; }"
		"QPushButton#nav { text-align: left; border: none; border-radius: 8px; background: transparent; padding: 9px 14px;"
		"  font-size: 15px; color: #9aa6b5; }"
		"QPushButton#nav:hover { background: #1c2129; color: #eceef1; }"
		"QPushButton#nav:checked { background: #1d3557; color: #ffffff; font-weight: 600; }"
		"QPushButton#seg { border-radius: 7px; padding: 7px 0; min-width: 62px; }"
		"QComboBox, QDoubleSpinBox, QSpinBox, QLineEdit, QPlainTextEdit { background: #12151a; border: 1px solid #333c49;"
		"  border-radius: 6px; padding: 4px 8px; min-height: 22px; selection-background-color: #2f81f7; }"
		"QComboBox:hover, QDoubleSpinBox:hover, QSpinBox:hover, QLineEdit:hover { border-color: #4da3ff; }"
		"QComboBox:disabled, QDoubleSpinBox:disabled, QSpinBox:disabled, QLineEdit:disabled { color: #5c6673; border-color: #232a33; }"
		"QComboBox::drop-down { border: none; width: 22px; }"
		"QComboBox::down-arrow { image: url(%1/down.png); width: 10px; height: 10px; }"
		"QComboBox QAbstractItemView { background: #1c2129; border: 1px solid #333c49; selection-background-color: #2f81f7;"
		"  outline: none; }"
		"QDoubleSpinBox::up-button, QDoubleSpinBox::down-button, QSpinBox::up-button, QSpinBox::down-button { width: 16px;"
		"  border: none; background: #262e3a; }"
		"QDoubleSpinBox::up-button:hover, QDoubleSpinBox::down-button:hover, QSpinBox::up-button:hover,"
		"  QSpinBox::down-button:hover { background: #303a48; }"
		"QDoubleSpinBox::up-arrow, QSpinBox::up-arrow { image: url(%1/up.png); width: 8px; height: 8px; }"
		"QDoubleSpinBox::down-arrow, QSpinBox::down-arrow { image: url(%1/down.png); width: 8px; height: 8px; }"
		"QCheckBox { spacing: 8px; background: transparent; }"
		"QCheckBox:disabled { color: #5c6673; }"
		"QCheckBox::indicator { width: 16px; height: 16px; border: 1px solid #5c6673; border-radius: 4px; background: #12151a; }"
		"QCheckBox::indicator:hover { border-color: #4da3ff; }"
		"QCheckBox::indicator:checked { background: #2f81f7; border-color: #2f81f7; image: url(%1/check.png); }"
		"QSlider::groove:horizontal { height: 4px; background: #333c49; border-radius: 2px; }"
		"QSlider::handle:horizontal { width: 16px; margin: -7px 0; border-radius: 8px; background: #4da3ff; }"
		"QSlider::sub-page:horizontal { background: #2f81f7; border-radius: 2px; }"
		"QScrollBar:vertical { background: #12151a; width: 10px; }"
		"QScrollBar::handle:vertical { background: #333c49; border-radius: 5px; min-height: 30px; }"
		"QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
		"QToolTip { background: #262e3a; color: #eceef1; border: 1px solid #333c49; padding: 4px; }"
		"QMenu { background: #1c2129; border: 1px solid #333c49; } QMenu::item { padding: 6px 22px; }"
		"QMenu::item:selected { background: #2f81f7; }")
		.arg(icons);
}

inline QString colorCss(const QColor& c) { return QStringLiteral("color: %1;").arg(c.name()); }

} // namespace ovrmc::screen::ui
