// Control panel main window. All driver communication goes through ovrmc::Client, which never
// blocks beyond a short timeout, so everything runs on the UI thread driven by a QTimer.
#pragma once
#include <QElapsedTimer>
#include <QHash>
#include <QMainWindow>
#include <QPair>
#include <QString>
#include <QVector>

#include "../client/ovrmc_client.h"
#include "ini_reader.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QTabWidget;
class QTimer;

class MainWindow : public QMainWindow {
	Q_OBJECT
public:
	// openXr: start as the desktop app of the OpenXR layer (OXRMC AutoCal). Whatever it is started as, it
	// follows the backend that is actually serving the control channel.
	explicit MainWindow(bool openXr = false, QWidget* parent = nullptr);

private slots:
	void poll();

private:
	QWidget* buildHeader();
	QWidget* buildMainTab();
	QWidget* buildFiltersTab();
	QWidget* buildRigTab();
	QWidget* buildAdvancedTab();
	QWidget* buildToolsRow();
	QString wizardExecutable() const; // empty if the setup wizard cannot be found
	void startTool(const QString& exe, const QStringList& arguments, const QString& name);

	// Widgets bound to an ini key: user edits send SetValue, loadIni() fills them in.
	QCheckBox* boundCheck(const QString& text, const QString& key, bool def);
	QDoubleSpinBox* boundDouble(const QString& key, double min, double max, double step, int decimals, double def,
	                            const QString& suffix = QString());
	QSpinBox* boundInt(const QString& key, int min, int max, int def);
	QSlider* sliderFor(QDoubleSpinBox* spin);
	void addDofRow(QGridLayout* grid, int row, const QString& label, const QString& keyPrefix, double min);

	void loadIni();
	void sendValue(const QString& key, const QString& value); // coalesced per key, sent by flushPending()
	void flushPending();
	void setSpinSilently(QDoubleSpinBox* spin, double value);
	void sendAction(ovrmc::Action action, bool fast = false);
	void noteSendResult(bool ok, const QString& what);
	void markEdited(QWidget* w);
	bool recentlyEdited(const QWidget* w) const;

	void setConnected(bool running);
	void applyStatus(const ovrmc::Status& st);
	void syncCheck(QCheckBox* box, bool value);
	void syncDouble(QDoubleSpinBox* spin, double value);
	void updateDevices(const ovrmc::Status& st);
	void setBadge(QLabel* badge, bool on, bool warnWhenOff = false);
	void setPoseRow(int row, const ovrmc::PoseStatus& pose);
	void clearReadout();

	ovrmc::Client client_;
	IniReader ini_;
	QString configDir_; // %LOCALAPPDATA%\OpenVR-MotionCompensation (or OVRMC_CONFIG_DIR, like the driver)
	QString iniPath_;
	bool openXr_ = false;        // the backend is the OpenXR layer, not the SteamVR driver
	void setBackend(bool openXr); // settings folder, texts
	QTimer* timer_ = nullptr;
	QElapsedTimer clock_;
	bool running_ = false;
	bool everPolled_ = false;
	qint64 lastConnectAttempt_ = -100000;
	qint64 lastAdvance_ = 0;
	uint64_t lastCounter_ = 0;
	bool counterSeen_ = false;
	qint64 iniReloadAt_ = -1;
	bool active_ = false;
	QString deviceSignature_;

	struct Bound {
		enum Kind { Check, Double, Int } kind;
		QString key;
		QWidget* widget;
		double def;
	};
	QVector<Bound> bound_;
	QHash<const QWidget*, qint64> editedAt_;
	QVector<QWidget*> pages_;
	QHash<const QWidget*, QSlider*> sliders_;
	QVector<QPair<QString, QString>> pending_; // SetValue commands not yet sent
	qint64 pendingSince_ = 0;
	QTimer* flushTimer_ = nullptr;
	QString wantedSerial_; // tracker.serial as configured ("" = automatic)
	QString connectError_;
	qint64 connectedAt_ = 0;

	// header
	QLabel* connectionLabel_ = nullptr;
	QLabel *badgeDriver_ = nullptr, *badgeHooked_ = nullptr, *badgeTracker_ = nullptr, *badgeHmd_ = nullptr,
	       *badgeActive_ = nullptr, *badgeCalibrated_ = nullptr;
	QLabel* messageLabel_ = nullptr;
	QTabWidget* tabs_ = nullptr;

	// main tab
	QPushButton *activateButton_ = nullptr, *calibrateButton_ = nullptr, *recordButton_ = nullptr;
	QLabel* lockLabel_ = nullptr;
	QComboBox *typeCombo_ = nullptr, *deviceCombo_ = nullptr;
	QLabel* poseCells_[3][6] = {};
	QLabel *rateLabel_ = nullptr, *hookLabel_ = nullptr, *uptimeLabel_ = nullptr;

	// values mirrored from Status
	QDoubleSpinBox *translationStrength_ = nullptr, *rotationStrength_ = nullptr, *stabilizerStrength_ = nullptr;
	QDoubleSpinBox *offsetForward_ = nullptr, *offsetDown_ = nullptr, *offsetRight_ = nullptr, *offsetYaw_ = nullptr;
	QCheckBox *stabilizerEnabled_ = nullptr, *modifierEnabled_ = nullptr, *controllers_ = nullptr, *enabled_ = nullptr;
	QCheckBox* fastNudge_ = nullptr;
};
