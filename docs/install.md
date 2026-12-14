# Installing, updating and removing

This page covers the requirements, what `install.bat` does and where it puts things, how to update
and how to go back to what you had before, and how to install by hand.

## Requirements

| Item | Requirement |
|---|---|
| Operating system | 64-bit Windows 10 or 11. |
| SteamVR | Installed through Steam and started at least once. The driver hooks `IVRServerDriverHost_004`, `_005` and `_006`; a SteamVR version that offers none of these is not supported. |
| Headset | Any SteamVR headset. Only a lighthouse-tracked headset has been tested on real hardware. |
| Reference | Motion software that publishes its rig pose (SimHub, FlyPT Mover, Sim Racing Studio, Yaw VR, Roto VR), or a tracker fixed to the moving part of the rig. |
| Screen correction only | No SteamVR needed to run `ovrmc-screen`. vJoy must be installed separately if you want the vJoy output. |

## What the archive contains

The release archive is `OVRMC-AutoCal-<version>.zip`. It unpacks to a folder `OVRMC-AutoCal`
(layout from `packaging/assemble_dist.cmake`):

| Item | Purpose |
|---|---|
| `install.bat`, `uninstall.bat` | Start here. They run the PowerShell scripts in `scripts\`. |
| `scripts\install.ps1`, `uninstall.ps1`, `common.ps1` | The installer itself. Plain text; the options are explained at the top of each file. |
| `README.txt`, `LICENSE`, `THIRD-PARTY.md`, `VERSION.txt` | Short readme, licence, third-party notices, version and source revision. |
| `driver\00vrmotioncompensation\` | The complete SteamVR driver folder: `driver.vrdrivermanifest`, `resources\`, `bin\win64\driver_00vrmotioncompensation.dll`, and `wizard\ovrmc-wizard.exe` with its Qt runtime and `openvr_api.dll`. |
| `app\ovrmc-panel.exe` | "OVRMC Desktop App": settings and live status. |
| `app\ovrmc-ctl.exe` | Command-line client. |
| `app\ovrmc-screen.exe` | Screen correction, with the FreeTrack and TrackIR-compatible client DLLs and the optional `TrackIR.exe` stand-in next to it. No game key list is included. |

The Qt runtime and the Visual C++ runtime DLLs are placed next to the programs, so nothing else
has to be installed. If the build machine had no redistributable runtime DLLs, the archive needs
the "Microsoft Visual C++ Redistributable (x64)" on the target machine.

The driver starts the wizard from `<driver folder>\wizard\ovrmc-wizard.exe`. That path is fixed in
the driver, so the wizard always lives inside the driver folder.

## Installing with install.bat

1. Unpack the whole zip file to any folder.
2. Close SteamVR.
3. Double-click `install.bat`.
4. Answer the questions about shortcuts.
5. Start SteamVR.

If Windows shows a "Windows protected your PC" notice for the downloaded file, choose "More info"
and then "Run anyway".

What the installer does, in order:

1. **Checks the download.** If files are missing it stops: "This download is incomplete … Unpack
   the whole zip file first".
2. **Checks that nothing is running.** `vrserver.exe`, `vrmonitor.exe`, `ovrmc-panel.exe`,
   `ovrmc-screen.exe` and `ovrmc-wizard.exe` must be closed. Otherwise it stops and names them.
3. **Finds SteamVR.** First through `%LOCALAPPDATA%\openvr\openvrpaths.vrpath`, then through the
   Steam folder from the registry and its library folders. If that fails it asks you to type the
   SteamVR folder (the one that contains `drivers`).
4. **Checks write access.** If the SteamVR drivers folder needs administrator rights (Steam under
   "Program Files"), it offers to restart itself as administrator.
5. **Asks about shortcuts.** "Create a Start Menu shortcut 'OVRMC Desktop App'?" and "Create a
   Desktop shortcut 'OVRMC Desktop App'?". Nothing is created unless you say yes.
6. **Saves what is there now** to `%LOCALAPPDATA%\OpenVR-MotionCompensation\backup\<date-time>\`:
   - an existing `SteamVR\drivers\00vrmotioncompensation` folder (the original
     OpenVR-MotionCompensation driver, or an earlier version of this one) → `driver\`;
   - the options of the original OVRMC, `%APPDATA%\OVRMC` → `legacy-settings\`;
   - your own `OpenVR-MotionCompensation.ini` and `ScreenCorrection.ini`, if present → `config\`.

   The copy is verified file by file. If it is not complete the installer stops with "Nothing was
   changed". A `backup.json` in the folder records what was saved.
7. **Installs the driver** into `SteamVR\drivers\00vrmotioncompensation`, replacing what was
   there, and writes a marker file `ovrmc-autocal.json` into it. If copying fails, the previous
   driver is put back from the backup.
8. **Installs the programs** into `%LOCALAPPDATA%\Programs\OVRMC-AutoCal`, together with
   `uninstall.bat` and its scripts.
9. **Creates the shortcuts** you asked for. Start Menu folder "OVRMC AutoCal" with "OVRMC Desktop
   App", "OVRMC Screen Correction" and "Uninstall OVRMC AutoCal"; on the Desktop only "OVRMC
   Desktop App".
10. **Records the installation** in `install.json` in the settings folder, and prints a summary.

Existing settings are never overwritten. Backups are never deleted automatically. The log of the
installation is `install.log` in the programs folder.

The driver folder name `00vrmotioncompensation` is the same as the original's. Only one of the two
drivers can be installed at a time, which is why the old one is saved and replaced. If the
original was found, the installer reminds you that its dashboard overlay app may still start with
SteamVR. That app cannot talk to this driver. Switch it off under *SteamVR → Settings → Startup /
Shutdown → Choose Startup Overlay Apps*.

### Options

Options are passed through the batch file, for example `install.bat -Shortcuts no`.

| Option | Meaning |
|---|---|
| `-SteamVRPath <dir>` | SteamVR folder (the one containing `drivers`). Default: detected. |
| `-InstallDir <dir>` | Where the programs go. Default `%LOCALAPPDATA%\Programs\OVRMC-AutoCal`. |
| `-ConfigDir <dir>` | Settings folder. Default `%LOCALAPPDATA%\OpenVR-MotionCompensation`. |
| `-LegacySettingsDir <dir>` | Options of the original OVRMC. Default `%APPDATA%\OVRMC`. |
| `-Shortcuts ask\|yes\|no` | Shortcuts. Default `ask`. |
| `-Yes` | No questions: assume yes. |
| `-SkipRunningCheck` | Do not check for running programs. |

Further options for tests are listed at the top of `scripts\install.ps1`.

### Where things end up

| Location | Content |
|---|---|
| `<SteamVR>\drivers\00vrmotioncompensation\` | Driver and wizard, plus `ovrmc-autocal.json`. |
| `%LOCALAPPDATA%\Programs\OVRMC-AutoCal\` | `ovrmc-panel.exe`, `ovrmc-ctl.exe`, `ovrmc-screen.exe` and its companion files, `uninstall.bat`, `scripts\`, `install.log`. |
| `%LOCALAPPDATA%\OpenVR-MotionCompensation\OpenVR-MotionCompensation.ini` | Driver settings. Created with comments on the first SteamVR start. |
| `…\driver.log` | Driver log. Rewritten on every SteamVR start. |
| `…\ScreenCorrection.ini` | Screen-tool profiles. |
| `…\wizard_filter_axes.txt` | Which axes the wizard's vibration-filter page has selected. |
| `…\autocal\` | One CSV per automatic-calibration solve. |
| `…\recording_*.csv` | Telemetry recordings you started yourself. |
| `…\install.json` | What the installer did, for the uninstaller. |
| `…\backup\<date-time>\` | What the installer replaced. |

The settings of the original overlay app are not read or converted. This driver keeps its own ini
file. Unknown keys in an ini file are ignored, so an OpenXR-MotionCompensation ini can be used as a
starting point; see [configuration.md](configuration.md).

## First start after installing

On the first SteamVR start the driver creates the ini file with defaults. About three seconds
after the headset is first seen it starts the wizard, because `[startup] wizard_completed` is `0`.
Continue with [getting-started.md](getting-started.md).

SteamVR lists the driver under *Settings → Startup / Shutdown → Manage Add-ons*. It must be
enabled there.

## Updating

Close SteamVR and run the new version's `install.bat`. Your settings are kept: the installer does
not touch them, and the driver only adds ini keys that are missing. The driver folder that is
replaced is saved again in a new backup folder.

You do not need to run the wizard again after an update unless the release notes say so. To run it
anyway, use "Run setup again" on the dashboard tab, or start `ovrmc-wizard.exe --force`.

## Uninstalling and going back

Close SteamVR and run `uninstall.bat`: from the unpacked archive, from the programs folder, or
through "Uninstall OVRMC AutoCal" in the Start Menu. It is safe to run more than once.

What it does:

1. Removes this driver from SteamVR. A driver folder that does not carry this installer's marker
   file is left alone.
2. Puts back the driver that was there before the first installation, from the backup. After
   several updates it follows the chain of backups back to the one taken before the first
   OVRMC AutoCal install. `uninstall.bat -Backup <name>` restores one specific backup instead.
3. Options of the original OVRMC: restores the folder if it is missing. If the options changed
   since the installation, it asks before overwriting them (default: keep).
4. Removes the shortcuts and the programs folder.
5. Asks whether to delete your settings and calibration as well. The default keeps them for a
   later installation. Backups are kept either way.

| Option | Meaning |
|---|---|
| `-List` | Show the available backups and stop. |
| `-Backup <name>` | Put a specific backup back. |
| `-NoRestore` | Only remove this driver; do not put a previous one back. |
| `-RestoreLegacySettings ask\|yes\|no` | What to do with changed options of the original OVRMC. |
| `-RemoveSettings ask\|yes\|no` | Delete your own settings and calibration. |
| `-PurgeAll` | Delete the whole settings folder including all backups. |
| `-Yes` | No questions: keep settings, do not overwrite existing legacy options. |

If you registered the FreeTrack or TrackIR client DLLs permanently in `ovrmc-screen`, press
"Unregister / restore previous" on its Outputs page before uninstalling. Otherwise the registry
entries keep pointing at a folder that no longer exists. See
[screen-correction.md](screen-correction.md#registering-the-client-dlls).

## Manual install

Use this when the installer does not fit your setup, or when you built from source.

1. Close SteamVR.
2. Find the SteamVR driver folder: `<Steam>\steamapps\common\SteamVR\drivers`.
3. If a folder `00vrmotioncompensation` exists there, move it somewhere safe. That is your
   rollback copy.
4. Copy `driver\00vrmotioncompensation` from the archive (or `build\00vrmotioncompensation`
   from a source build) into `drivers`. The result must look like this:

   ```
   drivers\00vrmotioncompensation\driver.vrdrivermanifest
   drivers\00vrmotioncompensation\resources\...
   drivers\00vrmotioncompensation\bin\win64\driver_00vrmotioncompensation.dll
   drivers\00vrmotioncompensation\wizard\ovrmc-wizard.exe   (plus Qt DLLs, openvr_api.dll)
   ```

5. Put the `app` folder anywhere you like. Keep its files together. The programs find the
   driver through a named shared-memory block, not through a path.
6. Start SteamVR.

To remove a manual install, close SteamVR, delete the folder and move your rollback copy back.
`uninstall.bat` will not remove a manually copied driver, because it has no marker file.

Without the `wizard` subfolder the driver still works. It then writes "First run: setup wizard not
installed; configure with ovrmc-panel or the ini file" to its status message and log.

## Running without touching the real settings

Set the environment variable `OVRMC_CONFIG_DIR` to another folder before starting SteamVR (or any
of the tools) to make the driver, the wizard and the screen tool use that folder instead of
`%LOCALAPPDATA%\OpenVR-MotionCompensation`. This is meant for tests and portable setups. The
variable must be visible to `vrserver.exe`, so set it system-wide or start Steam from a shell that
has it. The installer does not read this variable; it has its own `-ConfigDir` option.

## Problems while installing

| Message or symptom | Cause | Fix |
|---|---|---|
| "Cannot install while these programs are running: …" | SteamVR or an OVRMC program is open | Close SteamVR completely and the OVRMC programs (check the notification area), then start the script again. |
| "SteamVR was not found…" | SteamVR is not installed, was never started, or is in an unusual place | Start SteamVR once, or type the folder when asked, or pass `-SteamVRPath "<folder>"`. |
| "'…' is not a SteamVR folder (it has no 'drivers' folder)." | Wrong folder given | Give the folder that contains `drivers`, for example `…\steamapps\common\SteamVR`. |
| "No permission to write into the SteamVR drivers folder…" | Steam is in a protected folder | Accept the restart as administrator, or right-click `install.bat` → "Run as administrator". |
| "The backup of … is not complete…" | A file could not be copied (in use, no space) | Nothing was changed. Free space or close the program holding the file, and try again. |
| "Copying the driver to … failed…" | Usually SteamVR still running | The previous state was put back. Close SteamVR and try again. |
| "Shortcuts could not be created: …" | The shortcut folders are redirected or protected | The installation is complete anyway. Start `ovrmc-panel.exe` from the programs folder. |
| SteamVR starts, no wizard appears | Driver blocked as an add-on, `dashboard_companion = 0`, or the wizard folder is missing | See [troubleshooting.md](troubleshooting.md#the-wizard-does-not-appear). |
| SteamVR reports the add-on as blocked after a crash | SteamVR safe mode | Re-enable the add-on under *Manage Add-ons* and restart SteamVR. |
| `ovrmc-ctl` or the desktop app says "protocol version mismatch" | Tools and driver are from different versions | Use the tools that came with the driver. See [troubleshooting.md](troubleshooting.md#protocol-version-mismatch). |
