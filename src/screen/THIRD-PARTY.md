# Third-party material in `src/screen`

The screen-correction component ports parts of **opentrack** (<https://github.com/opentrack/opentrack>)
and ships one of its data files. opentrack's own code is under the ISC licence; the notices below are
reproduced from `OPENTRACK-LICENSING.txt`, `3rdparty-notices/FACETRACKNOIR-COPYING.txt` and the
per-file headers, and are also kept at the top of each ported file.

## ISC-licensed code ported from opentrack

| Here | From opentrack | Copyright |
| --- | --- | --- |
| `spline.h`, `spline.cpp` | `spline/spline.hpp`, `spline/spline.cpp`, `spline/axis-opts.*` | (c) 2012-2019 Stanislaw Halik |
| `model.cpp` (order of the per-axis operations), `profile.*` (per-axis options) | `logic/pipeline.cpp`, `spline/axis-opts.*` | (c) 2012-2018 Stanislaw Halik; originally written by Wim Vriend |
| `filters.cpp` - Accela | `filter-accela/ftnoir_filter_accela.cpp`, `accela-settings.hpp` | (c) 2012-2016 Stanislaw Halik |
| `filters.cpp` - EWMA | `filter-ewma2/ftnoir_filter_ewma2.cpp` | (c) 2014 Donovan Baarda |
| `outputs.cpp` - FreeTrack writer | `proto-ft/ftnoir_protocol_ft.cpp` | (c) 2013-2015, 2017 Stanislaw Halik; (c) 2015 Wim Vriend |
| `outputs.cpp` - game table reader | `csv/csv.cpp` | opentrack project (Stanislaw Halik) |
| `outputs.cpp` - vJoy scaling / axis map | `proto-vjoystick/vjoystick.cpp` | (c) 2016 Stanislaw Halik |
| `clients/fttypes.h`, `clients/freetrackclient.c` | `freetrackclient/fttypes.h`, `freetrackclient/freetrackclient.c` | (c) 2015 Wim Vriend (FaceTrackNoIR); translated from the FreeTrack team's Delphi sources |
| `app/curve_widget.*` (behaviour of the curve editor; written anew for this project) | `spline/spline-widget.cpp` | (c) 2012-2019 Stanislaw Halik |

```
Copyright (c) 2012-2019 Stanislaw Halik <sthalik@misaki.pl>
Copyright (c) 2014 Donovan Baarda <abo@minkirri.apana.org.au>
Copyright (c) 2015 Wim Vriend

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

FaceTrackNoIR notice (opentrack is a fork of FaceTrackNoIR,
<http://facetracknoir.sourceforge.net/home/default.htm>):

```
Copyright (c) 2015, Wim Vriend

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.
```

## Game list (per-game interface keys): not included

No list of game ids and interface keys is part of this project or its packages. Games are served
key-free unless the user supplies a list. The program can, on the user's request and after saying
what it is, download the list the opentrack project publishes
(`settings/facetracknoir supported games.csv` in <https://github.com/opentrack/opentrack>) into the
user's own settings folder. That file is opentrack's and stays under their terms; it is never
redistributed by this project. The reader for its format (`outputs.cpp`) is listed above.

## TrackIR ("NPClient") interface - provenance of `clients/npclient.cpp` and `clients/np_interop.h`

`NPClient64.dll` / `NPClient.dll` and `TrackIR.exe` are **our own code, written from scratch**.
They are not ports: opentrack's `contrib/npclient/npclient.c` (which opentrack credits to the
linuxtrack project, "uglyDwarf", and describes as a clean-room implementation) carries no licence
grant, so it was read **for interface facts only** and none of its code was copied. The facts used:

* the exported function names, ordinals (1..21) and signatures of the NaturalPoint client DLL, and
  which of them games call;
* the layout of the 68-byte frame returned by `NP_GetData` and of the 400-byte signature block;
* the value scaling (radians x 16383 / pi, millimetres x 16383 / 500, clamped to +-16383);
* the handshake through the FreeTrack shared memory (`GameID` written by the client, key table and
  `GameID2` echoed by the tracker);
* the interface version reported by `NP_QueryVersion` (0x0500).

Three items have to match the original interface **bit for bit**, otherwise games reject the DLL.
They are isolated in `clients/np_interop.h` and marked as such:

* the two signature texts returned by `NP_GetSignature` (short fixed strings a game compares
  against; they contain the name "EyeControl Technologies", NaturalPoint's former name - they are
  identifiers required by the interface, not a claim of origin or endorsement);
* the TrackIR 5 frame checksum;
* the byte-wise XOR pass ("enhanced" interface) keyed with the per-game table.

The checksum and XOR routines were re-implemented here from their arithmetic definition; being
deterministic algorithms with a single correct output, they necessarily compute the same thing as
any other interoperable implementation. No NaturalPoint software, SDK or header was used. This
component is not affiliated with or endorsed by NaturalPoint Inc.; "TrackIR" is their trademark.

## vJoy

Nothing of vJoy is redistributed. The installed `vJoyInterface.dll` is loaded at run time through
function prototypes declared in `outputs.cpp` from the vJoy SDK's public documentation.

## Qt

`ovrmc-screen` links dynamically against Qt 6 (LGPL-3.0); the Qt runtime DLLs are copied next to
the program by `windeployqt`.
