# Configuration reference

This page lists every key of the driver's ini file with its meaning, default and range, and
explains where the files live and how the file is read and written. It was generated from the key
table in `src/runtime/config.cpp`.

## Files and folders

| File | Owner | Content |
|---|---|---|
| `%LOCALAPPDATA%\OpenVR-MotionCompensation\OpenVR-MotionCompensation.ini` | Driver | Everything on this page. |
| `…\ScreenCorrection.ini` | `ovrmc-screen` | Screen-correction profiles; see [screen-correction.md](screen-correction.md#profiles-and-the-settings-file). |
| `…\wizard_filter_axes.txt` | Wizard | Six characters `0`/`1`: which axes the vibration-filter page has selected, in the order roll, pitch, yaw, surge, sway, heave. |
| `…\driver.log` | Driver | Log, rewritten on each start. |
| `…\autocal\recording_*.csv` | Driver | One recording per automatic-calibration solve. |
| `…\recording_*.csv` | Driver | Telemetry recordings. |

### OVRMC_CONFIG_DIR

If the environment variable `OVRMC_CONFIG_DIR` is set, that folder is used instead of
`%LOCALAPPDATA%\OpenVR-MotionCompensation`. The driver, the wizard and the screen tool all honour
it. The driver reads it inside `vrserver.exe`, so it must be set for that process. The desktop
app's own "stored value" display always reads the default location.

If the local application-data folder cannot be determined, the driver falls back to the
`LOCALAPPDATA` variable and then to the temp folder.

## How the file is handled

- **Created** with defaults and comments on the first driver start.
- **Read** at SteamVR start and on `reload_config` (`CTRL+SHIFT+L`).
- **Written** on `save_config` (`CTRL+SHIFT+S`), when a reference pose is locked or released, when
  an automatic calibration is applied, and by the wizard and dashboard when they change something.
  Other changes made with shortcuts or tools live in memory until saved.
- Saving **keeps your file**: existing keys are updated in place, your comments, order and
  spelling (`0.50`) are preserved, and missing keys are appended to their section with their
  comment. The file is written to a temporary file and then renamed, so a crash cannot leave half
  a file.

Syntax:

| Rule | Detail |
|---|---|
| Sections and keys | Case-insensitive. `[section]`, `key = value`. |
| Comments | Lines starting with `;` or `#`. Inline comments start with `;` or `#` after white space. |
| Booleans | `1`, `true`, `yes`, `on` / `0`, `false`, `no`, `off`. Written as `1` / `0`. |
| Numbers | Decimal point. A single decimal comma (`0,5`) is accepted. |
| Out-of-range numbers | Clamped to the range. |
| Invalid values | The line is skipped, the previous value stays, and `driver.log` gets "config: line N skipped, invalid value for section.key". |
| Unknown keys | Ignored silently. An OpenXR-MotionCompensation ini can therefore be used as a starting point. |
| Limits | Files over 4 MB are refused; lines over 4096 characters are skipped. A UTF-8 byte-order mark is accepted. |

Every key can also be set at run time by its `section.key` name:
`ovrmc-ctl set translation_filter.strength 0.6`.

## [startup]

| Key | Default | Range | Meaning |
|---|---|---|---|
| `enabled` | 1 | bool | Master switch. `0`: the driver loads but installs no hook and changes nothing. Switching it off takes effect on reload; switching it on needs a SteamVR restart, because hooks are only installed at start. |
| `drive_marker_device` | 1 | bool | If a virtual controller with a serial starting `MotionPoseVirtualController` is present (the `motionPose` driver's axis marker), place it at this driver's reference pose. |
| `show_marker` | 1 | bool | Show (1) or hide (0) that marker device's arrows. |
| `dashboard_companion` | 1 | bool | Start `ovrmc-wizard --dashboard` with SteamVR: the dashboard tab, and the first-run wizard. With `0` nothing is started, not even on the first run. |
| `wizard_completed` | 0 | bool | Set by the wizard. Set to `0` to run the setup wizard again on the next SteamVR start. |
| `auto_activate` | 0 | bool | Activate automatically after startup. |
| `auto_activate_delay` | 10 | 0 – 3600 s | Delay after the headset is first seen. |
| `auto_activate_countdown` | 1 | bool | Audible tick during the last ten seconds before auto-activation. |
| `compensate_controllers` | 0 | bool | Also compensate controllers and other generic trackers. |
| `audio_feedback` | 1 | bool | Audio cues. |

## [compensation]

| Key | Default | Range | Meaning |
|---|---|---|---|
| `rotation` | 1 | bool | `0`: compensate translation only. |
| `zero_velocities` | 0 | bool | Report zero velocities and accelerations for compensated devices. Legacy option. |
| `align_timestamps` | 1 | bool | Extrapolate the reference pose to the time stamp of the compensated pose (at most ±50 ms). |

## [tracker]

| Key | Default | Range | Meaning |
|---|---|---|---|
| `type` | `physical` | `physical`, `yaw`, `srs`, `flypt`, `rotovr` | Reference source. SimHub uses `flypt`. `controller` and `vive` (OXRMC names) are accepted and mean `physical`. Changing it discards the calibration. |
| `serial` | empty | up to 59 printable characters | Physical tracker: serial number of the reference device. Empty: the first generic tracker seen whose serial does not contain "Virtual"; the choice then stays for the session. |
| `offset_forward` | 0 | −1000 – 1000 cm | Centre of rotation relative to the headset at calibration, along the headset's (levelled) forward direction. Telemetry sources only. |
| `offset_down` | 0 | −1000 – 1000 cm | … downwards. |
| `offset_right` | 0 | −1000 – 1000 cm | … to the right. |
| `offset_yaw_angle` | 0 | degrees, wrapped to (−180, 180] | Heading of the rig relative to the headset's forward direction. Positive turns the forward vector to the left (counter-clockwise seen from above). |
| `non_neutral_calibration` | 1 | bool | Take the current telemetry into account when calibrating, so the rig need not be at neutral. |
| `constant_pitch_angle` | 0 | −180 – 180 ° | Constant pitch offset in the telemetry, for rigs whose neutral position is tilted. |
| `connection_timeout` | 3 | −1 – 3600 s | Time without reference data before compensation is deactivated. Zero or negative: never. |
| `connection_check` | 1 | 0 – 3600 s | Interval at which the telemetry memory block is closed and reopened, to notice that the motion software has gone. 0: never. |
| `gain_sway`, `gain_surge`, `gain_heave` | 1 | −10 – 10 | Factor applied to that telemetry axis before use. Negative inverts. Set by the automatic calibration. |
| `gain_yaw`, `gain_roll`, `gain_pitch` | 1 | −10 – 10 | Same for the rotation axes. |
| `telemetry_latency_ms` | 0.0 | −250 – 250 ms | How long the real rig lags behind the telemetry. Positive: samples are delayed by this much, less the delay of the vibration filter on axes it filters (see [daily-use.md](daily-use.md#vibration-filter)). Negative: the telemetry lags the rig, and the driver extrapolates. Set by the automatic calibration. |
| `load_ref_pose_from_file` | 0 | bool | "Locked" reference pose: calibration restores `cor_*` instead of deriving the pose from the headset and the offsets. |
| `cor_x`, `cor_y`, `cor_z` | 0 | −1000 – 1000 m | Saved reference position in the tracking universe. **Not meant for manual editing.** |
| `cor_a`, `cor_b`, `cor_c`, `cor_d` | 1, 0, 0, 0 | −1 – 1 | Saved reference orientation as a quaternion: a = w, b = x, c = y, d = z. Normalised on load. |

The offsets describe where the centre of rotation is as seen from the headset. Example:
`offset_down = 60`, `offset_forward = -20` puts it 60 cm below and 20 cm behind your eyes.

## [translation_filter]

| Key | Default | Range | Meaning |
|---|---|---|---|
| `strength` | 0.5 | 0 – 1 | 0 = off, 1 = the position never changes. Higher means smoother and later. |
| `order` | 2 | 1 – 3 | Single, double or triple exponential moving average. |
| `vertical_factor` | 1 | 0 – 100 | Multiplies the strength for the vertical axis. The product is capped at 1. |

## [rotation_filter]

| Key | Default | Range | Meaning |
|---|---|---|---|
| `strength` | 0.5 | 0 – 1 | 0 = off, 1 = the orientation never changes. |
| `order` | 2 | 1 – 3 | Number of cascaded slerp stages. |

Applying an automatic calibration sets both `strength` values to 0. See
[daily-use.md](daily-use.md#translation-and-rotation-filters).

## [input_stabilizer]

The vibration filter. See [daily-use.md](daily-use.md#vibration-filter) for the cut-off table.

| Key | Default | Range | Meaning |
|---|---|---|---|
| `enabled` | 0 | bool | Low-pass the reference input before the translation and rotation filters. The setup wizard sets this to 1 unless you switch the filter off on its "Test options" page. |
| `strength` | 0.5 | 0 – 1 | Higher means a lower cut-off: smoother and later. |
| `roll`, `pitch`, `yaw` | 1 | 0 – 100 | Per-axis multiplier on the strength. 0 leaves the axis unfiltered. |
| `surge`, `sway`, `heave` | 1 | 0 – 100 | Same for the translation axes. |

If `strength × factor` reaches 1 for an axis, that axis is blocked (held at zero), not filtered.

## [pose_modifier]

| Key | Default | Range | Meaning |
|---|---|---|---|
| `enabled` | 0 | bool | Enable the scaling below. |
| `tracker_roll`, `tracker_pitch`, `tracker_yaw` | 1 | 0 – 100 | Scale the rotation of the reference movement. |
| `tracker_surge`, `tracker_sway`, `tracker_heave` | 1 | 0 – 100 | Scale its translation. |
| `hmd_roll`, `hmd_pitch`, `hmd_yaw` | 1 | 0 – 100 | Scale the rotational compensation applied to the headset. |
| `hmd_surge`, `hmd_sway`, `hmd_heave` | 1 | 0 – 100 | Scale the translational compensation applied to the headset. |

## [shortcuts]

One key per action, plus `fast_modifier`. The value is a combination of key names joined with `+`,
without spaces, for example `CTRL+SHIFT+HOME`. `NONE` means not assigned. At most eight keys per
shortcut. An unparsable shortcut is rejected and reported in the log.

| Key | Default |
|---|---|
| `activate` | `CTRL+INS` |
| `calibrate` | `CTRL+DEL` |
| `lock_reference_pose` | `CTRL+SHIFT+HOME` |
| `release_reference_pose` | `CTRL+SHIFT+END` |
| `translation_increase` | `CTRL+PLUS` |
| `translation_decrease` | `CTRL+MINUS` |
| `rotation_increase` | `CTRL+0` |
| `rotation_decrease` | `CTRL+9` |
| `toggle_stabilizer` | `CTRL+BACKSLASH` |
| `stabilizer_increase` | `CTRL+CLOSEBRACKET` |
| `stabilizer_decrease` | `CTRL+OPENBRACKET` |
| `offset_forward` | `CTRL+UP` |
| `offset_back` | `CTRL+DOWN` |
| `offset_up` | `CTRL+PGUP` |
| `offset_down` | `CTRL+PGDN` |
| `offset_right` | `CTRL+RIGHT` |
| `offset_left` | `CTRL+LEFT` |
| `rotate_right` | `CTRL+PERIOD` |
| `rotate_left` | `CTRL+COMMA` |
| `toggle_pose_modifier` | `CTRL+P` |
| `toggle_controllers` | `NONE` |
| `save_config` | `CTRL+SHIFT+S` |
| `reload_config` | `CTRL+SHIFT+L` |
| `toggle_verbose_logging` | `CTRL+SHIFT+SEMICOLON` |
| `toggle_recording` | `CTRL+SHIFT+PERIOD` |
| `log_tracker_pose` | `CTRL+SHIFT+T` |
| `fast_modifier` | `ALT` |

What each action does is described in [daily-use.md](daily-use.md#keyboard-shortcuts).

Key names:

| Group | Names |
|---|---|
| Modifiers | `CTRL` `SHIFT` `ALT`, and the sided forms `LCTRL` `RCTRL` `LSHIFT` `RSHIFT` `LALT` `RALT` |
| Letters, digits, function keys | `A`–`Z`, `0`–`9`, `F1`–`F24` |
| Navigation | `INS` `DEL` `HOME` `END` `PGUP` `PGDN` `UP` `DOWN` `LEFT` `RIGHT` |
| Punctuation | `PLUS` `MINUS` `PERIOD` `COMMA` `SEMICOLON` `QUOTE` `SLASH` `BACKSLASH` `BACKQUOTE` `OPENBRACKET` `CLOSEBRACKET` |
| Editing | `TAB` `CAPS` `BACK` `RETURN` `ESC` `SPACE` |
| Number pad | `NUM0`–`NUM9` `NUMADD` `NUMSUBTRACT` `NUMMULTIPLY` `NUMDIVIDE` `NUMDECIMAL` `NUMSEPARATOR` `NUMLOCK` |
| Other | `PRTSC` `SCROLL` `PAUSE` `CLR` `SELECT` `PRINT` `HELP` `EXEC` |

## [debug]

| Key | Default | Range | Meaning |
|---|---|---|---|
| `log_verbose` | 0 | bool | Write debug-level entries to `driver.log`. |

## Not in the ini

| Name | Where | Meaning |
|---|---|---|
| `autocal.device` | Control channel only (`SetValue`) | Serial of the controller or tracker used as the calibration probe. Empty: the headset. Not stored. |

## A complete example

A file as it might look after the wizard has run with SimHub and a locked pivot. Values are
illustrative.

```ini
; OpenVR-MotionCompensation configuration
; changes are picked up on SteamVR start or with the reload_config shortcut

[startup]
enabled = 1
drive_marker_device = 1
show_marker = 1
dashboard_companion = 1
wizard_completed = 1
auto_activate = 1
auto_activate_delay = 10
auto_activate_countdown = 1
compensate_controllers = 0
audio_feedback = 1

[compensation]
rotation = 1
zero_velocities = 0
align_timestamps = 1

[tracker]
type = flypt
serial =
offset_forward = -20
offset_down = 60
offset_right = 1
offset_yaw_angle = -2
non_neutral_calibration = 1
constant_pitch_angle = 0
connection_timeout = 3
connection_check = 1
gain_sway = 1
gain_surge = 1
gain_heave = 1
gain_yaw = 1
gain_roll = -1.02
gain_pitch = 0.98
telemetry_latency_ms = 35.0
load_ref_pose_from_file = 1
cor_x = 0.25
cor_y = 0.6
cor_z = -0.1
cor_a = 0.9848
cor_b = 0
cor_c = 0.1736
cor_d = 0

[translation_filter]
strength = 0
order = 2
vertical_factor = 1

[rotation_filter]
strength = 0
order = 2

[input_stabilizer]
enabled = 0
strength = 0.5
roll = 1
pitch = 1
yaw = 1
surge = 1
sway = 1
heave = 1
```
