// The wizard's single fixed-size page (1200 x 800): renders a ViewModel, forwards clicks, and
// implements the hands-free gaze dwell. The same widget is shown as a desktop window and rendered
// into the VR overlay.
#pragma once
#include <QImage>
#include <QPointer>
#include <QWidget>

#include <functional>

#include "wizard_core.h"

class QAbstractButton;
class QLabel;
class QVBoxLayout;
class QHBoxLayout;

namespace ovrmc::wizard {

class GazeLayer;
class ProgressStrip;

class WizardWidget : public QWidget {
public:
	static constexpr int kWidth = 1200, kHeight = 800;

	explicit WizardWidget(bool vrMode, QWidget* parent = nullptr);

	std::function<void(int)> onCommand;   // button / choice id
	std::function<void()> onRecenter;     // "Re-centre panel"
	std::function<void()> onCloseRequest; // Esc / window close

	void setModel(const ViewModel& model);
	// Gaze cursor in widget pixels (valid = the headset looks at the panel). dt = seconds since the last call.
	void setGaze(bool valid, const QPointF& position, double dt);
	// Renders the page into a 1200 x 800 RGBA image (for the overlay).
	QImage renderImage();
	// True if something changed on screen since the last call.
	bool takeDirty();
	void markClean() { dirty_ = false; }

protected:
	void keyPressEvent(QKeyEvent* event) override;
	void closeEvent(QCloseEvent* event) override;
	void paintEvent(QPaintEvent* event) override;
	bool eventFilter(QObject* watched, QEvent* event) override;

private:
	void rebuild(const ViewModel& model);
	void refresh(const ViewModel& model);
	static QString shapeOf(const ViewModel& model);
	void pressButton(bool primary);

	bool vrMode_;
	ViewModel model_;
	bool modelSet_ = false;
	QString shape_;
	bool dirty_ = true;

	QLabel* step_ = nullptr;
	QLabel* title_ = nullptr;
	ProgressStrip* strip_ = nullptr;
	QWidget* content_ = nullptr;
	QVBoxLayout* contentLayout_ = nullptr;
	QLabel* status_ = nullptr;
	QWidget* footer_ = nullptr;
	QHBoxLayout* footerLayout_ = nullptr;
	GazeLayer* gaze_ = nullptr;

	QList<QLabel*> introLabels_, lineLabels_;
	QList<QWidget*> barWidgets_;
	QList<QAbstractButton*> choiceButtons_, buttons_, chipButtons_, stepButtons_;
	QList<QWidget*> stepperBars_;
	QLabel* big_ = nullptr;

	// gaze dwell
	QPointer<QAbstractButton> dwellTarget_, firedTarget_;
	double dwellTime_ = 0;
	double armDelay_ = 0;
};

} // namespace ovrmc::wizard
