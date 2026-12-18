# OXRMC AutoCal: the OpenXR edition

This page covers the OpenXR API layer: what it is for, how to install it, the first run, daily use,
what differs from the SteamVR driver, and what to check when something does not work.

> **Status.** Release candidate. It has been run in two real headsets, a Bigscreen Beyond and a
> Shiftall MeganeX Neo, both with SteamVR as the OpenXR runtime. **Other
> OpenXR runtimes** (Meta Link, VDXR, PimaxXR, Varjo, Windows Mixed Reality) **have only been
> covered by the automated tests**, which run the real layer behind the real OpenXR loader against
> a simulated headset and rig. Keep your motion software's emergency stop within reach and start
> with small moves.

## Which edition do I need?

| Your headset runs through | Use |
|---|---|
| SteamVR (Index, Vive, Bigscreen Beyond, Pimax through SteamVR, any headset with SteamVR as the OpenXR runtime) | OVRMC AutoCal, the SteamVR driver. It also covers OpenXR games, because they pass through SteamVR. |
| Another OpenXR runtime (Meta Link, Virtual Desktop's VDXR, PimaxXR, Varjo, Windows Mixed Reality, ...) | OXRMC AutoCal, this layer. |

Both can be installed at once. They share the control channel, so each can see the other: when the
SteamVR driver is running, the layer stays passive and writes that to its log. A pose is never
compensated twice by the two of them.

Another motion-compensation layer is a different matter. The original OpenXR-MotionCompensation
and this layer do not know of each other; with both switched on the headset would be compensated
twice. The installer finds it and offers to switch it off.

## What it does

It is the same software as the SteamVR edition with a different way into the picture:

- The layer sits between the game and the OpenXR runtime. The headset pose the game asks for is
  corrected, and the correction is taken out again when the game submits its frame, so the
  runtime's reprojection works with the poses the headset really had.
- Engine, telemetry sources, automatic pivot calibration, filters, vibration filter, pose modifier,
  shortcuts, audio cues, recorder, ini file and control channel are the same code as in the SteamVR
  driver. The setup wizard, the desktop app and `ovrmc-ctl` are the same programs.

| Feature | SteamVR edition | OpenXR edition |
|---|---|---|
| Rig telemetry from SimHub, FlyPT Mover, Sim Racing Studio, Yaw VR, Roto VR | yes | yes |
| Automatic calibration (pivot, heading, gains, latency), verification pass | yes | yes |
| Setup wizard in the headset and on the desktop | SteamVR overlay | an OpenXR application of its own, see below |
| "Move the rig for me" (DiRT Rally 2.0 / Sim Racing Studio sender) | yes | yes |
| Pivot marker (RGB arrows) | yes | in the wizard only |
| Filters, vibration filter, pose modifier, lockable reference pose | yes | yes |
| Shortcuts, audio cues, auto-activation, connection watchdog, recorder | yes | yes |
| Desktop app, `ovrmc-ctl` | yes | yes, while a game or the wizard runs |
| Compensating controllers | yes | yes (`compensate_controllers`), for games that locate them in a world space |
| Physical tracker on the rig as the reference | yes | **no** |
| Controller on the headrest or seat as the calibration probe | yes | **no** |
| Status panel inside the running game (dashboard tab) | yes | **no**; audio cues and the desktop app instead |
| Screen correction for monitors (`ovrmc-screen`) | yes | yes, the same program |

The three missing features need tracked devices of the layer's own (OpenXR hands devices to the game
only) or drawing into the game's picture. They are listed under [Limits](#limits).

## Install

1. Download `OXRMC-AutoCal-<version>.zip` from the
   [releases](https://github.com/TechnoJaguar/oxrmc-autocal-mod/releases) and unpack the whole zip.
2. Close every VR game.
3. Double-click `install.bat` and answer the Windows administrator prompt with Yes. An OpenXR layer
   is registered for the whole computer, which Windows only lets an administrator do.

The installer

- copies everything to `%ProgramFiles%\OXRMC-AutoCal`,
- registers the layer under `HKLM\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit`,
- offers to switch off the original OpenXR-MotionCompensation layer if it is switched on,
- asks before it creates Start Menu shortcuts.

It does not touch your settings in `%LOCALAPPDATA%\OXRMC-AutoCal`.

`uninstall.bat` (in the installation folder, or "Uninstall OXRMC AutoCal" in the Start Menu) removes
the registration, the files and the shortcuts, and switches the other layer back on if the
installer had switched it off. Settings are kept unless you run `uninstall.bat -RemoveSettings`.

Options of both scripts are listed at the top of `scripts\install-openxr.ps1` and
`scripts\uninstall-openxr.ps1`.

To switch the layer off without removing it, set the environment variable
`DISABLE_OXRMC_AUTOCAL=1` (for one program, or for the whole system).

## First run

An OpenXR layer only exists inside a program that uses OpenXR. For the setup, that program is the
wizard itself.

1. Start your motion software and switch on its motion-compensation output.
2. Switch the headset on and start its software, so that its OpenXR runtime is ready.
3. Start **OXRMC AutoCal Setup** from the Start Menu and put the headset on.
   - The wizard appears on a panel 1.3 m in front of you, and in a window on the desktop.
   - In the headset: look at a button for 1.5 seconds to press it.
   - On the desktop window: mouse, or Enter / Space for the highlighted button, Esc to close.
   - If the headset was not ready yet, the wizard keeps looking for it. Its first page says what it
     is waiting for.
4. Follow the pages. They are the same as in the SteamVR edition and described step by step in
   [getting-started.md](getting-started.md): choose the source, choose how the rig is moved, record,
   look at the result, verify with compensation switched on.
5. Close the wizard, then start your game.

While the wizard verifies, its panel stays where the cockpit is, like everything in a game does once
compensation is on. The pivot marker's arrows show where the points really are in the room.

## Daily use

- Every OpenXR program is compensated from then on, with the calibration the wizard saved.
- `CTRL+INS` switches compensation on and off, `CTRL+DEL` re-centres it. All shortcuts, the filter
  settings and the ini keys are the ones described in [daily-use.md](daily-use.md) and
  [configuration.md](configuration.md).
- With `auto_activate = 1` compensation switches itself on a few seconds after a game has started.
- **OXRMC AutoCal Desktop App** shows the live status and every setting. It is connected while a
  game or the wizard is running, because that is when the layer exists. With no game running, edit
  `%LOCALAPPDATA%\OXRMC-AutoCal\OXRMC-AutoCal.ini` directly.
- `ovrmc-ctl` works the same way and under the same condition.
- One program at a time is served. A second OpenXR program started meanwhile is not compensated and
  says so in the log.

Files in `%LOCALAPPDATA%\OXRMC-AutoCal`:

| File | Content |
|---|---|
| `OXRMC-AutoCal.ini` | All settings. Same keys as the SteamVR edition's ini; the two files are separate. |
| `layer.log` | Log of the most recent program the layer was loaded into. |
| `autocal\recording_*.csv` | The recording of each calibration. |
| `recording_*.csv` | Recorder output (`toggle_recording`). |

## Limits

- **Tested in two SteamVR headsets only; not on runtimes other than SteamVR.** See the status note at the top.
- **No physical tracker and no controller probe.** The reference is rig telemetry only. If your
  motion software publishes no telemetry, this edition cannot help yet.
- **Nothing is drawn into the game.** There is no status panel, crosshair or marker inside a running
  game. Feedback comes from the audio cues and the desktop app.
- **The desktop app and `ovrmc-ctl` need a running game or the wizard** to change settings live.
- **Re-centring the headset** moves the runtime's tracking origin where the layer has to use the
  LOCAL space (runtimes without a STAGE space). The layer follows the change when the runtime
  reports it; if the picture is off afterwards, press `CTRL+DEL`.
- **Runtimes without `XR_KHR_win32_convert_performance_counter_time`:** times are estimated, which
  costs calibration accuracy. The log says so. All common PC runtimes have the extension.
- **Games that locate the headset with `xrLocateSpaces`** (OpenXR 1.1) are not covered yet; the
  layer handles `xrLocateSpace` and `xrLocateViews`.
- **Elevated games.** The layer is registered for the whole computer and is loaded into elevated
  programs too. The desktop app can talk to it from a normal window.

## Troubleshooting

Start with `%LOCALAPPDATA%\OXRMC-AutoCal\layer.log`. Its first lines name the program, the runtime
and the tracking space. Each automatic calibration leaves one line there, "Automatic calibration
attempt N …", with the outcome, the reason and the figures behind it; it reads the same as in the
SteamVR edition's `driver.log`, see [troubleshooting.md](troubleshooting.md#calibration-failed).

| Symptom | Cause and fix |
|---|---|
| No `layer.log` appears when a game starts | The layer is not loaded. Check that the game uses OpenXR (not OpenVR or the Oculus API), that the installer ran to the end, and that `DISABLE_OXRMC_AUTOCAL` is not set. |
| Log: "Another OVRMC backend is already serving" | The SteamVR driver is running, or another OpenXR program has the layer. That one does the work; this is the intended behaviour. |
| The wizard's first page stays at "Waiting for the headset" | No OpenXR runtime is active or the headset is off. Start the headset software; the wizard keeps trying. Started from a command prompt, it prints the reason there. |
| The wizard works on the desktop but nothing shows in the headset | The runtime gave no session, or another program holds it. Close other VR programs. |
| Compensation makes things worse, or double | Another motion-compensation layer is active too. Run the installer again and let it switch the other layer off, or switch it off yourself. |
| The picture drifts after re-centring the headset | Press `CTRL+DEL`. If the reference pose was locked, run the wizard's last pages again or release the lock. |
| No rig position arrives | As in the SteamVR edition: see [troubleshooting.md](troubleshooting.md). |
| Desktop app says "Not running" | No game and no wizard is running. That is normal between sessions. |
