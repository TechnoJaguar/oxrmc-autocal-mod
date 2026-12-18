# Daily use

This page covers everything after setup: switching compensation on and off, re-centring,
auto-activation, keyboard shortcuts, audio cues, the filters, the pose modifier, controller
compensation, recording, the desktop app and the `ovrmc-ctl` command line.

## Activating and deactivating

| How | Action |
|---|---|
| Keyboard | `CTRL+INS` toggles. |
| Dashboard tab | "Motion compensation is ON / OFF". |
| Desktop app | **Activate** / **Deactivate** on the Main tab. |
| Command line | `ovrmc-ctl activate`, `ovrmc-ctl deactivate`, `ovrmc-ctl toggle`. |

Rules the driver applies when you activate:

- If it is not calibrated yet, it calibrates first. Sit normally with the rig at rest.
- It needs reference data no older than one second. Otherwise you hear the error buzz and the
  message reads "Cannot activate: no data from …".
- Changing `tracker.type` discards the calibration and deactivates.
- With a physical tracker, a change of the reference device discards the calibration
  ("Reference tracker changed; calibration discarded").

The driver deactivates by itself when reference data stops for longer than
`tracker.connection_timeout` (default 3 s): "Reference data lost for 3.0 s; motion compensation
deactivated". During shorter dropouts the last correction is held.

## Re-centring (calibrating)

`CTRL+DEL`, "Re-centre" on the dashboard tab, **Calibrate** in the desktop app, or
`ovrmc-ctl calibrate`.

What calibration does depends on the source:

| Source | Reference pose becomes |
|---|---|
| Physical tracker | The tracker's current pose. |
| Telemetry, reference pose not locked | The centre of rotation computed from the current headset pose and the stored offsets (`tracker.offset_*`). With `non_neutral_calibration = 1` the current rig telemetry is taken into account, so the rig does not have to be exactly level. |
| Telemetry, reference pose locked | The saved pose (`tracker.cor_*`), wherever the headset is. |

Calibrate with your head where it was during setup: against the seat, looking straight ahead. With
an unlocked telemetry reference, your head position *is* the measurement.

Locking and releasing: `CTRL+SHIFT+HOME` stores the current reference pose and reuses it from then
on; `CTRL+SHIFT+END` releases it. Both save the ini. Lock only when the tracking origin is the
same in every session (base stations). See the "One question" page in
[getting-started.md](getting-started.md#6b-one-question).

Re-running the full automatic calibration is only needed when something physical changed: seat
position, motion profile axis directions or scaling, different motion software.

## Auto-activate

With `[startup] auto_activate = 1` the driver activates by itself `auto_activate_delay` seconds
(default 10) after it first sees the headset. During the last ten seconds it plays a tick per
second if `auto_activate_countdown = 1`. If activation fails because no reference data is
arriving, it retries every 5 seconds, twelve times, then gives up with "Auto activation gave up:
no reference data".

Auto-activation calibrates if needed. With an unlocked telemetry reference that means your head
position at that moment is used, so be seated by then. This is why the wizard preselects
auto-activation only when the pivot is locked.

## Keyboard shortcuts

Shortcuts are polled by the driver itself. They work whenever SteamVR runs, whichever window has
the focus. A shortcut fires on key press. It does not fire if a `CTRL`, `SHIFT` or `ALT` key other
than its own and the fast modifier is held.

Hold the fast modifier (`ALT` by default) for big steps. The increase, decrease, offset and rotate
actions repeat while held, after 0.3 s, every 0.1 s.

| Default | Action name | What it does | Step (with `ALT`) |
|---|---|---|---|
| `CTRL+INS` | `activate` | Activate / deactivate | |
| `CTRL+DEL` | `calibrate` | Re-centre: set the reference pose | |
| `CTRL+SHIFT+HOME` | `lock_reference_pose` | Save the reference pose and reuse it | |
| `CTRL+SHIFT+END` | `release_reference_pose` | Stop reusing the saved pose | |
| `CTRL+PLUS` | `translation_increase` | Translation filter stronger | 0.05 (0.25) |
| `CTRL+MINUS` | `translation_decrease` | Translation filter weaker | 0.05 (0.25) |
| `CTRL+0` | `rotation_increase` | Rotation filter stronger | 0.05 (0.25) |
| `CTRL+9` | `rotation_decrease` | Rotation filter weaker | 0.05 (0.25) |
| `CTRL+BACKSLASH` | `toggle_stabilizer` | Vibration filter on / off | |
| `CTRL+CLOSEBRACKET` | `stabilizer_increase` | Vibration filter stronger | 0.05 (0.25) |
| `CTRL+OPENBRACKET` | `stabilizer_decrease` | Vibration filter weaker | 0.05 (0.25) |
| `CTRL+UP` | `offset_forward` | Move the reference pose forward | 1 cm (10 cm) |
| `CTRL+DOWN` | `offset_back` | … back | 1 cm (10 cm) |
| `CTRL+PGUP` | `offset_up` | … up | 1 cm (10 cm) |
| `CTRL+PGDN` | `offset_down` | … down | 1 cm (10 cm) |
| `CTRL+RIGHT` | `offset_right` | … right | 1 cm (10 cm) |
| `CTRL+LEFT` | `offset_left` | … left | 1 cm (10 cm) |
| `CTRL+PERIOD` | `rotate_right` | Turn the reference pose clockwise | 1° (10°) |
| `CTRL+COMMA` | `rotate_left` | … counter-clockwise | 1° (10°) |
| `CTRL+P` | `toggle_pose_modifier` | Pose modifier on / off | |
| not bound | `toggle_controllers` | Controller compensation on / off | |
| `CTRL+SHIFT+S` | `save_config` | Write the current settings to the ini | |
| `CTRL+SHIFT+L` | `reload_config` | Re-read the ini | |
| `CTRL+SHIFT+SEMICOLON` | `toggle_verbose_logging` | Debug-level log on / off | |
| `CTRL+SHIFT+PERIOD` | `toggle_recording` | CSV recording on / off | |
| `CTRL+SHIFT+T` | `log_tracker_pose` | Write tracker and reference pose to the log | |

Notes:

- The offset and rotate actions need a calibration ("Calibrate before adjusting the reference
  pose"). They move the live reference pose and update `tracker.offset_*` to match, so the next
  calibration lands on the same spot. With a locked pose the saved pose is updated too.
- Changes made with shortcuts are **not saved** until you press `CTRL+SHIFT+S`. Locking and
  releasing the reference pose are the exceptions: they save at once.
- Rebind in the `[shortcuts]` section of the ini; see
  [configuration.md](configuration.md#shortcuts).

## Audio cues

Short synthesised tones, played by the driver. Switch them off with
`[startup] audio_feedback = 0`.

| Sound | When |
|---|---|
| Rising two-tone | Activated |
| Falling two-tone | Deactivated |
| Single mid tone | Calibrated; automatic calibration solved |
| Double low buzz | Calibration failed; automatic calibration failed |
| Falling tones into a buzz | Reference data lost, compensation deactivated |
| High tick / low tick | A value went up / down |
| Double high tick / double low tick | The value is already at its maximum / minimum |
| Short rising chirp / falling chirp | Something toggled on / off |
| Three notes up | Configuration saved; reference pose locked |
| Three notes down | Configuration reloaded |
| Long low buzz | Error (cannot activate, save failed, …) |
| Single tick, once a second | Auto-activation countdown |
| Two low ticks then a high tone | Recording started |
| Two high ticks then a low tone | Recording stopped |

Every cue comes with a text message. It is shown on the dashboard tab, in the desktop app, by
`ovrmc-ctl status`, and written to `driver.log`.

## Filters

There are three independent stages between the raw reference and the correction:

```
telemetry or tracker pose
   └─► vibration filter (input stabilizer, per DOF)
          └─► translation filter + rotation filter
                 └─► pose modifier (tracker stage) ─► correction
```

Every filter trades smoothness for lag. Lag in the reference shows up as the picture following the
rig late, which is exactly what compensation is meant to remove. Use as little filtering as you
can.

### Vibration filter

<img src="images/dashboard-vibration-filter.png" alt="Vibration filter page" width="600">

In the ini and the upstream projects this is the *input stabilizer*. It is a second-order
Butterworth low-pass on each of the six telemetry values (for a physical tracker: on the tracker's
movement expressed as those six values), applied before everything else.

**When to use it.** Your motion software mixes fast haptic effects into the pose it publishes.
SimHub can do this, for example with traction loss. The rig shakes, the telemetry shakes, and
small timing differences turn that into visible jitter. Filter only the axes that carry the
effect.

**How to set it.**

- Dashboard tab → **Vibration filter**, or the wizard's last page. Toggle it on, set **Strength**
  with − / +, and pick the axes. Presets: "Traction loss (yaw + sway)" and "All axes". Changes
  apply at once and are saved after two seconds.
- Shortcuts `CTRL+BACKSLASH`, `CTRL+OPENBRACKET`, `CTRL+CLOSEBRACKET`.
- Desktop app, Filters tab: enable, strength and a factor per axis.
- ini: `[input_stabilizer]`.

**What the numbers mean.** For each axis the effective strength is `k = strength × factor`, capped
at 1. The cut-off frequency is `12.5 / (2k + 0.1) − 12.5 / 2.1` Hz:

| k | Cut-off |
|---|---|
| below 0.001 | Axis not filtered |
| 0.10 | about 36 Hz |
| 0.25 | about 15 Hz |
| 0.50 | about 5.4 Hz |
| 0.75 | about 1.9 Hz |
| 1.0 (or strength above 0.999) | **Axis blocked**: its value is held at zero |

The axis buttons on the vibration-filter page set the factor to 1 (filtered) or 0 (untouched).

**Trade-offs.** A low cut-off also delays real rig motion on that axis. A blocked axis is not
compensated at all. Start around 0.3–0.5 on the affected axes only, and stop when the jitter is
gone.

**The delay, and what the driver does about it.** For slow movement the filter delays an axis by
`0.225 / cut-off` seconds: about 6 ms at k = 0.10, 15 ms at 0.25, 42 ms at 0.50 and 118 ms at 0.75.
The automatic calibration cannot see this delay, because it records the telemetry unfiltered. With
a telemetry source whose rig reacts later than it is reported (`telemetry_latency_ms` above 0, the
usual case) the driver already holds each sample back by that time. A filtered axis is held back
less, by the filter's own delay, so the two do not add up. Only the part of the filter delay that
is longer than the rig's reaction time is left, and shows as the picture trailing fast moves. The
vibration filter page says how much that is for your rig. Measured on the simulated rig (reaction
time 65 ms, filter at 0.50 on all axes): 0.9 mm RMS left over with the filter off, 2.3 mm with the
filter on and no correction, 1.0 mm with the correction.

**Default.** The setup wizard switches the filter on at strength 0.5 on all axes unless you choose
otherwise on its "Test options" page. After the solve it lowers that default until the filter's
delay fits inside your rig's reaction time, or switches the filter off when the rig reacts as fast
as it is reported, and says so on the result page. A strength you set yourself is kept. The ini
default stays off.

### Translation and rotation filters

General smoothing of the reference position and orientation.

- **Strength** 0 to 1. 0 is off. 1 freezes the value at where it was. At 90 Hz, a strength `s`
  keeps the fraction `s` of the old value per sample; the driver rescales this to the actual
  sample interval.
- **Order** 1 to 3. Translation: single, double or triple exponential moving average (EMA, DEMA,
  TEMA). Higher orders follow steady motion with less lag but overshoot more. Rotation: one to
  three cascaded slerp stages; each stage adds smoothing and lag.
- **Vertical factor** multiplies the translation strength for the up/down axis only.

**When to use them.** With a physical tracker, whose pose carries tracking noise. The default
strength is 0.5 with order 2.

**When not to.** With motion-software telemetry. Applying an automatic calibration sets both
strengths to 0, because the telemetry is already smooth and the solved latency does not include
filter lag. If you raise them afterwards, expect the picture to trail the rig slightly.

Set them with `CTRL+PLUS` / `CTRL+MINUS` and `CTRL+0` / `CTRL+9`, under "Advanced" on the
vibration-filter page ("Position smoothing", "Rotation smoothing"), on the desktop app's Filters
tab, or in the ini.

### Built in, not adjustable

- **Glitch absorber** (physical tracker only). A sample more than 2 cm or 3° away from where the
  previous sample and its velocities predict is treated as a tracking jump. The jump is absorbed
  and fades out over about 60 ms, so a step becomes a short glide.
- **Timestamp alignment** (`[compensation] align_timestamps`). The reference is extrapolated to
  the time stamp of the headset pose using its velocities, by at most 50 ms. Leave it on.

## Pose modifier

`CTRL+P`, the Rig / COR tab of the desktop app, or `[pose_modifier]` in the ini. It scales the
compensation per axis. A factor of 1 leaves the axis alone, 0 removes compensation for that axis,
values in between compensate partly.

| Keys | Applied to |
|---|---|
| `tracker_roll`, `tracker_pitch`, `tracker_yaw`, `tracker_surge`, `tracker_sway`, `tracker_heave` | The reference movement relative to the reference pose. Affects every compensated device. |
| `hmd_roll` … `hmd_heave` | The correction as it is applied to the headset only. |

Use it when you deliberately want to feel part of the motion visually, for example keep a little
pitch. It is off by default.

## Controller compensation

By default only the headset is compensated. With `[startup] compensate_controllers = 1` (desktop
app: Advanced → "Compensate controllers / other trackers"; action `toggle_controllers`, not bound
to a key by default) controllers and other generic trackers get the same correction. Switch it on
when you hold controllers while seated in the rig, so virtual hands stay with the virtual cockpit.

The reference tracker itself is never compensated.

Related switches in `[compensation]`:

| Key | Effect |
|---|---|
| `rotation = 0` | Compensate translation only. |
| `zero_velocities = 1` | Report zero velocities for compensated devices instead of corrected ones. A legacy option; it disables SteamVR's pose prediction for them. |

## Recording

`CTRL+SHIFT+PERIOD`, **Record telemetry** in the desktop app, or
`ovrmc-ctl action toggle_recording`.

The driver writes `recording_<yyyy-mm-dd_hh-mm-ss>.csv` into the config folder at 100 rows per
second, and starts a new file every 36 000 rows (six minutes). Columns:

```
time, active,
sway, surge, heave, yaw, roll, pitch,              telemetry after gains (zeros for a physical tracker)
tracker_x .. tracker_roll,                         filtered reference pose
reference_x .. reference_roll,                     reference pose
delta_x .. delta_roll,                             applied correction
hmd_x .. hmd_roll                                  raw headset pose
```

Positions are in metres, angles in degrees (pitch, yaw, roll).

Separately, every automatic-calibration solve saves its own recording to
`autocal\recording_<yyyymmdd_hhmmss>.csv`: time, the six raw telemetry values, and the position
and quaternion of the headset (or probe). Attach that file when you report a calibration problem.

## The desktop app

`ovrmc-panel.exe`, installed with a shortcut named "OVRMC Desktop App" if you asked for one.
It talks to the driver through the control channel and shows "Driver not running —
start SteamVR" when there is none.

| Tab | Content |
|---|---|
| Main | Status badges (Driver, Hooked, Tracker, HMD, Active, Calibrated). Activate, Calibrate, Lock reference pose, Release. Reference source: type and device. Live table of tracker, reference and correction. Pose rate and time spent in the hook. Record telemetry. |
| Filters | Translation filter (strength, order, vertical factor), rotation filter (strength, order), input stabilizer (enabled, strength, factor per axis). |
| Rig / COR | Centre-of-rotation offsets with nudge buttons and a "x10 (fast)" option. Non-neutral calibration, constant pitch, connection timeout and check. Pose modifier factors. |
| Advanced | Master switch, controller compensation, rotation compensation, zero velocities, align timestamps. Auto-activation with delay and countdown. Audio feedback, verbose logging, Log tracker pose. Open the config folder. |

Bottom row: the driver's last message, **Reload config** and **Save config**.

Changes apply immediately. They are kept only when you press **Save config**. Settings the driver
does not report in its status are shown as stored in the ini file.

The app does not run the automatic calibration. Use the wizard for that.

## ovrmc-ctl

A command-line client for scripts, Stream Deck buttons and quick checks.

```
ovrmc-ctl status [--json] [--watch]   show the driver status
ovrmc-ctl devices                     list the devices the driver has seen
ovrmc-ctl activate | deactivate       switch motion compensation on / off
ovrmc-ctl toggle                      toggle motion compensation
ovrmc-ctl calibrate                   (re)set the reference pose
ovrmc-ctl action <name> [--fast]      trigger any action (see 'actions')
ovrmc-ctl actions                     list the action names
ovrmc-ctl set <section.key> <value>   change a setting
ovrmc-ctl reference <serial>          use the physical device <serial> as reference tracker
ovrmc-ctl save | reload               save / reload the configuration file
```

| Exit code | Meaning |
|---|---|
| 0 | OK |
| 1 | Usage error |
| 2 | Driver not running |
| 3 | The command could not be queued |

Details:

- `status --watch` prints every half second until `Ctrl+C`. With `--json` each sample is one line.
  When the driver is not running, `status --json` prints `{"running":false}`.
- `action <name>` takes the names from the shortcut table above; `--fast` is the fast modifier.
- `set` uses the ini names, for example `ovrmc-ctl set translation_filter.strength 0.6` or
  `ovrmc-ctl set tracker.type flypt`. The value is range-checked by the driver. A rejected value
  is reported as "Rejected setting …".
- `reference <serial>` sets `tracker.type = physical` and `tracker.serial`.
- `set` changes the running driver only. Follow it with `ovrmc-ctl save` to keep the change.
- After sending, the tool waits up to half a second and prints the driver's answer, for example
  `calibrate: Calibrated (SimHub / FlyPT Mover)`.

Examples:

```
ovrmc-ctl devices
ovrmc-ctl reference LHR-12345678
ovrmc-ctl calibrate
ovrmc-ctl activate
ovrmc-ctl action offset_up --fast
ovrmc-ctl set input_stabilizer.enabled 1
ovrmc-ctl save
```

`ovrmc-ctl` does not expose the automatic calibration. Third-party tools can drive it through the
control channel; see [developer/protocol.md](developer/protocol.md).
