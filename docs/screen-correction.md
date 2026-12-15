# Screen correction for monitor users

This page describes `ovrmc-screen`: what it does, the model behind it, the two ways to set it up,
the per-axis options, smoothing, mixing, the four outputs, profiles, the command line and its
limits.

> **Status.** The model, the outputs and the client DLLs are covered by automated tests. None of
> the outputs (FreeTrack, TrackIR, vJoy, UDP) has been tried with a real game yet. Expect to
> adjust axis signs and factors per game.

## Concept

On a motion rig with fixed monitors, the rig and you move while the screens stand still. The
physical cockpit around you tilts; the cockpit drawn on the screens does not. `ovrmc-screen`
(the idea is the one known from ScreenWay) reads the rig pose from your motion software and feeds
the game a head-tracking pose that is the exact opposite of the rig's motion. The game moves its
camera accordingly, and the virtual cockpit moves on screen the way the physical one moves in
front of the screens.

It needs neither SteamVR nor opentrack. It reads the same telemetry blocks as the VR driver:

| Source | Shared memory |
|---|---|
| FlyPT Mover / SimHub | `Local\motionRigPose` |
| Sim Racing Studio | `Local\SimRacingStudioMotionRigPose` |
| Yaw VR | `Local\YawVRGEFile` |
| Roto VR | `Local\RotoVrMotionRigPose` |

The engine runs at 250 Hz in its own thread. Telemetry and model are live even while the outputs
are stopped, so you can watch the numbers before a game is involved.

## The model

Frame: origin at the rig's centre of rotation (COR), +X right, +Y up, −Z forward, fixed in the
room. The telemetry gives the rig pose `(R, t)` in that frame.

| Symbol | Meaning |
|---|---|
| `L` | Eye point relative to the COR, in the rig. At neutral it is also the eye position in the room. |
| `d` | Displacement of the eye relative to the fixed screens. |

```
d = t + (R − I) · L

head rotation     =  R⁻¹
head translation  =  R⁻¹ · (−d)
```

Composed with the car pose `(R, t)`, this head pose leaves the virtual camera at the neutral eye
point with the room's orientation. That is the physically correct correction.

The output uses opentrack's axis convention:

| Axis | Unit | Positive |
|---|---|---|
| TX | cm | left |
| TY | cm | up |
| TZ | cm | back |
| Yaw | degrees | right |
| Pitch | degrees | up |
| Roll | degrees | tilt left |

Per tick, in this order:

1. Read telemetry. Multiply by the gains. Delay by the latency if it is positive.
2. Rig pose from the telemetry (same conversion as the VR driver), minus the constant pitch.
3. Physically correct head pose from `L` (formulas above).
4. Multiply each axis by its **compensation factor** and by the profile's **master gain**.
5. Optional **mixing**: add `−atan(d_x / D) × mix_yaw` to yaw and `−atan(d_y / D) × mix_pitch` to
   pitch, also multiplied by the master gain.
6. Per output axis: pick the **source** axis, subtract the **centre**, **invert (before the
   curve)**, **smooth**, apply the **mapping curve**, add the **zero offset**, **invert output**,
   **limit**.
7. Send to the outputs that are open. While paused, the neutral pose is sent.

A telemetry latency that is negative (telemetry behind the rig) cannot be undone here; the samples
pass through unchanged.

## The program

<img src="images/screen-home.png" alt="Home page" width="600">

| Page | Purpose |
|---|---|
| Home | Profile selection (New, Duplicate, Rename, Delete), **Start** / stop the outputs, **Centre**, **Pause**, live telemetry, live output, state of each output, profile notes. |
| Set up | Route A and route B, described below. |
| Axes | Per-axis options and the mapping curve editor. |
| Smoothing | Filter choice and parameters. |
| Geometry | Point of rotation, telemetry source, screen and game camera, mixing, live eye displacement. |
| Outputs | FreeTrack / TrackIR, registration, vJoy, UDP. |
| Test | Test signal generator. |
| Options | Start-up behaviour, global hotkeys, about. |

**Quick start** (top of the Home page) is the whole setup as four large steps: pick your screen, connect
the game, match your rig, start. Each step shows where it stands and opens its page. **Hide** puts it
away once everything works; **Show quick start** brings it back.

**Master gain** (Home page) scales all compensation of the profile: every axis and the mixing. 100 %
is physically correct, 0 % sends nothing, up to 200 %. Use it to dial the overall effect up or
down without touching the per-axis factors; it is saved per profile.

**Centre** takes the current pose as neutral. Use it with the rig parked. **Pause** keeps the
outputs open and sends the neutral pose.

Global hotkeys (Options page) work while the game has the focus. Defaults: `CTRL+ALT+C` centre,
`CTRL+ALT+S` enable / disable, `CTRL+ALT+PGUP` / `CTRL+ALT+PGDN` master gain up / down by 5 %. Write them like `CTRL+ALT+C`, `SHIFT+F9`, `CTRL+NUM5`; `NONE`
disables one.

## Setup route A: use the VR calibration

<img src="images/screen-setup.png" alt="Set up page" width="600">

If you ran the VR setup wizard on this rig, everything needed is already known. On the Set up
page press **Import from VR calibration**. It reads the driver's ini and copies into the current
profile:

- the telemetry source (`tracker.type`);
- the six gains and the latency;
- the constant pitch;
- the eye point `L`, computed from the centre-of-rotation offsets. The headset stood where your
  eyes are now, so `L` is the inverse of "COR as seen from the headset":
  `L = Ry(−offset_yaw) · (−c)` with `c = (right, −down, −forward) / 100`.

The page then states the geometry in words and what it implies, for example "At 5° pitch your eyes
move 54 mm, at 5° roll 52 mm, at 5° yaw 18 mm relative to the screens."

Messages you may see:

| Message | Meaning |
|---|---|
| "No VR calibration found (… does not exist)" | The driver's ini is not there. Run the VR wizard or use route B. |
| "The VR setup uses a physical tracker as its reference…" | There is no telemetry calibration to import. Use route B. |
| "Note: all centre-of-rotation offsets in the VR setup are zero - has the wizard been run?" | The ini exists but holds no calibration. |

Then fine-tune with route B if a game needs it.

## Setup route B: by eye

Five steps on the Set up page. For each axis, move the rig with your motion software's own test
and compare a cockpit edge on screen with the real rig. The built-in **test signal** moves only
the picture, not the rig. It is handy to see direction and size without moving the rig.

| Step | Do this |
|---|---|
| 1. Output and binding | Choose FreeTrack, TrackIR or vJoy. Press Start on the Home page. Enable head tracking in the game. FreeTrack and TrackIR need the client files registered (Outputs page). For vJoy, bind the axes in the game with the output-axis pulse on the Test page. |
| 2. Roll | Run a roll test. If the picture tilts the wrong way or by the wrong amount, change **Roll compensation** (negative reverses). Then change **Pivot below your eyes** until the cockpit no longer slides sideways while the rig rolls. |
| 3. Pitch | Set **Pitch compensation** first. Then move the pivot fore / aft (**Pivot behind your eyes**) until the cockpit no longer rises and falls with the pitch. The pivot height changes how much it moves towards and away from you. |
| 4. Yaw | For rigs with a yaw or traction-loss axis: set **Yaw compensation**, then the fore / aft pivot position until the cockpit no longer slides sideways. |
| 5. Heave, sway, surge | Set each linear compensation (TY, TX, TZ) until the cockpit stays put. For games without positional head tracking, switch these off on the Axes page and use the mixing on the Geometry page. |

Do roll before pitch: the roll test fixes the pivot height, which the pitch test then relies on.

The pivot steppers change the *fine trim*, which is added to the measured or imported eye point.
An import (route A) clears the trim.

### The test signal

Test page, or the "Run … test signal" buttons in route B.

| Setting | Options |
|---|---|
| Drive | "Rig motion (through the whole model)": a pretend rig movement goes through geometry, factors, smoothing and curves. "Output axis": one output axis is driven directly and all others are held at zero. |
| Axis | Rig: sway, surge, heave, yaw, roll, pitch. Output: TX … Roll. |
| Shape | Pulse (+A, 0, −A, 0, a quarter period each) or sine. |
| Amplitude | Rig: mm or degrees. Output: cm or degrees. Route B uses 4° for rotations and 30 mm for translations. |
| Period, Countdown, Duration | Default 4 s per cycle, 3 s countdown, 20 s duration. Duration 0 runs until stopped. |

The countdown gives you time to switch to the game. The output-axis pulse is the tool for binding
vJoy axes: a game's "move the axis you want to assign" dialog then sees exactly one axis moving.

## Axes page

Each of the six output axes has:

| Option | Meaning |
|---|---|
| Enabled | Off: the axis outputs 0. |
| Compensation | Factor from −2.5 to 2.5. 1 = physically correct, 0 = none, negative reverses the direction. |
| Source | Which of the six model values feeds this output, or "Disabled". Lets you swap axes for games that use them differently. |
| Zero offset | Added after the curve (cm or degrees). |
| Output limit ± | Clamp. "none" = no clamp. |
| Max input / Max output | The range of the mapping curve. |
| Invert (before the curve) | Flip the sign of the input. |
| Invert output | Flip the sign of the result. |
| Separate curve for negative input | Use a second curve for negative input instead of mirroring the first. |

### The mapping curve

<img src="images/screen-axes.png" alt="Axes page with the mapping curve" width="600">

The curve maps input (horizontal) to output (vertical). It is opentrack's spline: you place
control points for positive input, they are joined by a smooth (Catmull-Rom) curve, and the curve
is mirrored for negative input unless you enabled the separate curve. With no points the curve is
a straight line from (0, 0) to (max input, max output).

The defaults are linear 1:1 everywhere: 75 cm for translations, 90° for pitch, 180° for yaw and
roll. The model already produces physically scaled values, so the curve is only for deliberate
shaping, for example a small dead zone or a softer response near the centre.

Editing: click to add a point, drag to move it (a point cannot be dragged past its neighbours),
right-click or double-click a point to remove it. The dashed line is 1:1 and the green dot is the
live value. **Reset to straight line** deletes all points. Use the "Positive input" /
"Negative input" switch when the separate curve is enabled. The live read-out below shows current
input → output.

## Smoothing page

Rig telemetry is usually clean. Start with no filter: every filter adds lag, and lag here means
the cockpit on screen trails the physical one.

| Filter | Behaviour | Parameters (defaults, ranges) |
|---|---|---|
| None | Output follows the telemetry directly (after the configured latency). | |
| Smoothness | One-pole low-pass. Lag equals the time constant. | Rotation 0.05 s, translation 0.05 s (0 – 5 s) |
| EWMA | opentrack's filter. Estimates the noise level; smooths more when still, less when moving. | Min 0.02 s, max 0.7 s (0.01 – 1), curve 0.8 (0.1 – 5) |
| Accela | opentrack's filter with its default response curves. Speed grows with the distance to the target; small moves inside the dead zone are ignored. | Rotation 1.5 (0.05 – 2.5), translation 1.0 (0.05 – 1.5), rotation dead zone 0.03° (0 – 0.2), translation dead zone 0.1 cm (0 – 1) |

If your motion software leaks haptic vibration into the pose, a short Smoothness or an Accela
dead zone removes it at the cost of a little lag.

## Geometry page

<img src="images/screen-geometry.png" alt="Geometry page" width="600">

**Point of rotation.** Where your eyes are relative to the rig's centre of rotation: above, in
front of, and right of the pivot, each as a measured / imported value plus a fine trim, in cm.

**Telemetry source.** "Automatic" uses the VR setup's source when that is a telemetry type, and
otherwise the first telemetry block that exists (FlyPT/SimHub, SRS, Yaw, Roto VR). "Same as the VR
setup" follows the driver's ini strictly. Or pick one. Also here: latency (how long the rig lags
the telemetry), constant pitch, and the six telemetry gains (1 = as published, negative inverts).

**Screen and game camera.** The screen layout, its size, your distance and the game's field of
view. From these the page tells you the physically correct FOV, at what distance the game
currently renders as if you sat, and how much of your view the screens cover. If the game's FOV
differs from the correct one, set it in the game or compensate with the axis factors.

| Field | Meaning |
|---|---|
| Your screen | Optional: search the top rated monitors and TVs (the [Monitor Planner](https://monitorplanner.simmsp.com/)'s list: bezel and curve measured by RTINGS, sizes from the makers) and pick yours, then its size. Fills in screen width and height, bezel gap and curve radius; a curved monitor turns one flat screen into one curved screen. Change any of those values and the pick clears. |
| Screens | One flat screen, triple screens, or one curved screen. |
| Screen width | Visible picture width. Triple: of one screen. Curved: measured straight from edge to edge. |
| Screen height | Visible picture height. Needed when the game's FOV is vertical. |
| Eye-to-screen distance | From your eyes to the middle of the (centre) screen. |
| Bezel gap | Triple only: the gap between the pictures of two neighbouring screens, both bezels together. |
| Side screen angle | Triple only: how far the side screens are turned towards you; 0 = all three in a line. |
| Curve radius | Curved only: from the monitor's specification, 1000R = 100 cm, 1800R = 180 cm. |
| Game FOV is | Horizontal (one screen), horizontal across all three screens, or vertical. |
| In-game FOV | The value set in the game. |

**Which FOV type.** Many sims set a vertical FOV; others a horizontal one. A game with its own
triple-screen mode renders each screen separately: its FOV is per screen ("Horizontal, one
screen" or "Vertical"), and you also enter the side angle and bezel there — the page repeats the
values to use. A game without triple-screen support, run across three screens through the graphics
driver (NVIDIA Surround, AMD Eyefinity), renders one wide image: choose "Horizontal, across all three
screens".

**How it is calculated.** The game's picture is spread evenly over the screen surface, so the
picture is life size where you look straight ahead when the size the game's FOV value spans, seen
from your distance, subtends exactly that FOV:

```
extent  = width                            one flat screen, or each screen of a triple
        = 3 · width + 2 · bezel            one image across triple screens
        = 2 · R · asin(width / (2 · R))    curved screen: the arc length
        = height                           vertical FOV (any layout)
D_game      = extent / (2 · tan(game_fov / 2))      distance at which the game image is life size
correct FOV = 2 · atan(extent / (2 · eye_distance))
```

The coverage is the horizontal angle from your eyes to the outer edges: for triples, the side
screen is hinged at the centre screen's edge (plus the bezel) and turned by the side angle; for a
curved screen the edges come towards you by `R · (1 − cos(asin(width / 2R)))`.

Limits of the model: on a curved screen a flat game image is life size in the middle and slightly
compressed towards the edges; one wide image on angled side screens is life size only on the
centre screen. Screen correction works with the middle of the view, where these effects are
smallest.

**Translation → rotation mixing.** For games that accept only head rotation. The eye's sideways
and vertical displacement is turned into the yaw and pitch that would shift the picture by the
same amount on the screen:

```
D = D_game (see above)      distance at which the game image is life size
yaw   += −atan(d_x / D) · mix_yaw
pitch += −atan(d_y / D) · mix_pitch
```

It needs the screen size and the in-game FOV. The page shows what 1 cm of eye movement becomes in
degrees. This is an approximation: a rotation shifts the whole picture, a real translation shifts
near objects more than far ones.

## Outputs page

<img src="images/screen-outputs.png" alt="Outputs page" width="600">

Any combination can be enabled. A failing output is reported and does not stop the others.

**Update rate** (top of the page, per profile): how many times per second the telemetry is read
and a pose is sent, 30 – 1000 Hz, default 250. Best at the game's own physics or frame rate, e.g.
333 Hz for Assetto Corsa. The measured rate is shown next to it and on the Home page.

### FreeTrack 2.0

Writes the FreeTrack shared memory (`FT_SharedMem`, mutex `FT_Mutext`) the way opentrack does.
Games load `freetrackclient64.dll` (or the 32-bit `freetrackclient.dll`) to read it. They find the
DLL through a registry entry; see [Registering the client DLLs](#registering-the-client-dlls).

### TrackIR-compatible interface

Uses the same shared memory plus this project's own client DLLs, `NPClient64.dll` and
`NPClient.dll`, which games that support TrackIR load.

**Per-game keys.** Games on the newer "enhanced" form of that interface expect every frame to be
scrambled with a key of their own. **No keys are shipped with this program.** Without one, a game
is served key-free, which is what most games expect. By the list the opentrack project publishes,
the games that do expect a key include rFactor 2, Project CARS 2, DiRT 2 / 3, DCS, IL-2 Great
Battles, Elite Dangerous, Star Citizen and ArmA 3; iRacing, Assetto Corsa, ACC, RaceRoom, Le Mans
Ultimate, BeamNG, the truck simulators, MSFS and X-Plane do not. This has not been checked game by
game here.

For a game that needs a key you have three ways:

| Way | How |
|---|---|
| Fetch opentrack's list | Outputs page, "Get the game list from opentrack…". After you confirm, the file is downloaded from opentrack's repository on GitHub into your settings folder (`trackir-game-list.csv`) and used from then on. "Remove it" deletes it. |
| Use a list of your own | Put a file in the same format at that path, or name one per profile with `out.game_list` in `ScreenCorrection.ini`. |
| Go through opentrack | Enable the UDP output here, select "UDP over network" as opentrack's input, and let opentrack talk to the game. |

**The `TrackIR.exe` stand-in.** A few games only switch head tracking on while a process of that
name runs. "Also start a TrackIR.exe stand-in" (off by default, per profile) starts a small program
that does nothing else. Only the process started by `ovrmc-screen` is ever terminated by it.

When a game connects, the Home and Outputs pages show its id, and its name if a game list is
present.

Provenance, in short: the NPClient DLLs and `TrackIR.exe` are written from scratch for this
project. No NaturalPoint software, SDK or header was used. Three items must match the original
interface bit for bit, or games reject the DLL: two signature strings, the frame checksum and an
XOR pass. They are isolated in `src/screen/clients/np_interop.h`. The full statement is in
[src/screen/THIRD-PARTY.md](../src/screen/THIRD-PARTY.md). This component is not affiliated with
or endorsed by NaturalPoint Inc.; "TrackIR" is their trademark. A build with
`-DOVRMC_BUILD_NPCLIENT=OFF` leaves these pieces out, and the TrackIR checkbox is then disabled.

### Registering the client DLLs

A game finds the tracker's client DLL through the registry:

| Interface | Registry value |
|---|---|
| FreeTrack | `HKEY_CURRENT_USER\Software\Freetrack\FreetrackClient` → `Path` |
| TrackIR | `HKEY_CURRENT_USER\Software\NaturalPoint\NATURALPOINT\NPClient Location` → `Path` |

The value is the program's folder with forward slashes and a trailing `/`. Other head-tracking
software (opentrack, TrackIR's own software) uses the same two values, so only one can be
registered at a time. Choose under "Register client files":

| Mode | Behaviour |
|---|---|
| Never (I register myself) | The registry is not touched. |
| Only while outputs run (restore afterwards) | The previous values are remembered, replaced while the outputs run, and put back when they stop. |
| Permanently | Written once and left. |

Tick FreeTrack and / or TrackIR to choose which of the two values is managed. **Register now**
writes immediately. **Unregister / restore previous** puts back what was there before (and deletes
the value if there was none). Do this before uninstalling or moving the program folder.

32-bit games need the 32-bit DLLs (`freetrackclient.dll`, `NPClient.dll`). They are built when the
x86 MSVC toolset is installed and live in the same folder.

### vJoy

Feeds a virtual joystick instead of a head-tracking interface. Use it for games that have no
head-tracking support but let you bind look or head-movement axes.

Requirements: vJoy installed separately, with a device that has the axes you map. Nothing of vJoy
is shipped; the installed `vJoyInterface.dll` is loaded at run time (location from the registry,
then `C:\Program Files\vJoy\x64`). Without it the page shows "vJoy is not installed".

| Setting | Meaning |
|---|---|
| Device | vJoy device number 1 – 16. The page shows whether it is free, owned or busy. |
| Rotation range | Degrees for full deflection: ±180 (default), 90, 45, 30, 20, 10. |
| Translation range | Centimetres for full deflection: ±50 (default), 25, 10, 5. |
| Axis map | For each of TX, TY, TZ, yaw, pitch, roll: the vJoy axis X, Y, Z, RX, RY, RZ, or none. Default: in that order. |

A value in `[−range, +range]` is mapped linearly onto the axis's full span, as opentrack's vJoy
output does. A smaller range gives finer resolution. On stop, the driven axes are centred and the
device is released.

Binding in a game: Test page → Drive "Output axis" → pick the axis → Start. Then use the game's
axis-assignment dialog. Set the game's axis sensitivity to linear and remove its dead zone. The
starter profile "vJoy look axes" uses ±45° and ±25 cm.

### UDP

Sends opentrack's UDP format: per packet six little-endian doubles x, y, z (cm), yaw, pitch, roll
(degrees). Default target `127.0.0.1:4242`. Anything that accepts opentrack's "UDP over network"
output can receive it, including opentrack itself on another machine.

## Game profiles and automatic switching

Most games read head tracking the standard (opentrack) way, so one profile set up for your rig
serves all of them. Some games read an axis with the opposite sign. For those, make a game profile
that inverts that axis, and let the program switch to it while the game runs.

- **Default profile = standard games.** Set the profile you use most for a game that follows the
  standard convention, with no game-specific inversions.
- **Game profile.** List the game's executable names (for example `acs.exe`) and/or the TrackIR id it
  reports under **Use for games** on the Home page. **Add connected game** fills in the id of the
  TrackIR game connected right now.
- **Automatic switching** (Home page, on by default): every 2 s the program looks at the running
  processes and the connected TrackIR game. When a game listed in a profile runs, that profile is
  selected; when the game closes, the profile you had chosen before comes back. Executable names
  are checked before TrackIR ids; when several profiles match, the first in the list wins.
- **Choosing by hand** while a game profile is active keeps your choice until that game closes.
- **Known games.** When a game from the built-in table runs and no profile lists it, the Home page
  offers **Create "<game>" profile**. It copies the profile you chose (rig settings included) and
  applies that game's inversions on top, so create it from a standard profile.
- While a game profile is active, the settings file keeps the profile to return to as
  `active_profile`, so the next start does not begin on a game's profile.
- Rig settings (gains, eye point, smoothing) are copied, not shared: after recalibrating the rig,
  update the game profiles too (or delete and re-create them).

Built-in table (only games whose behaviour is known):

| Game | Executables | TrackIR id | Inverted | Source |
|---|---|---|---|---|
| Assetto Corsa | `acs.exe`, `acs_x86.exe` | 1002 | Roll | Measured on a rig, Dec 2026: yaw, pitch, TX, TY, TZ standard, roll reversed. The game reports TrackIR id 1002, which opentrack's game list names "Lock-On: Modern Air Combat". |

The NPClient DLLs pass every axis through unchanged, exactly as opentrack's do, so a game that
reads an axis the other way does so with opentrack too. Research into other games found no other
confirmed mismatch; reports for Assetto Corsa Competizione (2019) say yaw and pitch were inverted,
unverified for current versions. See [game-axis-conventions.md](game-axis-conventions.md) for the
sources. To check a game yourself, use the Test page's **Output axis** pulses: + yaw must look
right, + pitch up, + roll tilt the head left, + TX move left, + TY up, + TZ back.

## Profiles and the settings file

Settings live in `ScreenCorrection.ini` in the config folder (see
[configuration.md](configuration.md#files-and-folders)). The file has an `[app]` section and one
`[profile:<name>]` section per profile. It is written atomically. Edit it through the program;
the keys are listed here for reference.

Three starter profiles are created on first run. They are starting points, not per-game claims.

| Profile | Content |
|---|---|
| Default | Full 6-DOF correction through FreeTrack. For games with positional head tracking. |
| Rotation only | Translation axes off, mixing on. For games that accept head rotation only. Needs the screen size and in-game FOV. |
| vJoy look axes | FreeTrack off, vJoy on, ranges ±45° and ±25 cm. |

`[app]`:

| Key | Default | Meaning |
|---|---|---|
| `active_profile` | `Default` | Selected profile. |
| `start_minimized` | 0 | Start minimised to the tray. |
| `auto_start` | 0 | Start the outputs when the program starts. |
| `show_guide` | 1 | Show the quick start steps on the Home page. |
| `auto_switch` | 1 | Select game profiles automatically (see Game profiles). |
| `hotkey_centre`, `hotkey_toggle` | `CTRL+ALT+C`, `CTRL+ALT+S` | Global hotkeys. `NONE` disables. |
| `hotkey_gain_up`, `hotkey_gain_down` | `CTRL+ALT+PGUP`, `CTRL+ALT+PGDN` | Master gain ±5 %. |
| `registration` | 0 | 0 = off, 1 = only while running, 2 = permanent. |
| `register_freetrack`, `register_npclient` | 1, 1 | Which registry values are managed. |
| `reg_saved`, `reg_prev_*` | | Registry values found before registering, for the restore. Do not edit. |

`[profile:<name>]`:

| Key | Default | Range | Meaning |
|---|---|---|---|
| `notes` | | | Free text. |
| `games` | | | Executables this profile is selected for, `a.exe; b.exe`. |
| `trackir_ids` | | | TrackIR game ids this profile is selected for, `1002; 2015`. |
| `update_rate` | 250 | 30 – 1000 Hz | Poses sent per second; best at the game's physics or frame rate (Assetto Corsa: 333). |
| `master_gain` | 1 | 0 – 2 | Scales all compensation (1 = physically correct). |
| `source` | `auto` | `auto`, `main`, `flypt`, `srs`, `yaw`, `rotovr` | Telemetry source. |
| `gain` | `1 1 1 1 1 1` | | Gains: sway surge heave yaw roll pitch. |
| `latency` | 0 | −1 – 1 s | Rig lag behind the telemetry. |
| `constant_pitch` | 0 | −180 – 180° | |
| `geometry_from_vr` | 0 | bool | Informational: the eye point was imported. |
| `eye_forward`, `eye_up`, `eye_right` | 0 | −500 – 500 cm | Eye point relative to the pivot. |
| `trim_forward`, `trim_up`, `trim_right` | 0 | −200 – 200 cm | Fine trim. |
| `screen_layout` | `single` | `single`, `triple`, `curved` | Screen arrangement. |
| `screen_width`, `screen_height`, `eye_distance` | 0 | 0 – 2000 cm | 0 = unknown. Curved: width straight edge to edge. |
| `bezel` | 0 | 0 – 50 cm | Triple: gap between neighbouring pictures. |
| `side_angle` | 0 | 0 – 89° | Triple: side screens turned towards you. |
| `curve_radius` | 0 | 0 – 10000 cm | Curved: 1000R = 100. 0 = treated as flat. |
| `game_fov_type` | `horizontal` | `horizontal`, `horizontal_total`, `vertical` | What `game_fov` measures. |
| `game_fov` | 0 | 0 – 179° | 0 = unknown. |
| `mix_enabled`, `mix_yaw`, `mix_pitch` | 0, 1, 1 | ±2.5 | Mixing. |
| `<axis>.enabled`, `.factor`, `.source`, `.invert_pre`, `.invert_post`, `.zero`, `.limit`, `.max_input`, `.max_output`, `.asymmetric`, `.points`, `.points_alt` | | | Per axis, `<axis>` = `tx`, `ty`, `tz`, `yaw`, `pitch`, `roll`. Points are `x,y; x,y; …`. |
| `filter` | `none` | `none`, `smoothness`, `ewma`, `accela` | |
| `smooth_*`, `ewma_*`, `accela_*` | | see Smoothing | Filter parameters. |
| `out.freetrack`, `out.trackir`, `out.vjoy`, `out.udp` | 1, 0, 0, 0 | bool | Outputs. |
| `out.vjoy_device` | 1 | 1 – 16 | |
| `out.vjoy_axes` | `0 1 2 3 4 5` | −1 – 5 each | vJoy axis for TX TY TZ yaw pitch roll. |
| `out.vjoy_translation_range`, `out.vjoy_rotation_range` | 50, 180 | 1 – 600 cm, 1 – 180° | |
| `out.udp_host`, `out.udp_port` | `127.0.0.1`, 4242 | port 1 – 65535 | |

## Command line

| Option | Effect |
|---|---|
| `--start` | Start the outputs on launch. |
| `--minimized` | Start minimised to the tray. |
| `--profile <name>` | Select this profile. |
| `--selftest [seconds]` | Headless: run the engine for N seconds (default 5) and print live values. Reads the telemetry read-only. The only output opened is FreeTrack on private object names. No registry, no vJoy, no UDP, no `TrackIR.exe`. |
| `--screenshot <dir>` | Render every page to a PNG, in the same sandbox, with a built-in demo profile. Nothing is saved. |

`--selftest` is a safe way to check that telemetry arrives and what the model makes of it.

## Limitations

- Not tried with any real game. Axis signs, scale and which interface a game honours differ per
  game.
- The correction can only be as good as the game's head tracking. Many games clamp head movement
  or ignore translation.
- Game-side smoothing of head tracking adds lag that this tool cannot remove.
- Only telemetry sources are supported. A physical tracker cannot be used as the source.
- A negative latency (telemetry later than the rig) is not corrected.
- FreeTrack and TrackIR registration is per user and shared with other head-tracking software.
- The field of view must be physically correct for an exact match; otherwise use the axis factors.
