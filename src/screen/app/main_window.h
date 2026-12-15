// ovrmc-screen main window: sidebar + pages (Home, Set up, Axes, Smoothing, Geometry, Outputs,
// Test, Options), the engine, profile storage, client registration, tray icon and global hotkeys.
#pragma once
#include <QString>
#include <QWidget>

#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../engine.h"
#include "../games.h"
#include "../outputs.h"
#include "../profile.h"

class QBoxLayout;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QSystemTrayIcon;
class QTimer;
class QVBoxLayout;

namespace ovrmc::screen::ui {

class BarWidget;
class CurveWidget;
class Light;

// Broadcast by a second instance: the running one shows its window.
inline constexpr wchar_t kShowMessageName[] = L"OVRMC-Screen-Show";

struct WindowOptions {
	// Review / test mode (--screenshot): private object names, dry outputs, nothing is written
	// to the registry or to the settings file, no tray icon, no hotkeys, built-in demo profile.
	bool sandbox = false;
	bool startOutputs = false;
	QString profile; // select this profile on start (empty = the saved one)
};

class MainWindow : public QWidget {
public:
	explicit MainWindow(const WindowOptions& options, QWidget* parent = nullptr);
	~MainWindow() override;

	int pageCount() const;
	QString pageName(int index) const;
	void showPage(int index);
	void refreshNow(); // one live-refresh pass (used by --screenshot)
	void shutdown();   // stop outputs, restore the registry, save; safe to call twice
	bool startMinimized() const { return settings_.startMinimized; }
	bool hasTray() const { return tray_ != nullptr; }

protected:
	bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;
	void closeEvent(QCloseEvent* event) override;
	void changeEvent(QEvent* event) override;

private:
	// ---- pages (pages.cpp)
	QWidget* buildHome();
	QWidget* buildSetup();
	QWidget* buildAxes();
	QWidget* buildSmoothing();
	QWidget* buildGeometry();
	QWidget* buildOutputs();
	QWidget* buildTest();
	QWidget* buildOptions();

	// ---- layout helpers
	QWidget* makePage(const QString& eyebrow, const QString& title, const QString& intro, QVBoxLayout** body);
	QFrame* makeCard(const QString& title, QVBoxLayout** body, const QString& subtitle = {});
	QWidget* buildGuide();
	void fadeIn(QWidget* w);
	QLabel* mutedLabel(const QString& text);
	void addRow(QGridLayout* grid, int row, const QString& label, QWidget* field, const QString& hint = {});

	// ---- bound controls: each registers a loader that refreshes it from the active profile
	Profile& prof();
	void changed();              // push the profile to the engine, refresh derived texts, save later
	void reload();               // refresh every control from the active profile
	QDoubleSpinBox* boundSpin(double lo, double hi, double step, int decimals, const QString& suffix,
	                          std::function<double&(Profile&)> ref);
	QCheckBox* boundCheck(const QString& text, std::function<bool&(Profile&)> ref);
	// <settings folder>\trackir-game-list.csv: a game list the user fetched from opentrack (none is shipped).
	static std::filesystem::path userGameListPath();
	void fetchGameList();
	void removeGameList();
	QComboBox* boundCombo(const std::vector<std::pair<QString, int>>& items, std::function<int(Profile&)> get,
	                      std::function<void(Profile&, int)> set);
	// "- value +" row with large buttons for by-eye tuning.
	QWidget* stepper(const QString& caption, double step, int decimals, const QString& unit, double lo, double hi,
	                 std::function<double&(Profile&)> ref, std::function<double(double)> display = {});

	// ---- actions
	void setOutputsRunning(bool on);
	void importVrCalibration();
	// manual = chosen by the user (the auto-switcher then keeps out of the way, see games.h).
	void selectProfile(const QString& name, bool manual = true);
	void pollGames();             // auto-switch profiles for running games
	void createGameProfile();     // profile for the detected known game (suggestedPreset_)
	void refreshProfileList();
	void newProfile(bool duplicate);
	void renameProfile();
	void deleteProfile();
	void scheduleSave();
	void saveNow();
	void refreshLive();
	void refreshRegistration();
	void registerClients();
	void unregisterClients();
	void applyHotkeys();
	void startTestSignal(const TestSignal& signal);
	QString leverWords() const;
	QString leverImplication() const;
	std::filesystem::path appDir() const;

	WindowOptions options_;
	AppSettings settings_;
	Settings mainSettings_;          // main ini (tracker section is what matters here)
	bool mainIniLoaded_ = false;
	std::unique_ptr<Engine> engine_;
	ClientRegistration registration_;
	std::unique_ptr<VjoyBackend> vjoyProbe_; // status queries only
	bool shutDown_ = false;
	bool saveBlocked_ = false; // the settings file exists but could not be read: never overwrite it
	QString saveError_;        // shown in the sidebar until a save succeeds
	bool loading_ = false;
	int axis_ = 3;       // axis shown on the Axes page (yaw)
	bool editAlt_ = false;
	int setupStep_ = 0;
	TestSignal testSignal_;
	AutoSwitcher switcher_;
	std::set<std::string> runningExes_;
	const GamePreset* suggestedPreset_ = nullptr; // known game running without a profile of its own
	QString switchStatus_;                         // last automatic switch, for the Home page

	std::vector<std::function<void()>> loaders_;
	std::vector<std::function<void()>> derived_;
	std::vector<std::function<void(const EngineSnapshot&)>> live_;

	QStackedWidget* stack_ = nullptr;
	std::vector<QPushButton*> nav_;
	std::vector<QString> pageNames_;
	QComboBox* profileCombo_ = nullptr;
	QPushButton* startButton_ = nullptr;
	QLabel* sidebarStatus_ = nullptr;
	Light* sidebarLight_ = nullptr;
	QLabel* hotkeyStatus_ = nullptr;
	QLabel* registrationStatus_ = nullptr;
	QLabel* setupImportResult_ = nullptr;
	QTimer* liveTimer_ = nullptr;
	QTimer* saveTimer_ = nullptr;
	QTimer* gameTimer_ = nullptr;
	QSystemTrayIcon* tray_ = nullptr;
	unsigned long long liveCounter_ = 0;
	unsigned showMessage_ = 0;
};

} // namespace ovrmc::screen::ui
