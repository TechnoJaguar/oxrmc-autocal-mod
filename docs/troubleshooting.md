# Troubleshooting

This page maps symptoms to causes and fixes. The messages quoted are the ones the driver, the
wizard and the tools actually print. Start with the first section: it tells you where to look.

## Where to look first

| Source | How | What it tells you |
|---|---|---|
| Driver status | `ovrmc-ctl status` | Enabled, Hooked, Active, Calibrated, HMD seen, Tracker connected, the last message, pose rate, hook time. |
| Driver log | `%LOCALAPPDATA%\OpenVR-MotionCompensation\driver.log` | Everything the driver did since SteamVR started. Rewritten on every start, so copy it before restarting. Each automatic calibration leaves one line, "Automatic calibration attempt N …", see [Calibration failed](#calibration-failed). |
| Verbose log | `CTRL+SHIFT+SEMICOLON`, or `[debug] log_verbose = 1` | Adds debug-level lines. |
| Devices | `ovrmc-ctl devices` | Every device the driver has seen, with class, role (reference / compensated) and serial. |
| Calibration recordings | `…\OpenVR-MotionCompensation\autocal\recording_*.csv` | Telemetry and headset pose of each automatic-calibration solve. |
| Wizard without hardware | `ovrmc-wizard.exe --demo` | Shows the pages against a simulated rig. |

A healthy `driver.log` begins like this:

```
[INFO ] OpenVR-MotionCompensation redux driver starting (OVRMC AutoCal x.y.z)
[INFO ] Hooked IVRServerDriverHost_006::TrackedDevicePoseUpdated at … (slot 0)
[INFO ] Started (hooks installed, reference: SimHub / FlyPT Mover)
[INFO ] Device 0: class 1, serial LHR-…
[INFO ] SimHub / FlyPT Mover telemetry connected
```

## The wizard does not appear

| Cause | How to tell | Fix |
|---|---|---|
| The driver is not loaded | No `driver.log` with a current time stamp; `ovrmc-ctl status` says the driver is not running | SteamVR → Settings → Startup / Shutdown → Manage Add-ons: enable `00vrmotioncompensation`. Check the driver folder, see [install.md](install.md#manual-install). |
| SteamVR blocked add-ons after a crash | SteamVR shows a safe-mode notice | Re-enable the add-on, restart SteamVR. |
| Setup was already completed | `[startup] wizard_completed = 1` | Dashboard tab → "Run setup again", or `ovrmc-wizard.exe --force`, or set the key to `0`. |
| The companion is switched off | `[startup] dashboard_companion = 0` | Set it to `1`, or start `ovrmc-wizard.exe --force` by hand. With `0` the driver starts nothing, even on the first run. |
| The driver is disabled | `[startup] enabled = 0`; log: "Disabled in the configuration ([startup] enabled=0): no hooks installed" | Set `enabled = 1` and restart SteamVR. |
| No headset seen yet | Status: `HMD seen no` | The wizard is started three seconds after the first headset pose. Switch the headset on. |
| Wizard files missing | Message / log: "First run: setup wizard not installed; configure with ovrmc-panel or the ini file" | Reinstall. `wizard\ovrmc-wizard.exe` must be inside the driver folder. |
| Wizard could not be started | Log: "Setup wizard could not be started (error N)" | Check that the exe and its Qt DLLs are complete and not blocked by security software. |
| It is running but behind you | Desktop window is there | Look around, or wait: after 2 s of not looking at it the panel is placed in front of you. Use "Re-centre panel". |
| Another instance is running | Starting it prints "ovrmc-wizard is already running" | Use the dashboard tab, or start with `--force` to make the running instance show the setup. |

## "Room setup changed since the pivot was locked"

A locked pivot (reference pose) is a fixed place in your room. The driver stores which room setup it was locked in
(`[tracker] room_setup`: SteamVR's tracking universe and standing origin). When SteamVR's room setup has been redone,
or the headset now tracks in another universe, the driver says so at the next start, sets the "room changed" status
and does not switch compensation on by itself, because the pivot may now sit somewhere else in the room.

| What to do | How |
|---|---|
| Check the pivot | Show the pivot marker (dashboard tab, or `[startup] show_marker = 1`). If the arrows still sit at the rig's pivot, lock the reference pose again (`CTRL+SHIFT+HOME`); that also stores the new room setup. |
| The pivot moved | Run setup again (dashboard tab → "Run setup again"), or re-centre and lock. |

## "Driver not running"

Shown by `ovrmc-ctl`, the desktop app ("Driver not running — start SteamVR") and the wizard
("Waiting for the driver - start SteamVR").

| Message | Cause | Fix |
|---|---|---|
| "driver is not running (control channel not found)" | SteamVR is not running, or the driver is not loaded | Start SteamVR. Check Manage Add-ons. |
| "driver is not running (stale control channel left by process N)" | SteamVR exited while another tool kept the shared memory open | Start SteamVR. The message goes away when a new driver instance creates the channel. |
| "driver is not responding (status has not been updated for 1 s)" | The driver's service thread is stuck or `vrserver` is hung | Restart SteamVR. Look for "Service thread stopped" or "Service loop exception" in the log. |
| "control channel has an unexpected signature (driver still starting?)" | The tool connected in the first moment of start-up | Try again. |
| "protocol version mismatch…" | See the next section | |
| Log: "Control channel unavailable: …" | The driver could not create the shared memory | The driver keeps working with shortcuts and the ini, but no tool can reach it. Restart SteamVR; check that no old process holds the name. |

### Protocol version mismatch

"protocol version mismatch: driver uses version 3, this client version 2" (or the other way
round), or "control channel size mismatch".

The tools and the driver are from different builds. The shared-memory name carries the version
(`Local\OVRMC_Control_v3`), so a much older tool typically reports "driver is not running"
instead, because it looks for a name that does not exist.

Fix: use the tools installed together with the driver. Remove old copies of `ovrmc-ctl.exe`,
`ovrmc-panel.exe` and `ovrmc-wizard.exe` from other folders. The upstream OpenVR-MotionCompensation
overlay app cannot talk to this driver at all.

## Hooks failed

Wizard: "The driver could not attach to SteamVR - restart SteamVR". Status: `Hooked no`. Driver
message: "Started (HOOKS FAILED, reference: …)".

| Log line | Meaning | Fix |
|---|---|---|
| "IVRServerDriverHost_00x not provided by this SteamVR version" | Informational. Not every version offers all three. | None, as long as at least one is hooked. |
| "No IVRServerDriverHost interface could be hooked; motion compensation is unavailable" | SteamVR offers none of `_004`, `_005`, `_006`, or hooking all of them failed | This SteamVR version needs an updated driver. Report it with the log. Until then, an older SteamVR (beta / previous branch) may work. |
| "MH_Initialize failed", "MH_CreateHook failed…", "MH_EnableHook failed…" | MinHook could not patch the function | Restart SteamVR. Check for security software blocking code patching in `vrserver.exe`, and for a second copy of a motion-compensation driver. |
| "Could not hook IVRDriverContext::GetGenericInterface (…); only host interfaces known now are covered" | A warning. Poses still get intercepted for the interfaces found at start. | Usually none. |
| "No free hook slot for …" | More than six distinct host implementations | Report it. |

### Unknown host interface warning

"Unknown host interface IVRServerDriverHost_00x requested by a driver; its poses are NOT
intercepted. This SteamVR version needs an updated OpenVR-MotionCompensation."

A device driver asked SteamVR for a newer interface version than this driver knows. Devices of
that driver are not compensated. If that driver is your headset's, compensation does nothing while
everything else looks healthy: `Hooked yes`, but the pose rate in `ovrmc-ctl status` stays at 0.
Report it with the log. The fix is a driver update that adds the new version.

## Hooked and active, but nothing is compensated

| Check | Cause | Fix |
|---|---|---|
| `Pose rate 0.0 Hz` | No compensated device is submitting poses through a hooked interface | See the unknown-interface warning above. Check `ovrmc-ctl devices`: the headset must be listed with role `compensated`. |
| `Active no` | Not activated | `CTRL+INS`. Read the message. |
| `Tracker connected no` | No reference data | See the next section. |
| `delta` in the status is zero while the rig moves | Reference is not moving: gains zero, wrong source, or a blocked axis in the vibration filter | Check `tracker.type`, the gains, and that `input_stabilizer` strength × factor is below 1. |
| Headset not in the device list | The driver reads a device's class and serial after its first pose; it gives up after about 30 s without properties | Restart SteamVR with the headset on. |

## No telemetry

Wizard: "No data is arriving from …. Make sure its motion compensation output is enabled, then
try again." Home page: "Driver is running, but no rig position is arriving from: …". Driver:
"Cannot activate: no data from …" or "Calibration failed: no data from the reference tracker".

| Cause | Fix |
|---|---|
| Motion software not running, or its output is off | Start it and enable the output; see [getting-started.md](getting-started.md#enabling-the-output). The log shows "… telemetry connected" when the memory block appears. |
| Wrong source selected | `ovrmc-ctl status` shows the tracker type. SimHub and FlyPT Mover both use `flypt`. |
| The memory block exists but never changes | The motion software is running but not in a state that publishes (no game, paused). For calibration this ends as "Your motion software never reported any movement". |
| Motion software runs elevated or in another session | The blocks are in the session-local namespace (`Local\…`). Run SteamVR and the motion software in the same user session. |
| Physical tracker: none selected or found | Message: "Calibration failed: no data from the reference tracker (no reference device selected or found)". Switch the tracker on. `ovrmc-ctl devices`, then `ovrmc-ctl reference <serial>`. |
| Physical tracker: tracking lost | The driver only uses reference samples whose tracking result is OK. Check line of sight. |

Compensation switching itself off: "Reference data lost for 3.0 s; motion compensation
deactivated". Reference data stopped for longer than `tracker.connection_timeout`. Reactivate when
the source is back, or raise the timeout.

## Calibration failed

Simple calibration (`CTRL+DEL`):

| Message | Cause | Fix |
|---|---|---|
| "Calibration failed: no headset pose yet" | Telemetry source and the headset has not delivered a pose | Put the headset on; check tracking. |
| "Calibration failed: no data from the reference tracker" | Physical tracker without data | See "No telemetry". |
| "Calibration failed: locked reference pose is invalid" | `load_ref_pose_from_file = 1` but `cor_*` is not a valid pose | Release the pose (`CTRL+SHIFT+END`), calibrate, lock again; or run the wizard. |

Automatic calibration. For every recording that is solved the driver writes one line to
`driver.log`, whether it worked or not. It is the first thing to ask a user for:

```
[INFO ] Automatic calibration attempt 3 (measured with the headset): FAILED - the rig's movement explains only 31 % of the headset's movement (needs 50 %) | headset movement 21.4 -> 14.9 mm RMS, 3.10 -> 2.60 deg, explained 31 % | gains roll 0.870 pitch 1.120 | latency 48 ms | reference point 0.62 m from the headset (right up forward determined) | 5210 samples in 26.0 s | telemetry range yaw 0.0 roll 9.8 pitch 9.6 deg, sway 0 surge 0 heave 0 mm
[INFO ] Automatic calibration attempt 4 (measured with the headset): solved | headset movement 22.1 -> 1.1 mm RMS, 3.20 -> 0.21 deg, explained 98 % | gains roll 0.991 pitch 1.004 | latency 63 ms | …
```

| Part | Meaning |
|---|---|
| attempt N | Counts the solves since SteamVR started. |
| headset movement a -> b | How far the headset moved in the recording, and how far it would still move with the solved calibration applied. |
| explained | Share of the headset's movement that the rig's reported movement explains. Below 50 % the recording is rejected: the head moved by itself, or the telemetry belongs to another rig. |
| gains | Solved factor per axis between reported and real movement. Outside 0.2 – 5 the recording is rejected. |
| reference point … from the headset | More than 3 m is rejected. |
| samples, telemetry range | How much was recorded and how far each axis moved. |

The wizard shows "That did not work yet" with the text below, the measured figure, and a count of
the attempts.

| N | Name | Wizard text (shortened) | What the solver saw | Fix |
|---|---|---|---|---|
| 1 | TooFewSamples | "The recording was too short…" | Fewer than 200 samples or less than 3 seconds, or too little left after trimming the ends | Let the test moves run for at least 20 seconds. |
| 2 | NoRigMotion | "Your motion software never reported any movement…" | No axis reached 1.5° (rotation) or 4 mm (translation) peak-to-peak | Check that the output is enabled and that the test was actually started. |
| 3 | NoHeadsetMotion | "…but your headset did not move with it…" | The headset moved less than a fifth of what the telemetry reported | Motors on? Rig not parked or paused? Are you wearing the headset in the seat? Also happens when the telemetry is from a different rig or a replay. |
| 4 | Inconsistent | "Your headset did not follow the rig closely enough…" | The fitted model explains less than half of the headset's movement, or a solved gain is outside 0.2 – 5, or the pivot would be more than 3 m from the headset | Keep your head against the seat and still. Make sure the selected source belongs to this rig. Use larger moves. With a probe: fix the controller more firmly. |

Other wizard messages on the way:

| Message | Cause |
|---|---|
| "Automatic calibration is for motion-software telemetry; a physical tracker needs none" (driver) | A recording was requested with `tracker.type = physical`. |
| "The driver did not start recording: …" | The driver did not enter the recording state within 2 s. Read the appended driver message. |
| "The rig has not moved yet. In SimHub open "VR MC Monitor" and press "Start roll test"…" | 20 s without movement. |
| "The test moves could not be started: …" | The built-in sender could not open its socket. |
| "The rig does not answer the roll moves - check your motion profile. The test goes on without roll." (or pitch) | The wizard moves the rig as a game would, through the motion profile that is loaded in your motion software. That profile turned the sideways moves (roll) or the forward / back moves (pitch) into no rig movement. See "Roll or pitch was not measured" below. |
| "Hold your head still: it is moving about N mm against the seat…" | Over the last two seconds the headset moved more than 6 mm beyond what the rig's movement explains, for three seconds or longer. |
| "Slowing the test moves down" | Eight seconds of the above in one recording with the built-in sender. The rig is stopped and the recording starts again at half speed. |
| "Attempt N did not work: Calibration failed: …" (physical tracker) | The calibration at rest failed; the page counts the presses and repeats the driver's reason. |
| A sender failure message | The rig did not respond to the sender. Check that the right game ("DiRT Rally 2.0") is selected in the motion software, that its UDP port is 20777 (SRS: 33001), and that no other program occupies it. |
| "The previous test moves did not stop in time." | The sender was still ramping down after 6 s. Try again. |
| "The result could not be applied: …" | The driver did not report Applied and Active within 4 s, usually because no telemetry arrived at that moment. |
| "Motion compensation switched itself off during the check: …" | The watchdog fired during the check. See "No telemetry". |
| "The settings could not be saved: …" | The ini could not be written. Check the folder's permissions and free space. |

A result that solves but is poor ("Not quite there yet", 5 mm or more):

- Record again with larger moves. Accuracy is roughly head wobble divided by rig angle.
- Press your head against the headrest.
- Use the controller probe, fixed to the headrest if you can.
- Heed the "could not be measured" lines on the result page: a pivot height needs roll or pitch,
  left/right needs roll, front/back needs pitch.

## Jitter

| Symptom | Cause | Fix |
|---|---|---|
| The picture buzzes when haptic effects fire (traction loss, road texture) | The motion software mixes fast effects into the published pose | Vibration filter on the affected axes; see [daily-use.md](daily-use.md#vibration-filter). Or remove the effect from the motion-compensation output in the motion software. |
| Fine jitter all the time with a physical tracker | Tracking noise of the tracker, amplified by its distance from your head | Raise the translation and rotation filter strength. Mount the tracker rigidly and closer to the head. |
| Jitter all the time with telemetry | Telemetry published at a low or irregular rate | Check the motion software's update rate. Keep `align_timestamps = 1`. A light vibration filter helps. |
| Swimming or lag: the cockpit follows the rig late | Too much filtering, or a wrong latency | Lower the filters. With telemetry, both filter strengths should be 0. Re-run the wizard to re-measure the latency. |
| Picture jumps once when a tracker loses and regains tracking | Tracking glitch | The glitch absorber turns jumps over 2 cm / 3° into a short glide. Improve the tracker's line of sight. |
| Stutter in everything, also without compensation | Not this driver. `Hook time` in the status shows what the driver costs per pose (a few microseconds). | |
| One axis does not move at all | Vibration filter strength × factor reached 1: the axis is blocked | Lower the strength or the axis factor. |
| Controllers lag or float | Controllers are compensated with the same correction; `zero_velocities = 1` removes their prediction | Keep `zero_velocities = 0`. Switch controller compensation off if you do not need it. |

## Drift, or the world is in the wrong place

| Symptom | Cause | Fix |
|---|---|---|
| Fine yesterday, off today (inside-out headset) | The reference pose is locked, and the headset's tracking origin moved between sessions | Release the lock: `CTRL+SHIFT+END`, then `CTRL+DEL` seated normally. In the wizard, answer "No, or not sure" to the one question. |
| Off after "Reset seated position" / recentring in SteamVR or the game | Recentring changes the game's view, not the driver's tracking universe. The driver keeps working in raw tracking coordinates. | Usually nothing to do. If the rig-relative view changed, recentre in the game with the rig at rest and compensation active. |
| Off after room setup or after moving base stations | The raw tracking universe changed; a locked pose now points elsewhere | Re-run the wizard, or release, calibrate and lock again. |
| Off after re-centring with `CTRL+DEL` (unlocked) | You calibrated with your head somewhere else than during setup. The pivot is placed from the head position and the offsets. | Sit as during setup, head against the seat, looking straight ahead, then `CTRL+DEL`. Or lock the pose. |
| Off after `CTRL+DEL` while the rig was tilted | `non_neutral_calibration = 0`, or the telemetry was not arriving at that moment | Keep `non_neutral_calibration = 1`, or calibrate at rest. |
| World tilts slowly during long corners | That is the motion cueing's tilt coordination being compensated correctly: the rig really is tilted. | If you want to see some of it, use the pose modifier. |
| Constant tilt | The rig's neutral position is pitched | Set `tracker.constant_pitch_angle`. |
| The view moves the wrong way on one axis | Wrong sign of a gain | Re-run the wizard: it solves the signs. Or flip `tracker.gain_<axis>` by hand. |
| The view moves the right way but too much or too little, more so the further you lean | Wrong pivot | Re-run the wizard with larger moves. Fine-tune with `CTRL+arrows` / `CTRL+PGUP` / `CTRL+PGDN`, then `CTRL+SHIFT+S`. |

## The marker is off

| Symptom | Cause | Fix |
|---|---|---|
| No marker at all | No marker device present and the overlay marker is untested in a headset | `ovrmc-ctl devices`: look for a serial starting `MotionPoseVirtualController`. Check `drive_marker_device = 1` and `show_marker = 1`. |
| Marker hidden after the wizard | The wizard restores the previous `show_marker` state | Toggle "Show pivot marker (RGB arrows)" on the dashboard tab. |
| Marker sits to one side or is turned | The calibration was taken with the head turned or off-centre. Compare with the "Left / right check" line on the result page. | Record again, looking straight ahead. |
| Marker is not where the rig's mechanical pivot is | The triad shows the telemetry reference point, not the physical pivot. They differ when the motion software couples translations to rotations (SimHub). | Nothing to fix. The overlay marker's yellow "pivot" label shows the physical pivot. |
| Marker moves with the rig | Intended: the marker device is shown at the reference pose moved by the telemetry. | |
| Marker jumps around during a recording | It follows the running estimate until that settles. | |
| Two markers | The marker device and another tool's marker | The wizard does not draw its overlay marker while the driver drives a marker device. Close the other tool. |

## Settings do not stick

| Symptom | Cause | Fix |
|---|---|---|
| A change is gone after restarting SteamVR | Changes from shortcuts, `ovrmc-ctl set` and the desktop app are in memory only | `CTRL+SHIFT+S`, `ovrmc-ctl save`, or **Save config**. |
| Edits to the ini are ignored | The file is read at SteamVR start and on reload only | `CTRL+SHIFT+L` or `ovrmc-ctl reload`. |
| A value is not what I typed | Out-of-range values are clamped; invalid ones are skipped | Look for "config: line N skipped…" in the log. Ranges: [configuration.md](configuration.md). |
| My filter strengths are 0 | Applying an automatic calibration sets them to 0 on purpose | See [daily-use.md](daily-use.md#translation-and-rotation-filters). |
| "Rejected setting section.key = value" | Unknown key or unparsable value | Check the key name with the reference. |
| A shortcut does nothing | Another `CTRL` / `SHIFT` / `ALT` key is held, or the shortcut failed to parse (log: "Shortcut: …") | Fix the `[shortcuts]` entry. |

## Screen correction

| Symptom | Cause | Fix |
|---|---|---|
| "No telemetry mapping found. Start your motion software…" | No telemetry block exists | Start the motion software; choose the source on the Geometry page. |
| The game does not react | Client DLL not registered, head tracking disabled in the game, or another tracker registered | Outputs page → Register. Enable TrackIR / FreeTrack in the game. Close opentrack and TrackIR software. |
| TrackIR output: game not listed as connected | The game did not load `NPClient64.dll` / `NPClient.dll` | Check the registration and whether the game is 32-bit (needs the 32-bit DLL). |
| "vJoy is not installed" / device busy | vJoy missing, or the device is owned by another feeder | Install vJoy; pick a free device. |
| Picture moves the wrong way | Game-specific axis sign | Negative compensation factor or an invert option on the Axes page. |
| Nothing is sure to work | No output has been tried with a real game | Run `ovrmc-screen --selftest` to confirm the telemetry and model side, then report what the game does. |

### Roll or pitch was not measured

With "Move the rig for me", the wizard pretends to be a game: it sends sideways acceleration for
roll and forward / back acceleration for pitch, and your motion software turns them into rig
movement with the profile it has loaded for that game. If the profile has no effect that tilts the
rig sideways under sideways acceleration, the rig never rolls, and the result page says
"Roll was not measured" (the same for pitch). The result is still usable for the axis that did
move, but the left / right position of the pivot and the roll gain stay unknown.

1. In your motion software, open the profile for DiRT Rally 2.0 (or Sim Racing Studio) and switch
   on an effect that turns sideways acceleration into roll, and one that turns forward / back
   acceleration into pitch. Press "Record again".
2. If the axis is missing a second time, the wizard recommends your motion software's own tests,
   which do not go through a game profile: press "Change how the rig is moved", choose "I'll start
   the test in my motion software", and then in SimHub press "VR MC Monitor" on the motion page and,
   in the "Motion Compensation monitor" window, "Start roll test" and "Start pitch test".

## Reporting a problem

Include:

1. `driver.log` (copy it before restarting SteamVR).
2. The output of `ovrmc-ctl status` and `ovrmc-ctl devices`.
3. For calibration problems, the newest file from the `autocal` folder.
4. Headset, tracking system, motion software and its version, SteamVR version.
5. What you did, what you expected, what happened.

Check the files for anything you do not want to share. The log contains device serial numbers.
