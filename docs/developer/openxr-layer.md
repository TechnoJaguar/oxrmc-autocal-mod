# The OpenXR layer

This page describes `src/xrlayer`: how the layer reuses the driver's service, which OpenXR calls it
intercepts and why, the frames and times involved, the wizard's OpenXR mode, and the tests. The
shared parts (engine, calibration, control channel) are in [architecture.md](architecture.md),
[math.md](math.md) and [protocol.md](protocol.md).

## Components

| Path | Target | Role |
|---|---|---|
| `src/xrlayer/layer.cpp` | `oxrmc_layer` → `XR_APILAYER_NOVENDOR_oxrmc_autocal.dll` | Loader negotiation, instance and session tracking, the pose hooks. |
| `src/xrlayer/xr_math.h` | (header) | Correction expressed in an application's space, the way back, velocities. Unit tested. |
| `src/driver/service.cpp` | compiled into the layer | The same `Service` as in the SteamVR driver, with its OpenXR entry points (`setXrBackend`, `addDevice`, `xrCorrection`, `xrOriginChanged`). |
| `src/wizard/xr_overlay.*` | part of `ovrmc-wizard` | The wizard as an OpenXR application: panel and marker as quad layers. |
| `src/wizard/headset_surface.h` | (header) | What the wizard needs from "inside the headset"; implemented by `VrOverlay` and `XrOverlay`. |
| `cmake/openxr.cmake` | – | Fetches the Khronos OpenXR-SDK (headers; the static loader for the wizard). |
| `packaging/openxr/` | `oxrmc_dist` | Installer, uninstaller, their tests, the distribution. |

The layer DLL is linked against the static C runtime and contains its own copies of the engine and
runtime sources, because it is loaded into games and must not depend on DLLs a game folder may lack.

```mermaid
flowchart LR
    subgraph game.exe
        app[Game] -- OpenXR calls --> loader[OpenXR loader]
        loader --> layer[layer.cpp<br/>hooks]
        layer --> svc[Service<br/>service.cpp]
        svc --> eng[Compensator / Autocal /<br/>VirtualTracker]
        svc --> rt[runtime: ini, hotkeys,<br/>sound, recorder, ControlServer]
        layer -- next --> runtime[OpenXR runtime]
    end
    ms[Motion software] -- telemetry mappings --> svc
    rt <-- "Local\OVRMC_Control_v3" --> tools[ovrmc-panel, ovrmc-ctl,<br/>ovrmc-wizard]
```

## One service, two hosts

`Service` was written for vrserver. In the layer it runs unchanged apart from four additions:

| Addition | Why |
|---|---|
| `setXrBackend({sampleHmd})` | There is no pose stream to hook. The service thread asks the layer for the raw headset pose itself: 200 Hz while a calibration records or verifies, 50 Hz otherwise. Also switches the SteamVR-only parts off (wizard launch, marker device) and makes a first-run ini default to a telemetry source. |
| `addDevice(id, class, name)` | Replaces `registerDevices()`, which reads vrserver's properties. The layer announces device 0, the headset. |
| `xrCorrection(time, hmdPose, out)` | The hook side: the correction valid at a time, with the pose modifier applied for the headset. Replaces `onPose()`. |
| `xrOriginChanged(valid, pose)` | The runtime announced a moved tracking origin. A locked reference pose is re-expressed in the new space; an unlocked one is calibrated again. |

Status flag `kStatusOpenXr` tells clients which host they are talking to. The desktop app switches
its settings folder on it.

Settings live in `%LOCALAPPDATA%\OXRMC-AutoCal\OXRMC-AutoCal.ini` (`setConfigNames`). They are kept
apart from the driver's because a locked reference pose belongs to one tracking space.

**Exclusivity.** The layer and the driver use the same control-channel names. Before the layer
starts its service it looks for a live server (`otherBackendAlive`: the mapping exists, the process
in it runs, the status counter advances). If there is one, the layer stays passive for this program.

## Intercepted calls

| Call | What the layer does |
|---|---|
| `xrCreateApiLayerInstance` | Adds `XR_KHR_win32_convert_performance_counter_time` to the requested extensions; if the runtime refuses, creates the instance as the application asked. Resolves the next functions. A second instance at the same time is passed through without hooks. |
| `xrCreateSession` / `xrDestroySession` | Creates its own VIEW space and tracking space, starts the service; stops it and destroys the spaces. One session is served. |
| `xrBeginSession` / `xrEndSession` | Headset sampling runs only in between. |
| `xrCreateReferenceSpace`, `xrCreateActionSpace`, `xrDestroySpace` | Keeps a table: view, world, action, other. |
| `xrLocateSpace` | Corrects a device located in a world space, and the inverse query. Corrects a chained `XrSpaceVelocity`. |
| `xrLocateViews` | Corrects the eye poses when the space is a world space. |
| `xrWaitFrame` | Remembers the predicted display time, for runtimes without the time extension. |
| `xrEndFrame` | Takes the correction out of every submitted pose that is in a world space: projection views, quad, cylinder, equirect, cube layers. |
| `xrPollEvent` | Watches `XrEventDataReferenceSpaceChangePending`. |

Everything else goes straight to the runtime. Every hook catches C++ exceptions and falls back to
the runtime's result; a failure makes the layer passive, never the game fail.

## Frames

The engine works in one tracking space, the layer's own, called **L**: STAGE if the runtime
enumerates it (its origin survives a re-centre), LOCAL otherwise. Calibration, telemetry and the
status poses are all in L.

An application locates things in spaces of its own. For a world space **B** the layer asks the
runtime for `T_BL`, the pose of L in B (cached for 0.1 s per space, dropped on a
reference-space-change event), and uses

```
Delta_B = T_BL * Delta * T_BL^-1          Delta = Ref * Cur^-1, as in the driver
pose'   = Delta_B * pose                  device located in B          (xrLocateSpace, xrLocateViews)
pose'   = pose * Delta_W^-1               world space W located in a device space
pose    = Delta_B^-1 * pose'              a pose submitted in B        (xrEndFrame)
```

Velocities reported in B are turned into L, the rig's velocity at the device is subtracted
(`curVel + curAngVel x (p - curPos)`, as in the driver), and the result is rotated by the
correction and turned back.

### Why xrEndFrame undoes it

The game renders the world as seen from the corrected head pose. The runtime reprojects with the
difference between the pose a frame was rendered for and the pose the headset has at display time;
it only knows real poses. So the submitted view poses must be the real ones again. The same holds
for world-fixed quad layers: one that the game placed in its (compensated) world belongs to the
cockpit, so its real pose is `Delta_B^-1 * pose`. Layers in the VIEW space and in action spaces are
left as submitted.

**The same correction in and out.** `frameEntry(time)` computes the correction for a display time
once and keeps it in a ring of 32 entries. `xrLocateSpace` of the view, `xrLocateViews` and
`xrEndFrame` of the same display time use the same entry. If `xrEndFrame` finds no entry for its
display time, it uses what the latest `xrLocateViews` used (some engines locate for a slightly
different time than they submit for), and only as a last resort a fresh one.

### Raw spaces

A program that knows about the layer can ask for uncompensated poses:
`OxrmcAutocal_SetSpaceRaw(XrSpace)` is exported from the layer DLL. Poses located in, and layers
submitted in, such a space are left alone. The wizard uses it for the pivot marker.

## Time

The engine's clock is `QueryPerformanceCounter` in seconds. `XrTime` is converted with
`xrConvertTimeToWin32PerformanceCounterKHR`, and "now" for the headset sampling with the opposite
call. Without the extension the layer estimates both from the latest `xrWaitFrame` (its predicted
display time is taken to be one period after the call returned) and writes a warning to the log.

The sampling asks for the pose at "now", not at a display time. A calibration fits telemetry against
headset poses by time; predicted poses would shift the solved latency by the prediction interval.

## Threads

| Thread | Work |
|---|---|
| The game's threads | The hooks. One short engine lock per correction; `frameEntry` holds its own mutex over one `xrLocateSpace` to the runtime. |
| Service thread | As in the driver, plus `tickXr`: headset sampling and origin changes. |
| Audio worker | Tone patterns. |

`sampleMutex` keeps a sample from being in flight while the session stops or is destroyed.

## The wizard as an OpenXR application

`ovrmc-wizard --openxr` creates an OpenXR session with a D3D11 device of its own and submits quad
layers only: the panel (a swapchain the widget's image is copied into when it changes) and up to 14
marker quads (static swapchains: six colours, two labels). There is no projection layer.

- All OpenXR and D3D11 work is on one thread (`XrOverlay::Impl::run`), because `xrWaitFrame` blocks.
  The same thread keeps trying to get a session every 2 s, so the headset may be switched on later.
- The panel is in a world space the layer compensates; the marker is in a space marked raw.
- Input in the headset is the gaze dwell: the forward ray of the located view against the panel.
- Its tracking space is chosen like the layer's (STAGE, else LOCAL), so the poses in the status are
  directly usable for the marker.
- The layer is in the wizard's process, loaded by the loader like in any game. The wizard still
  talks to it through `ovrmc::Client`.

`XrOverlay` has run in real headsets with SteamVR as the runtime (Bigscreen Beyond, Shiftall MeganeX
Neo), and against the null runtime. Other runtimes are untested.

## Tests

| Test | What runs | What is checked |
|---|---|---|
| `ovrmc_xr_math_tests` | `xr_math.h` | Correction in another space, the way back, the inverse query, velocities. |
| `ovrmc_xr_harness` | The layer DLL, loaded directly; the test plays loader, runtime, game, rig and motion software. | Negotiation, extension handling, pass-through while inactive (bit for bit), automatic calibration over the real control channel, compensated head and eyes at rest, `xrEndFrame` giving the runtime the real poses, quads, raw spaces, controllers, velocities, verification, teardown and a second session. 50 checks. |
| `ovrmc_xr_e2e` | `ovrmc-wizard --openxr --auto`, the real OpenXR loader, the layer as an explicit layer, `oxrmc_null_runtime`. | The wizard runs the whole flow by itself; its result, the pivot against the simulated rig's, frames and layers the runtime saw, the panel picture, the layer's log. |
| `oxrmc_packaging_tests` | Installer and uninstaller on temporary folders and a registry key of their own. | Copy, registration, switching another layer off and on again, shortcuts, update, files in use, uninstall. |

`oxrmc_null_runtime` (`tests/null_runtime.cpp`) is a minimal runtime with real D3D11 swapchain
textures. Its headset rides on a simulated rig, and it publishes the matching telemetry.

Things to know when running them:

- They use the fixed control-channel names and a real telemetry mapping name. They skip themselves
  (exit code 77) when an OVRMC backend is running or every usable mapping is taken by real motion
  software. Do not run them next to another driver test.
- The OpenXR loader ignores `XR_RUNTIME_JSON` and `XR_API_LAYER_PATH` in a process above medium
  integrity. `ovrmc_xr_e2e` therefore starts the wizard with a medium-integrity copy of its own
  token when the test run is elevated (which is every run on a machine with UAC switched off).
- Other implicit layers installed on the machine are switched off for the wizard process through
  their own `disable_environment` variables.

## Not done

| Item | Note |
|---|---|
| Runs on runtimes other than SteamVR | In real headsets it has only run with SteamVR as the OpenXR runtime (Bigscreen Beyond, Shiftall MeganeX Neo). |
| Physical tracker, controller probe | Needs an action set of the layer's own, attached next to the game's (`xrSuggestInteractionProfileBindings`, `xrAttachSessionActionSets`, `xrSyncActions`). `Service` already takes such devices through `onPose`. |
| Drawing in the game (status, marker) | Needs a swapchain of the layer's own per graphics API (D3D11, D3D12, Vulkan). |
| `xrLocateSpaces` (OpenXR 1.1) | Not intercepted. |
| Settings with no game running | The desktop app could edit the ini itself when no layer is alive. |
| Per-game settings | The layer knows the program it is in; the ini has no per-program sections yet. |
