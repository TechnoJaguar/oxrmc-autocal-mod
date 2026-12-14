# Third-party notices

This project contains code ported from, and builds against, other people's work. This page lists
it. The screen-correction component has its own list in
[src/screen/THIRD-PARTY.md](src/screen/THIRD-PARTY.md).

## OpenXR-MotionCompensation (OXRMC)

<https://github.com/BuzzteeBear/OpenXR-MotionCompensation> — Copyright (c) 2022 Sebastian Veith
("BuzzteeBear"); its API-layer framework Copyright (c) 2022 Matthieu Bucchianeri, Sebastian Veith
(MIT). The project is published under the GNU Lesser General Public License, version 2.1.

Parts of the compensation engine in `src/core` are **ports of OXRMC source code**, rewritten from
DirectXMath to this project's own math types and changed as noted:

| Here | Ported from OXRMC | Changes |
|---|---|---|
| `src/core/compensator.cpp`, `computeCor()` | `VirtualTracker::GetForwardView()` and `ApplyOffsets()` | Pitch and roll composed in the order of `rigPose()`, see `docs/developer/math.md` |
| `src/core/virtual_tracker.cpp`, `VirtualTracker::rigPose()` and the telemetry layouts | `DataToPose()` of the virtual trackers (Yaw, SRS, FlyPT, Roto VR) | Double precision, one function for all sources |
| `src/core/modifier.cpp`, `modifier.h` | `modifier.cpp` (pose modifier) | Applied to a correction instead of to OpenXR poses |
| `src/core/stabilizer.cpp`, `stabilizer.h` | `BiQuadStabilizer` (`filter.cpp`) | Coefficients follow the measured sample rate instead of an assumed 600 Hz |
| `src/core/filters.h` | The EMA / DEMA / TEMA and slerp filter recurrences and their strength semantics (`filter.cpp`) | Made independent of the sample rate |

The following follow OXRMC's design without being ports of its code: the names of the ini keys, the
default keyboard shortcuts, the set of user actions, and the list of supported motion software.

As the Lesser GPL permits (version 2.1, section 3), these ported parts are distributed here under
the terms of the GNU General Public License, version 3, like the rest of this project (see
[LICENSE](LICENSE)). The copyright in them remains with their author.

**Not derived from OXRMC:** the OpenXR API layer of this project (`src/xrlayer`) and the wizard's
OpenXR mode (`src/wizard/xr_overlay.*`). They were written against the OpenXR specification; OXRMC's
layer sources were not used for them. Where a file is a port, it says so at its top.

This project is not affiliated with or endorsed by the OXRMC project.

## OpenVR-MotionCompensation

<https://github.com/openvrmc/OpenVR-MotionCompensation> — GPL-3.0. This repository began as a fork
of it. The original sources are kept unchanged in `legacy/`; the current driver is a rewrite.

## Libraries

| Library | Licence | Use |
|---|---|---|
| OpenXR SDK (The Khronos Group) | Apache-2.0 | Headers for the layer; the static loader in the wizard. Fetched at configure time. |
| OpenVR SDK (Valve) | BSD-3-Clause | Driver and overlay headers, `openvr_api.dll` next to the wizard. |
| MinHook (Tsuda Kageyu) | BSD-2-Clause | Function hooking in the SteamVR driver. |
| Qt 6 | LGPL-3.0 | The wizard, the desktop app and the screen tool, linked dynamically. |