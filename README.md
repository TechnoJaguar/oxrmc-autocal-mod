# OXRMC AutoCal Mod

Motion compensation for OpenXR headsets on motion rigs, with automatic pivot calibration. This page
says what the project does, how far it has been tested, and where to read more.

When a motion rig tilts, the headset moves with it, and the game sees that as head movement.
OXRMC AutoCal takes the rig's motion back out of the headset pose, so the virtual cockpit stays
fixed around the real seat. It finds the rig's pivot point by itself: a setup wizard records while
the rig makes small moves, works out where it pivots, and checks its own result.

It is the OpenXR edition of [OVRMC AutoCal](https://github.com/TechnoJaguar/ovrmc-autocal-mod), the
SteamVR driver: the same engine, calibration, wizard and desktop app, as an OpenXR API layer.

> **Safety.** This software works around a physical motion platform with a person in it. The setup
> wizard can move the rig by itself if you choose "Move the rig for me". Keep people and objects
> clear of the rig, sit belted as usual, keep your motion software's emergency stop within reach,
> and start with small moves. A wrong calibration makes the VR picture move in ways that can cause
> nausea; switch compensation off (`CTRL+INS`) if anything looks wrong.

**Download:** [releases](https://github.com/TechnoJaguar/oxrmc-autocal-mod/releases) — unpack the
zip and run `install.bat`. Guide: [docs/openxr.md](docs/openxr.md).

## Which edition do I need?

| Your headset runs through | Use |
|---|---|
| SteamVR | [OVRMC AutoCal](https://github.com/TechnoJaguar/ovrmc-autocal-mod), the SteamVR driver. It covers OpenXR games too, because they pass through SteamVR. |
| Another OpenXR runtime (Meta Link, Virtual Desktop's VDXR, PimaxXR, Varjo, Windows Mixed Reality) | OXRMC AutoCal, this project. |

Both can be installed at once. When the SteamVR driver is running, the layer stays out of the way;
a pose is never compensated twice by the two of them.

## Features

- Removes rig motion from the headset pose in every OpenXR game, and optionally from controllers.
- Rig position from SimHub, FlyPT Mover, Sim Racing Studio, Yaw VR or Roto VR.
- **Automatic calibration:** solves the centre of rotation, heading, per-axis gain and sign, and the
  telemetry latency from a short recording. No numbers to type in. A verification pass measures
  what is left with compensation switched on.
- **Setup wizard** in the headset and on the desktop. It can move the rig itself (as DiRT Rally 2.0
  through SimHub / FlyPT Mover, or through the Sim Racing Studio API), or you run your motion
  software's own test.
- Translation and rotation filters, a vibration filter for haptic effects leaking into the
  telemetry, pose modifier, lockable reference pose, auto-activation, connection-loss watchdog,
  keyboard shortcuts, audio cues, CSV recorder.
- **Desktop app** with all settings and live status, and the `ovrmc-ctl` command-line client.
- **Screen correction** (`ovrmc-screen`) for monitor users on the same rig: counter-moves the game
  camera through FreeTrack, a TrackIR-compatible interface, vJoy or opentrack UDP. No per-game
  interface keys are shipped; see [docs/screen-correction.md](docs/screen-correction.md).
- Installer that registers the layer, offers to switch off another motion-compensation layer, and
  an uninstaller that puts things back. Update check against this repository's releases.

<table>
<tr>
<td><img src="docs/images/wizard-motion.png" alt="Wizard: choosing how the rig is moved"></td>
<td><img src="docs/images/wizard-result.png" alt="Wizard: result page with the pivot relative to the headset"></td>
</tr>
<tr>
<td align="center">Run your motion software's test, or let the wizard drive the rig</td>
<td align="center">Result: pivot, latency and predicted residual</td>
</tr>
</table>

## Status and what has been tested

This is a release candidate. Be aware of how narrow the testing is.

**In real headsets:** run by the author on a Bigscreen Beyond and a Shiftall MeganeX Neo. Both are
SteamVR headsets, so those runs had SteamVR as the OpenXR runtime.

**In automated tests only:**

- OpenXR runtimes other than SteamVR. The layer and the wizard are tested behind the real OpenXR
  loader against a simulated headset and rig, not against Meta Link, VDXR, PimaxXR, Varjo or
  Windows Mixed Reality.
- The two fixes for a flickering wizard panel in rc2. They follow from reading the code and pass
  the tests; whether they cure the flicker has to be seen in a headset.

**Not available in this edition yet:**

- A physical tracker on the rig as the reference, and the controller calibration probe (a controller on the headrest or seat).
  The reference is rig telemetry only.
- Anything drawn into a running game (status panel, pivot marker). The marker shows in the wizard;
  in a game, feedback comes from the audio cues and the desktop app.
- Live settings changes with no game running: the layer exists inside a running OpenXR program
  only. Between sessions, edit the ini file.

The full list is in [docs/openxr.md](docs/openxr.md#limits).

## Quick start

1. Download the release zip and unpack it anywhere.
2. Close every VR game. Run `install.bat` and answer the Windows administrator prompt with Yes.
3. Start your motion software and enable its motion-compensation output.
4. Switch the headset on, start **OXRMC AutoCal Setup** from the Start Menu and put the headset on.
5. Follow the wizard, close it, start your game.

Afterwards `CTRL+INS` switches compensation on and off and `CTRL+DEL` re-centres it.

## How it works

```
motion software ──telemetry (shared memory)──► reference pose "Cur"   (calibration fixes "Ref")
                                                        │
                                   correction  Delta = Ref * Cur^-1
                                                        │
game ◄── corrected pose ── [layer: xrLocateSpace / xrLocateViews] ◄── real pose ── OpenXR runtime
game ── frame ──► [layer: xrEndFrame takes the correction out again] ──► runtime (reprojection)
```

The layer sits between the game and the OpenXR runtime and hosts the same service as the SteamVR
driver. Details: [docs/developer/openxr-layer.md](docs/developer/openxr-layer.md),
[docs/developer/architecture.md](docs/developer/architecture.md) and
[docs/developer/math.md](docs/developer/math.md).

## Documentation

| Page | Content |
|---|---|
| [docs/openxr.md](docs/openxr.md) | Install, first run, daily use, differences from the SteamVR edition, limits, troubleshooting |
| [docs/getting-started.md](docs/getting-started.md) | The wizard's pages, step by step (written for the SteamVR edition; the pages are the same) |
| [docs/daily-use.md](docs/daily-use.md) | Shortcuts, filters, desktop app, `ovrmc-ctl` |
| [docs/configuration.md](docs/configuration.md) | Complete ini reference |
| [docs/screen-correction.md](docs/screen-correction.md) | `ovrmc-screen` for monitor users |
| [docs/troubleshooting.md](docs/troubleshooting.md) | Symptoms, causes, fixes |
| [docs/developer/](docs/developer/openxr-layer.md) | The layer, architecture, math, protocol, building |

## Building from source

Requirements: 64-bit Windows, Visual Studio with the C++ workload, Qt 6 for the wizard, the desktop
app and the screen tool, and network access at configure time (CMake fetches the OpenXR SDK).

```
git submodule update --init
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DCMAKE_PREFIX_PATH=C:/Qt/6.5.3/msvc2019_64
cmake --build build --config Release
ctest --test-dir build -C Release
cmake --build build --config Release --target oxrmc_dist
```

The repository also builds the SteamVR driver it shares its code with. See
[docs/developer/building.md](docs/developer/building.md).

## Credits

- **OpenVR-MotionCompensation**, the upstream project of the SteamVR edition this code base grew
  from: <https://github.com/openvrmc/OpenVR-MotionCompensation>. Its sources are kept in `legacy/`.
- **OpenXR-MotionCompensation** (OXRMC) by Sebastian Veith ("BuzzteeBear"),
  <https://github.com/BuzzteeBear/OpenXR-MotionCompensation>: parts of the compensation engine are
  ports of its code (centre-of-rotation placement, rig pose from telemetry, pose modifier, input
  stabilizer, the filter recurrences), and the ini key names, shortcut layout and feature set follow
  it. The OpenXR layer of this project is its own implementation. What was ported, and under which
  terms, is listed in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
- **opentrack**: the mapping spline, the Accela and EWMA filters and the FreeTrack pieces of the
  screen tool are ported from it (ISC licence).
- The **OpenXR SDK** (Khronos), the **OpenVR SDK**, **MinHook** and **Qt 6**.

## Licence

GPL-3.0, see [LICENSE](LICENSE). Third-party notices are in
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) and, for the screen-correction component, in
[src/screen/THIRD-PARTY.md](src/screen/THIRD-PARTY.md). "TrackIR" is a trademark of NaturalPoint
Inc.; this project is not affiliated with or endorsed by NaturalPoint, Valve, Khronos, SimHub or any
other vendor named here.
