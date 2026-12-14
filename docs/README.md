# Documentation index

This is the index of the OVRMC AutoCal Mod documentation. User pages come first, developer pages
second.

## For users

| Page | Read it when |
|---|---|
| [install.md](install.md) | You are installing, updating or removing the software. |
| [getting-started.md](getting-started.md) | You start SteamVR for the first time after installing. Covers the wizard, sources, the controller probe, the dashboard tab and the marker. |
| [daily-use.md](daily-use.md) | You want the shortcuts, filters, the desktop app or `ovrmc-ctl`. |
| [configuration.md](configuration.md) | You want to edit the ini file. Every key, default and range. |
| [screen-correction.md](screen-correction.md) | You use monitors instead of a headset. |
| [openxr.md](openxr.md) | Your headset does not run through SteamVR: OXRMC AutoCal, the OpenXR layer edition. Install, first run, differences, limits. |
| [troubleshooting.md](troubleshooting.md) | Something does not work. |

## For developers

| Page | Content |
|---|---|
| [developer/architecture.md](developer/architecture.md) | Components, threads, data flow, the pose path, hook lifecycle. |
| [developer/math.md](developer/math.md) | Frames, `DriverPose_t` handling, correction and velocity formulas, filters, the automatic calibration, screen-correction derivation. |
| [developer/protocol.md](developer/protocol.md) | Shared-memory control channel, version 3. How to write a client. |
| [developer/openxr-layer.md](developer/openxr-layer.md) | The OpenXR layer: intercepted calls, frames, time, the wizard as an OpenXR application, its tests. |
| [developer/building.md](developer/building.md) | Prerequisites, CMake commands and options, test suites, the fake-vrserver harness and the rig simulator. |
| [developer/contributing.md](developer/contributing.md) | Source layout, conventions, how to add an ini key, an action, a tracker type or an output. |

## Names used throughout

| Term | Meaning |
|---|---|
| Driver | The SteamVR driver `00vrmotioncompensation`. |
| Reference | What tells the driver where the rig is: a physical tracker or rig telemetry. |
| Virtual tracker | A reference built from motion-software telemetry. |
| COR | Centre of rotation: the point the telemetry's rotations are about. For telemetry sources the reference pose sits there. |
| Telemetry reference point | The COR of the solved model. It is the point your motion software describes the motion about. |
| Physical pivot | The point of the rig that actually stays still during the recorded moves. It can differ from the telemetry reference point. |
| DOF order | sway, surge, heave (mm), yaw, roll, pitch (degrees). Used in the ini, the protocol and the recordings. |
| Config folder | `%LOCALAPPDATA%\OpenVR-MotionCompensation` unless `OVRMC_CONFIG_DIR` is set. |
