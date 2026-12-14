#pragma once
// Update check for the desktop programs (ovrmc-panel, ovrmc-screen).
//
// A little after start-up the program asks GitHub for the releases of the AutoCal repository (no account, no
// token). If one is newer than the running build it offers to install it: the release zip is downloaded to
// %TEMP%\OVRMC-AutoCal-update, checked against the size and SHA-256 GitHub publishes for it, unpacked, and its
// install.bat is started in a console window of its own after this program has closed. The installer does the rest
// as for a manual install (it backs up the old driver and asks before closing SteamVR).
//
// Pre-release builds (version with a suffix such as -rc3) are offered pre-releases too; release builds only releases.
// "Skip this version" and "Never check" are remembered (HKCU\Software\OVRMC\AutoCal). The environment variable
// OVRMC_NO_UPDATE_CHECK=1 turns the check off as well.

#include <QString>

class QWidget;
class QSystemTrayIcon;

namespace ovrmc::updater {

// Which package this program belongs to: releases are looked up in that package's repository and the zip whose
// name starts with this prefix is the update. "OVRMC-AutoCal" (SteamVR driver, TechnoJaguar/ovrmc-autocal-mod) or
// "OXRMC-AutoCal" (OpenXR layer, TechnoJaguar/oxrmc-autocal-mod). Default: OXRMC-AutoCal for a program installed
// from the OpenXR package, otherwise OVRMC-AutoCal. Call before the check.
void setProduct(const QString& packagePrefix);

// The version this program was built as, e.g. "1.0.0-rc3" (CMake: PROJECT_VERSION + OVRMC_VERSION_SUFFIX).
QString currentVersion();

// <0 if a is older than b, 0 if equal, >0 if newer. Accepts a leading "v"; "1.0.0-rc3" < "1.0.0-rc10" < "1.0.0".
int compareVersions(const QString& a, const QString& b);

// Starts the background check (at most once every few hours). When an update is found and the window is visible,
// a dialog asks; when the window is hidden and a tray icon is given, a tray notification is shown first.
// manual = true checks now, ignores "skip" and "never", and also reports "up to date" and errors.
void checkForUpdates(QWidget* window, QSystemTrayIcon* tray = nullptr, bool manual = false);

} // namespace ovrmc::updater
