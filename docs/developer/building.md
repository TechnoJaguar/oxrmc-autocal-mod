# Building and testing

This page lists the prerequisites, the exact CMake commands, the build options, every test suite
and what it covers, the two hardware-free test hosts, and the packaging target.

## Prerequisites

| Item | Notes |
|---|---|
| Windows, 64-bit | The top-level `CMakeLists.txt` stops with an error on anything else. |
| Visual Studio with the C++ workload | The project is built with the "Visual Studio 18 2026" generator. C++20, `/W4 /permissive- /utf-8`. |
| CMake 3.24 or newer | Ships with Visual Studio. |
| Qt 6 (Widgets), MSVC kit | Needed for `ovrmc-wizard`, `ovrmc-panel` and `ovrmc-screen`. Developed with Qt 6.5.3 `msvc2019_64`. Without Qt these three are skipped with a status message; the driver, the libraries, `ovrmc-ctl` and most tests still build. |
| x86 MSVC toolset | Optional. Builds the 32-bit FreeTrack / TrackIR client DLLs. |
| PowerShell | Optional. Runs the installer tests. |
| Network access at configure time | For the OpenXR layer: CMake fetches the Khronos OpenXR-SDK (tag `release-1.0.34`) into the build tree. Point `-DOVRMC_OPENXR_SDK_DIR=<checkout>` at an existing copy to build offline, or pass `-DOVRMC_BUILD_OPENXR=OFF` to leave the layer and the wizard's OpenXR mode out. |

In the repository, no download needed:

| Directory | Content |
|---|---|
| `openvr/` | OpenVR SDK: driver headers, `openvr_api.lib`, `openvr_api.dll`. |
| `third-party/MinHook/` | MinHook headers and the prebuilt static library `libMinHook-x64-v141-md.lib` (and `…mdd.lib` for Debug). |

`qt_msvc_compat.h` in each Qt program is force-included so the Qt 6.5 headers build with the newer
standard library.

## Build

```
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DCMAKE_PREFIX_PATH=C:/Qt/6.5.3/msvc2019_64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Adjust the generator to your Visual Studio version and `CMAKE_PREFIX_PATH` to your Qt kit.

Where things land:

| Path | Content |
|---|---|
| `build/00vrmotioncompensation/` | The ready-to-copy SteamVR driver folder: manifest, `resources/`, `bin/win64/driver_00vrmotioncompensation.dll`, `wizard/ovrmc-wizard.exe` with its Qt runtime and `openvr_api.dll`. |
| `build/screen/` | `ovrmc-screen.exe`, `freetrackclient64.dll`, `NPClient64.dll`, `TrackIR.exe`, the 32-bit DLLs, the game list, `THIRD-PARTY.md`, Qt runtime. |
| `build/src/panel/Release/` | `ovrmc-panel.exe` with its Qt runtime. |
| `build/src/client/Release/` | `ovrmc-ctl.exe`. |
| `build/dist/` | The release folder and zip, after building `ovrmc_dist`. |

`windeployqt` runs after each Qt program is built, so they start straight from the build output.

To try a build: close SteamVR and copy `build/00vrmotioncompensation` into SteamVR's `drivers`
folder, as in [../install.md](../install.md#manual-install).

## Options

| Option | Default | Effect |
|---|---|---|
| `OVRMC_ONLY` | empty | Restrict the build to one component plus what it depends on: `core`, `runtime`, `client`, `panel`, `wizard`, `driver` or `screen`. |
| `OVRMC_BUILD_TESTS` | `ON` | Build the tests and enable CTest. |
| `OVRMC_BUILD_PANEL` | `ON` | Build the Qt programs. Despite its name it gates `src/panel`, `src/wizard` **and** `src/screen`. With `OFF`, none of the three directories is configured, which also drops the wizard logic tests, the rig simulator and the screen tests. |
| `OVRMC_BUILD_NPCLIENT` | `ON` | Build the TrackIR-interface client pieces (`NPClient64.dll`, `NPClient.dll`, `TrackIR.exe`). `OFF` builds `ovrmc-screen` without the TrackIR output. |
| `OVRMC_SCREEN_X86_CLIENTS` | `ON` | Also configure and build the 32-bit client DLLs through a nested `-A Win32` configure. Skipped with a message if the x86 toolset is not usable. |
| `OVRMC_PANEL_DEPLOY`, `OVRMC_WIZARD_DEPLOY`, `OVRMC_SCREEN_DEPLOY` | `ON` | Run `windeployqt` after building that program. |

Which component pulls in which (`ovrmc_want` in the top-level file):

| `OVRMC_ONLY` | Also configured |
|---|---|
| `driver` | `core`, `runtime` |
| `screen` | `core`, `runtime` |
| `panel` | `client` |
| `wizard` | `client` |
| `core`, `runtime`, `client` | nothing else |

`ovrmc_shared` is always built. Note that the end-to-end tests need more than one component: the
host harness needs `driver` and `client`, the rig simulator needs `driver` and `wizard`. They are
only created in a full configure.

Examples:

```
# Core math only, with its tests
cmake -S . -B build-core -G "Visual Studio 18 2026" -A x64 -DOVRMC_ONLY=core
cmake --build build-core --config Release
ctest --test-dir build-core -C Release

# Everything that needs no Qt
cmake -S . -B build-noqt -G "Visual Studio 18 2026" -A x64 -DOVRMC_BUILD_PANEL=OFF

# Without the TrackIR client pieces
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 -DCMAKE_PREFIX_PATH=C:/Qt/6.5.3/msvc2019_64 -DOVRMC_BUILD_NPCLIENT=OFF
```

The 32-bit client DLLs can also be built on their own:

```
cmake -S src/screen/clients -B build-x86 -G "Visual Studio 18 2026" -A Win32 -DOVRMC_CLIENT_OUTPUT_DIR=<out>
cmake --build build-x86 --config Release
```

## Test suites

All tests are plain executables registered with CTest. There is no test framework dependency.

| CTest name | Source | Covers |
|---|---|---|
| `ovrmc_core_tests` | `src/core/tests/core_tests.cpp` | Math helpers, the compensator (calibration, correction, extrapolation, dropouts), filters, stabilizer, glitch absorber, pose modifier, virtual-tracker conversion. |
| `ovrmc_autocal_tests` | `src/core/tests/autocal_tests.cpp` | The automatic-calibration solver on synthetic recordings: recovery of pivot, heading, gains, signs and latency; observability flags; failure classification. |
| `ovrmc_runtime_config` | `src/runtime/tests/runtime_tests.cpp` | ini parsing, clamping, defaults, in-place saving, set / get by name. |
| `ovrmc_runtime_hotkeys` | same | Shortcut parsing, edge and repeat detection, the fast modifier (with an injected key-state source). |
| `ovrmc_runtime_sound` | same | The generated WAV data of every cue. |
| `ovrmc_runtime_recorder` | same | CSV format, flushing, roll-over. |
| `ovrmc_runtime_control` | same | The control-channel server: queue, validation, seqlock (on private object names). |
| `ovrmc_client_tests` | `src/client/tests/client_tests.cpp` | The client library against a server: connect errors, version and size mismatch, stale channel, commands. |
| `ovrmc_driver_tests` | `src/driver/tests/pose_math_tests.cpp` | `DriverPose_t` conversion and `applyCorrection`, including the velocity terms. |
| `ovrmc_host_harness` | `src/driver/tests/host_harness.cpp` | End to end without SteamVR; see below. Serial, 180 s time-out. |
| `ovrmc_wizard_tests` | `src/wizard/tests/wizard_tests.cpp` | The wizard state machine against a fake driver, the telemetry packets, and about 40 s of real-time closed-loop tests of the sender on private UDP ports. |
| `ovrmc_wizard_ui_selftest` | `ovrmc-wizard --ui-selftest` | Keyboard, mouse and gaze-dwell input against an off-screen page. Needs a desktop session. |
| `ovrmc_wizard_e2e` | `ovrmc_rig_sim --e2e` | The whole wizard flow against the simulator; see below. Serial, up to 900 s. Returns "skipped" (77) when SteamVR is running. |
| `ovrmc_screen_spline`, `_model`, `_filters` | `src/screen/tests/test_math.cpp` | Mapping curve, the head-pose model, the smoothing filters. |
| `ovrmc_screen_freetrack`, `_trackir`, `_vjoy`, `_udp`, `_registry`, `_settings`, `_e2e` | `src/screen/tests/test_io.cpp` | The outputs read back through the real client DLLs on private object names, vJoy through a fake backend, UDP on loopback, registration under a private registry root, the settings file, and the engine end to end. `_trackir` exists only with `OVRMC_BUILD_NPCLIENT=ON`. |
| `ovrmc_packaging_tests` | `packaging/tests/test_install.ps1` | The installer and uninstaller against fake directory trees. Nothing of the real system is touched. |

Run one suite or one group:

```
ctest --test-dir build -C Release -R ovrmc_autocal --output-on-failure
build\src\runtime\Release\ovrmc_runtime_tests.exe config
```

### Rules for running the tests

- **Do not run the end-to-end tests while SteamVR is running.** `ovrmc_host_harness` and
  `ovrmc_wizard_e2e` load the real driver DLL, which creates the real control channel
  `Local\OVRMC_Control_v3`. They are marked `RUN_SERIAL` for the same reason. The rig simulator
  refuses to start (exit code 77) when `vrserver.exe` is running or the channel already exists.
- The tests that touch settings redirect the config folder with `OVRMC_CONFIG_DIR`. Your real ini
  is not used.
- The sender tests use private UDP ports, not 20777 or 33001.
- `ovrmc_wizard_ui_selftest` needs an interactive desktop session; it fails on a headless
  service account.

## The fake-vrserver harness

`ovrmc_host_harness` plays the role of `vrserver.exe`:

- it loads the built driver DLL (path compiled in as `OVRMC_DRIVER_DLL`);
- it hands the driver a fake `IVRDriverContext` with a fake `IVRServerDriverHost_006` and
  `IVRProperties`;
- "driver" threads submit poses for a headset, a tracker and a controller through the host
  interface, which the driver has patched with MinHook;
- it drives the driver over the real control channel with `ovrmc::Client`;
- it checks what the fake host receives.

Poses are stamped by the driver with `QueryPerformanceCounter`, so the simulation runs in real
time: the rig trajectory is evaluated at the actual time of every submission. The harness measures
the residual motion of the compensated poses, checks that untouched devices stay untouched, hammers
the hook from several threads, and prints the driver log on failure.

This is the place to test anything in `service.cpp` or `hooks.cpp`.

## The rig simulator

`ovrmc_rig_sim` (`src/wizard/tests/rig_sim.cpp`) plays SteamVR, the rig and the motion software at
once, around the real driver DLL and the real wizard:

| Part | What it simulates |
|---|---|
| Fake vrserver | As the harness: loads the driver, submits headset (and optionally tracker and controller) poses at 1 kHz. |
| Rig (`rig_model.h`) | A true pivot, heading, per-axis gain and sign, actuator delay and lag, and a seated person with a small head wobble. |
| Motion software | Publishes the rig telemetry to a memory-mapped file. Either runs a built-in roll / pitch test, or listens for the wizard's DiRT / SRS packets on a UDP port and maps them to rig motion through a "profile". |

```
ovrmc_rig_sim [--type srs|flypt|yaw] [--self-test-motion] [--udp-port N] [--invert-roll]
              [--tracker] [--launch-wizard] [--duration S] [--driver <dll>]
ovrmc_rig_sim --e2e [--wizard <exe>] [--filters off]
ovrmc_rig_sim --scenario external|sender|physical|seatbase|probe
```

| Scenario | Checks |
|---|---|
| `external` | Telemetry path with the motion software's own test. |
| `sender` | The built-in sender with DiRT packets and an inverted profile axis. |
| `physical` | The physical-tracker path. |
| `seatbase` | SimHub-style telemetry referenced to a point away from the physical pivot (coupled translations). |
| `probe` | A controller resting on the rig does the measuring. |

`--e2e` runs all five. Each starts `ovrmc-wizard --desktop --auto …`, reads its `WIZARD_RESULT`
line and compares the solved pivot, gains and latency with the simulator's ground truth, then
checks the ini the driver saved.

Exit codes: 0 OK, 1 a check failed, 77 refused to start.

Interactive use: `ovrmc_rig_sim --type flypt --self-test-motion --launch-wizard --show-wizard`
gives you a moving simulated rig and the real wizard on the desktop. `--show-wizard` makes the
wizard window visible.

### The wizard's test options

| Option | Effect |
|---|---|
| `--auto` | Clicks through every page by itself. **With `--motion dirt` or `--motion srs` it moves the rig without asking for confirmation.** Never use it next to a real rig unless that is what you want. |
| `--source flypt\|srs\|yaw\|rotovr\|physical` | Source to pick. Default: the first telemetry source found. |
| `--motion external\|dirt\|srs` | How the rig is moved. Default `external`. |
| `--lock` | Answer the lock question with yes. |
| `--probe <serial\|auto>` | Use this device as the probe. |
| `--report <path>` | Write the `WIZARD_RESULT` line to a file. It is also printed. |
| `--no-countdown` | Skip the countdown. |
| `--desktop`, `--hidden` | No VR overlay; no visible window. |
| `--demo` | Run against the built-in simulated rig (`demo_link.h`), no driver needed. |
| `--screenshot <dir>` | Save a PNG of every page. |
| `--gaze-test` | Desktop: treat the mouse position as the gaze point. |
| `--exit-after <s>`, `--show-filters`, `--marker` | Helpers for screenshots of the dashboard pages. |

`WIZARD_RESULT` is one line of `key=value` pairs: `ok`, `rmsBeforeMm`, `rmsAfterMm`,
`verifyRmsMm`, `corOffset`, `latencyMs`, `gains`, `source`, `solved`, `verified`, `verifyMaxMm`,
`verifyRmsDeg`, `refinements`, `verdict`, `pivot`, `pivotValid`, `probe`, `verifyProbeRmsMm`,
`verifyProbeMaxMm`, `corWorld`, `pivotWorld`, `error`. Exit code 0 on success, 1 when closed
unfinished, 2 when the automatic run failed.

Without any hardware or driver you can also run `ovrmc-screen --selftest` and
`ovrmc-screen --screenshot <dir>`; both are sandboxed (private object names, no registry, no vJoy,
no UDP).

## Packaging

```
cmake --build build --config Release --target ovrmc_dist
```

The target is opt-in and not part of the default build. It needs every shipped program, so a full
configure with Qt 6. If something is missing, the configure step says which target, and
`ovrmc_dist` is not created.

It assembles (`packaging/assemble_dist.cmake`):

```
build/dist/OVRMC-AutoCal/
    install.bat  uninstall.bat  README.txt  LICENSE  THIRD-PARTY.md  VERSION.txt
    scripts/     install.ps1  uninstall.ps1  common.ps1
    driver/00vrmotioncompensation/     the complete driver folder including wizard/
    app/         ovrmc-panel.exe  ovrmc-ctl.exe  ovrmc-screen.exe, companion files, one Qt runtime
build/dist/OVRMC-AutoCal-<version>.zip
```

Details:

- The version is the CMake project version. `VERSION.txt` also carries `git describe` when git is
  available at configure time.
- Build by-products (`.pdb`, `.ilk`, `.exp`, `.lib`) are left out of the driver folder.
- `windeployqt` is run once for the `app` folder, so the panel and the screen tool share one Qt
  runtime.
- The Visual C++ runtime DLLs are copied next to every program (app-local deployment) when CMake
  can find them. Otherwise a status message says the distribution will need the redistributable.
- A missing optional file (`NPClient64.dll`, `TrackIR.exe`, the 32-bit DLLs) gives a warning, not
  an error.

The application icon `src/panel/ovrmc.ico` is drawn by `packaging/tools/make_icon.ps1` and
compiled into the panel and the screen tool as a Windows resource.

## The OpenXR layer

`src/xrlayer` builds `XR_APILAYER_NOVENDOR_oxrmc_autocal.dll` and its manifest into
`<build>/oxrmc-autocal`. `-DOVRMC_ONLY=xrlayer` builds it with its libraries and tests only.
Its test hosts (the fake runtime inside `ovrmc_xr_harness`, and `oxrmc_null_runtime` behind the real
OpenXR loader for `ovrmc_xr_e2e`) and what they need are described in
[openxr-layer.md](openxr-layer.md#tests).

```
cmake --build build --config Release --target oxrmc_dist
```

assembles `<build>/dist/OXRMC-AutoCal/` and `OXRMC-AutoCal-<version>.zip`
(`packaging/openxr/assemble_openxr_dist.cmake`). `oxrmc_packaging_tests` runs the installer and the
uninstaller on temporary folders and a registry key of their own.

To try a build without installing it, register the manifest by hand (as administrator) and remove
the value again afterwards:

```
reg add "HKLM\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit" /v "<build>\oxrmc-autocal\XR_APILAYER_NOVENDOR_oxrmc_autocal.json" /t REG_DWORD /d 0
```

## Troubleshooting the build

| Message | Cause | Fix |
|---|---|---|
| "Only 64-bit Windows is supported." | Wrong platform or `-A Win32` at the top level | Use `-A x64`. |
| "ovrmc-wizard: Qt 6 (Widgets) not found - the setup wizard is skipped" (also for panel and screen) | Qt not found | Pass `-DCMAKE_PREFIX_PATH=<Qt kit dir>`. |
| "windeployqt not found - run it manually on the built exe." | Qt's `bin` folder not found next to qmake | Run `windeployqt --no-translations --no-compiler-runtime <exe>` by hand. |
| "x86 toolset not usable - the 32-bit client DLLs are skipped" | No x86 MSVC toolset | Install it, or ignore it if you need no 32-bit games. |
| "packaging: target ovrmc_dist not available (missing: …)" | Not a full configure | Configure with Qt and without `OVRMC_ONLY`. |
| Linker cannot write the driver DLL | SteamVR has it loaded from the build folder, or a test is still running | Close SteamVR; wait for the tests. |
| `ovrmc_wizard_e2e` reported as skipped | SteamVR is running or the control channel exists | Close SteamVR and every OVRMC tool. |
