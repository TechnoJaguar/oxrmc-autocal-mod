# Getting started

This page walks through the first SteamVR start after installing: choosing a reference source, the
setup wizard page by page, the optional controller probe, the dashboard tab and the pivot marker.

> **Safety.** The wizard works while you sit in a rig that moves. If you choose "Move the rig for
> me", the wizard itself commands the rig. Keep people and objects clear, sit belted, and keep
> your motion software's emergency stop within reach. `Esc` stops the wizard and brings the rig
> back to rest smoothly.

## Before you start

1. Install the software: [install.md](install.md).
2. Decide what tells the driver where the rig is. See the next section.
3. Start your motion software and enable its motion-compensation output.
4. Power the rig. Leave it at rest.
5. Start SteamVR, sit in the rig and put the headset on.

## Choosing a source

| Source | ini `tracker.type` | What the driver reads | Notes |
|---|---|---|---|
| SimHub | `flypt` | Shared memory `Local\motionRigPose`: six doubles sway, surge, heave, yaw, roll, pitch | Tested on real hardware. |
| FlyPT Mover | `flypt` | Same `Local\motionRigPose` | Simulation only. |
| Sim Racing Studio | `srs` | `Local\SimRacingStudioMotionRigPose`, same layout | Simulation only. |
| Yaw VR / Yaw GE | `yaw` | `Local\YawVRGEFile`: three floats yaw, pitch, roll | Rotation only. Simulation only. |
| Roto VR | `rotovr` | `Local\RotoVrMotionRigPose`: one float yaw | Turning only. Simulation only. |
| Tracker on the rig | `physical` | The pose of a SteamVR tracker fixed to the moving part of the rig | No automatic calibration needed or offered. Simulator only. |

SimHub and FlyPT Mover write the same memory block. The wizard names whichever of the two it finds
running, and shows "SimHub / FlyPT Mover" if it finds neither or both.

Motion software is the easy choice: it needs no extra hardware. A tracker is independent of any
software, but it shares the headset's tracking system and its noise.

### Enabling the output

This is what the wizard itself tells you on the source page when it finds nothing:

- **SimHub:** open "Motion compensation settings" and switch on "Enable motion compensation".
- **FlyPT Mover:** add the output "Motion compensation for OVRMC" and make sure it is running.
- **Sim Racing Studio / Yaw VR / Roto VR:** start the software and connect the rig.
- **Tracker:** switch on a Vive or Tundra tracker that is fixed to the moving part of the rig.

The exact menu names belong to those programs and may differ between their versions. What counts
is that the named shared-memory block exists and its values change when the rig moves.

## How the wizard starts

About three seconds after the driver first sees the headset it starts
`ovrmc-wizard.exe --dashboard`. While `[startup] wizard_completed` is `0` it adds `--first-run`,
and the wizard opens by itself. Otherwise only the dashboard tab is registered.

The wizard is shown in two places at once:

- a **floating panel** in the headset, 1.2 m wide, placed 1.3 m in front of where you look;
- a **desktop window** with the same content.

If SteamVR is not running, or you start it with `--desktop`, you only get the desktop window.

### Pressing buttons

| Method | How |
|---|---|
| Laser pointer | Point a controller at the panel and pull the trigger. |
| Keyboard | `Enter` or `Space` presses the highlighted (primary) button. `Backspace` presses the other button (Back). `Esc` cancels or closes. |
| Mouse | Click in the desktop window. |
| Looking (gaze dwell) | Look at a button. A ring fills, and after 1.5 seconds the button is pressed. |

Gaze dwell details:

- After a new page appears, dwell is disarmed for 0.8 seconds, so a button under your eyes is not
  pressed by accident.
- The "All clear - start moving" button needs 3 seconds.
- A button is pressed once. Look away and back to press it again.
- **Dwell is switched off on the recording and checking pages.** These are the hands-free steps:
  you are meant to hold your head still, and the pages advance by themselves. The laser and
  keyboard still work there.
- If you are not looking at the panel for 2 seconds, it is brought in front of you again, except
  during a hands-free step. A "Re-centre panel" link does the same on request.

## The wizard, page by page

With motion-software telemetry the wizard shows "step n of 8". With a tracker it is "of 5".

```mermaid
flowchart TD
    W[1 Welcome] --> S[2 Source]
    S -- telemetry --> P[3 Posture]
    S -- tracker --> PR[3 Sit still - calibrate]
    P --> PB[3 Controller probe, optional]
    PB --> M[4 How should the rig be moved?]
    M -- my motion software --> R[5 Recording]
    M -- move it for me --> SF[4 Safety confirmation]
    SF --> CD[Countdown 3-2-1] --> R
    R --> RES[6 Result]
    RES -- Record again --> R
    RES -- Apply --> Q[6 One question: lock?]
    Q --> V[7 Checking the result]
    PR --> V
    V --> VR[7 Verdict]
    VR -- Refine --> R
    VR --> F[8 All set]
```

### 1. Welcome — "Motion compensation setup"

<img src="images/wizard-welcome.png" alt="Welcome page" width="600">

Three status lines must turn green before **Start** is enabled:

| Line | Meaning |
|---|---|
| "Driver is running" | The wizard reached the driver's control channel. Otherwise: "Waiting for the driver - start SteamVR". |
| "Connected to SteamVR's tracking" | The pose hook is installed. Otherwise: "The driver could not attach to SteamVR - restart SteamVR", or a note that the driver is switched off in its configuration (`enabled = 0`). |
| "Headset found" | The driver has seen a headset. Otherwise: "Waiting for the headset - switch it on and put it on". |

**Skip setup** sets `wizard_completed = 1` and saves, so the wizard does not open by itself again.
You can run it later from the dashboard tab.

### 2. Source — "How does the rig report its position?"

The page lists what it finds and refreshes twice a second:

- every telemetry block that currently exists, as "SimHub", "FlyPT Mover", "Sim Racing Studio",
  "Yaw VR" or "Roto VR";
- every SteamVR generic tracker, as "Tracker mounted on the rig" with its serial number.

Pick the one that belongs to your rig. The wizard deactivates compensation, sets `tracker.type`
(and `tracker.serial` for a tracker) and waits for the driver to confirm:

- Telemetry: it continues when data is arriving. After 4 seconds without data you get "No data is
  arriving from … Make sure its motion compensation output is enabled, then try again."
- Tracker: it continues to the tracker page. It also clears a locked reference pose left over from
  an earlier telemetry setup.

### 3a. Tracker path — "Sit still for a moment"

Sit as you normally do, rig on and at rest. **I'm sitting still - calibrate** stores the
tracker's current pose as the rig's resting pose and switches compensation on. If the driver
answers "Calibration failed…", the message is shown with "Is the tracker switched on and
visible?". The wizard then goes straight to the check (step 7).

### 3b. Telemetry path — "Get comfortable"

Sit normally, rest your head against the seat and look straight ahead. From here on the pages
advance by themselves. **I'm ready** continues.

Why the head matters: the calibration assumes the headset rides rigidly on the rig. Its accuracy
is roughly (head wobble) / (rig angle). A steady head and larger test moves both help.

### 3c. Controller probe — "Want extra precision? (optional)"

<img src="images/wizard-probe.png" alt="Controller probe page: headrest best, headset next best and the default" width="600">

See [Using a controller as a probe](#using-a-controller-as-a-probe) below. **Use my headset** is
the normal choice and the highlighted button; **Use this controller** takes over the highlight
once you select a controller or tracker in the list.

### 4. Motion — "How should the rig be moved?"

<img src="images/wizard-motion.png" alt="Motion choice" width="600">

The rig has to tilt left/right and forward/back a few times. A few degrees is enough.

| Choice | What happens |
|---|---|
| "I'll start the test in my motion software" | You run the test yourself. In SimHub: "VR MC Monitor", press "Start roll test", then "Start pitch test". Any roll and pitch test works, and so does slowly moving the sliders by hand. Recording starts at once. |
| "Move the rig for me (as DiRT Rally 2.0)" | The wizard sends DiRT Rally 2.0 UDP telemetry to `127.0.0.1:20777`. Select "DiRT Rally 2.0" as the game in SimHub or FlyPT Mover first. |
| "Move the rig for me (Sim Racing Studio)" | The wizard sends Sim Racing Studio API packets to `127.0.0.1:33001`. |

Every choice leads to the yaw question next; the two "for me" choices then show a safety page.

The line above the buttons shows the test options, for example "Test options: vibration filter on
(50 %) · test moves of 5.0° at normal speed". **Test options** opens a page to change them:

<img src="images/wizard-options.png" alt="Test options: vibration filter, half speed, filter strength and size of the test moves" width="600">

| Option | Default | Meaning |
|---|---|---|
| Vibration filter | On, strength 50 % | Switches the [vibration filter](daily-use.md#vibration-filter) on before the test. If you already run the filter at another strength, that strength is kept. The filter does not change the test moves or the measurement: the solver reads what your motion software reports, unfiltered. It is set here so that the check in step 7 measures the compensation the way you will use it. You can change it again on the last page. If you leave this default alone, the wizard fits it to your rig after the solve: the driver can only hide the filter's delay inside the rig's own reaction time, so on a rig that reacts faster than 42 ms the strength is lowered until its delay fits, and on a rig that moves as soon as it is reported the filter is switched off. The result page then says so, for example "Vibration filter set to 20 % instead of 50 %: your rig reacts 15 ms after it is reported, and a stronger filter would make the picture trail it." A filter or strength you chose yourself is never changed. |
| Filter strength | 50 % | 5 – 95 % in steps of 5. The page says how much delay the strength adds (about 42 ms at 50 %). |
| Size of the test moves | 5.0° | 2 – 6° per axis, built-in sender only. Bigger moves give a more accurate result. |
| Test moves at half speed | Off | Built-in sender only. Every move takes twice as long, so the rig reaches the same angles with half the speed and a quarter of the acceleration. The recording and the check take twice as long. |

> "Move the rig for me (as DiRT Rally 2.0)" has been tested on a real rig through SimHub. The Sim
> Racing Studio mode has only run against the simulator.

### 4a. Yaw — "Can your rig turn (yaw)?"

<img src="images/wizard-yaw.png" alt="The yaw question" width="600">

Some rigs turn left and right as well as tilting: a yaw axis, or a traction-loss axis that swings
the rear sideways. Yaw is one of the most visible things to get right, so the wizard asks.

| Answer | What happens |
|---|---|
| "No - my rig only tilts" | Roll and pitch only. There is no yaw row, no yaw move and no waiting for one. |
| "Yes - it has a yaw or traction-loss axis" | Yaw is calibrated as a second step after roll and pitch. A page first explains how to make sure the rig accepts the yaw move; **Continue** goes on. |

<img src="images/wizard-yaw-setup.png" alt="How to get the motion profile ready for the yaw move" width="600">

**If the wizard moves the rig** ("Yaw: get your motion profile ready"): after roll and pitch the
wizard slides its pretend car sideways, by up to 10° of slip angle. The rig only turns if your
motion profile uses that:

In SimHub (names as they appear in SimHub's Motion plugin; they were read from the installed
plugin, not checked on screen):

1. Open the Motion profile used for DiRT Rally 2.0.
2. Enable **Rear Traction loss to yaw** (short name "TL Yaw"), with its **Gain** above zero. By
   default it copies the settings of **Rear Traction loss to roll**. This is the effect the
   wizard's sideways slide drives. Its "Source algorithm" can stay on "Traction loss angle".
3. **Yaw** (the car's heading) also answers, because the pretend car's heading swings with the
   slide, but it washes back to centre; it needs a game that reports yaw.
4. Both effects only exist when the rig's geometry has a yaw axis. A rig with a dedicated
   traction-loss axis uses **Rear Traction loss** on the "Traction Loss Axis" instead.
5. The effect's gain is multiplied by the category gains **Primary platform** and **Orientations
   and accelerations**; neither may be zero.
6. **Washout** does not have to be off. SimHub reports the rig position after washout, smoothing,
   gains and axis limits, the same pose it sends to the actuators, so washout cannot make the
   result wrong; it only makes the moves smaller, because it pulls the rig back towards centre.
   With gentle settings the wizard's swinging test move gets through. "Yaw" has washout on by
   default; the traction-loss effects have it off unless your profile switched it on. We recommend
   turning Washout off on the effects you use for the test, and back on afterwards, if the Yaw row
   stays small. The alternative is to answer "I'll start the test in my motion software" and complete
   the moves with SimHub's manual control.
7. Check the size. The test slide is about 10° of slip at 72 km/h. With SimHub's default **Motion
   scaling** for traction loss (30° in > 10° out) that turns the rig about 3°. If the Yaw row stays
   small, raise the output side or the gain for the test.

In other motion software (FlyPT Mover), or with the Sim Racing Studio API: the yaw or
traction-loss axis must be switched on and driven by the car's sideways slip, with limits, dead
zones and smoothing loose enough for 3° or more of travel.

If the Yaw row ends at "none found", go back and choose "I'll start the test in my motion
software" to turn the rig yourself. Roll and pitch are measured either way. Yaw is tried three
times and then left out.

Does the profile's input / output scaling matter otherwise? Not for roll and pitch: the wizard
raises its command until the rig reaches the test size, and the calibration solves how the
reported angle relates to the real one. For yaw it decides whether the capped 10° slide is enough
to move the rig at all, which is what step 7 is about.

**If you run the test yourself** ("Yaw: step 2 of your test"): run your roll and pitch tests as
usual. When the recording page says "Step 2 of 2: now run the yaw test", turn the rig
slowly left and right, 3° or more, several times. SimHub's monitor has "Start roll test" and
"Start pitch test" but no yaw test, and its "Quick axis test" covers pitch and roll only, so use
SimHub's manual control (the simulated state dialog, which also has "Automated test cycles") on
the yaw axis. Movement made there does reach the motion compensation output, and you complete
each move yourself. The wizard waits a
minute; **Solve now** leaves yaw out.

If the Yaw row stays at "not yet" while the rig turns, yaw is not part of the motion compensation
output. In SimHub, check the motion compensation filter settings: they have separate items for
"Yaw", "Dedicated traction loss/dual traction loss Yaw" and "Dedicated Yaw". The monitor's own
"Yaw", "Yaw (TL)" and "D. yaw" rows show what SimHub is producing.

### 4b. Safety — "The rig is about to move"

Shown only for the built-in sender. It states that the wizard will tilt the rig gently, starting
with very small moves and never more than a few degrees, and asks you to make sure nobody and
nothing is near the rig, that you are seated and belted, and that the emergency stop is within
reach. **All clear - start moving** needs a deliberate press (3 seconds of gaze).

What the sender does:

- It starts at one tenth of its hard cap and raises the amplitude slowly while it watches the rig
  pose your motion software publishes. The target is 5° of rig movement per axis (settable 2–6°).
- It moves roll, then pitch, then tries **yaw**, then all of them together. Yaw is commanded as a
  slip angle of the car (the car's heading turns while it keeps travelling straight), which is what
  drives a yaw or traction-loss axis in most motion profiles. A rig that does not answer on yaw
  within about 6 seconds is left alone: the yaw channel is dropped and not tried again.
- Every move is a windowed sine. Nothing is stepped.
- The command is capped at 8° of car angle, 0.5 g and 10° of slip angle, whatever the rig does.
  Without a measured response it never goes above half of that.
- It stops by itself, ramping to neutral in about 1.2 seconds, when the rig does not respond, when
  the wizard or driver goes away, when the headset is no longer tracked, and when you press `Esc`
  or Cancel.

### Countdown

<img src="images/wizard-countdown.png" alt="Countdown" width="600">

Before the wizard moves the rig itself, the page shows "The rig is about to move", the text "I'm
about to begin moving the rig. Press Cancel (or Esc) to stop." and a large 3 … 2 … 1. Nothing is
sent to the rig before the countdown has run out. The same countdown appears again before the
check in step 7. There is no countdown when you start the test in your motion software, because
then you start the motion yourself.

### 5. Recording — "Recording - keep your head still"

<img src="images/wizard-recording.png" alt="Recording" width="600">

The driver records telemetry and the raw headset pose at 200 Hz. Compensation is off during the
recording. The page shows:

| Element | Meaning |
|---|---|
| Pitch and roll bars | Peak-to-peak rig angle seen so far. A bar is "done" at 1.5°; the bar is full at 4°. |
| Yaw bar | Shown when you answered that your rig can turn. It reads "not yet" until the rig turns by 0.5° or more, then the angle; "none found" means the wizard's own yaw move got no answer from the rig. |
| "Your own head movement" | Appears with the live estimate when your headset does the measuring. How much your head moved against the seat over the last two seconds, beyond what the rig's movement explains: "still" below 3 mm, "a little" up to 6 mm, "moving" above. |
| "Headset travel" | How far the headset moved, full at 30 mm. With a probe it reads "Controller travel". On a rig with a yaw axis it gives way to "Your own head movement" once that bar appears. |
| "Recorded" | Seconds recorded against the time needed. |
| Live estimate | "Pivot so far: 62 cm below and 20 cm behind your headset · roll inverted · delay 35 ms". Updated about once a second. |
| Status line | What the wizard is waiting for. |

With your own motion software the page guides you: "Start the roll test in your motion software
now", then "Roll is recorded. Now run the pitch test", and so on.

**Quality gate.** The wizard solves by itself when all of this holds:

- both roll and pitch are recorded (at least 1.5° each);
- both reached 3° peak-to-peak, the size wanted for an accurate result;
- the live estimate has settled: over a 6-second window with at least five updates, the reference
  point and pivot moved less than 1 cm and the heading less than 0.5°;
- at least 12 seconds are recorded.

Fallbacks, so the page never hangs:

| Situation | The wizard solves after |
|---|---|
| Good moves, but the estimate keeps moving | 40 s |
| No live estimate available | 20 s with both axes |
| Small moves (under 3°) or only one axis | 45 s |

With small moves the page says "Bigger moves give a more accurate result: 3° or more of roll and
pitch is ideal. Run the tests again with a larger amplitude, or simply wait - it continues by
itself."

**Holding your head still.** If "Your own head movement" stays above 6 mm for three seconds, the
status line reads "Hold your head still: it is moving about 9 mm against the seat. Rest it firmly
against the headrest - the measurement follows your headset." With the built-in sender, eight
seconds of this within one recording make the wizard stop the rig and show "Slowing the test moves
down": "Your head has been moving a lot against the seat, so I'm going to slow the rig's test
moves down to 50 %. The test will take longer, but the moves should be less jerky and easier to
sit through." After the notice and a new countdown the recording starts again at half speed. With
your own motion software the wizard cannot slow anything down and only shows the warning.

**Yaw.** With the built-in sender on a rig that answers on yaw, the wizard also waits for the yaw
move to be recorded and the time limits are about a third longer. With your own motion software,
the page asks for the yaw test once roll and pitch are recorded: "Step 2 of 2: now run the yaw
test. Solve now leaves yaw out (waiting 60 s)."

The result page then says which it was: "Yaw was measured too", or the warning "Yaw was not
measured: the rig did not turn…" with what to do. If the wizard's own yaw move finds nothing on a
rig that does have a yaw or traction-loss axis, your motion profile does not turn the car's slip
angle into yaw; see [the yaw page](#4a-yaw--can-your-rig-turn-yaw). None of this applies when you
answered that your rig only tilts.

With the built-in sender the title first reads "Warming up": the ramp-up is not used for the
solve, because a pivot solved from tiny angles is limited by noise. When the amplitude has
settled (or after 60 s at most) the recording restarts and only full-size moves count.

**Solve now** is enabled once the driver has enough movement to solve, or after 10 seconds.
**Cancel** discards the recording and stops the sender.

Then: "Working it out... Calculating where your rig pivots."

### 6. Result — "Found it"

<img src="images/wizard-result.png" alt="Result" width="600">

The wording depends on what was found. Read it carefully; it distinguishes two points.

- **Physical pivot.** "Your rig pivots about a point 62 cm below and 20 cm behind your headset."
  This is the point of the rig that stays still during the recorded moves.
- **Telemetry reference point.** "Your motion software reports movement relative to a point …
  your headset - that is normal, and it is what the compensation uses." This line appears when
  the two points differ by more than 5 cm. SimHub publishes translations together with its
  rotations, which amounts to describing the motion about a different point. The compensation
  uses the reference point, because that is the point the telemetry is consistent with. Nothing
  is wrong when the two differ.
- If the physical pivot could not be computed, only the reference point is reported: "Your motion
  software reports the rig's movement relative to a point … your headset. That is what the
  compensation uses."

Further lines:

| Line | Meaning |
|---|---|
| "Headset movement caused by the rig in this recording: 45.0 mm, predicted with compensation: 3.1 mm" | RMS headset movement in the recording, raw and with the solved model applied to the same recording. |
| "Your motion software reports roll inverted - corrected automatically" | A negative gain was solved for that axis. Also shown: "… 20 % larger than the rig really moves". Only rotation axes are reported. |
| "Left / right check: the reference point is 2 cm to the right of your head, facing 3° to the left of where you looked during the test" | A plausibility check you can compare with the marker. |
| "The rig reacts 35 ms after it is reported - the compensation waits for it" | Solved latency above 5 ms. Negative: "reported … ms late - the compensation predicts ahead". Otherwise "No noticeable delay". |
| "Height of the pivot could not be measured - record a roll or pitch test to pin it down" | A component the recorded moves could not determine. Similar lines exist for left/right (needs roll) and front/back (needs pitch). The previous offset is kept for that component. |

**Apply** continues. **Record again** repeats the recording.

If the solve failed the page is titled "That did not work yet" and explains why. From the second
rejected recording on, the title counts them ("That did not work yet (attempt 2)"). Below the
explanation the page shows what was measured, for example "Measured: the rig's movement explained
only 31 % of your headset's movement (at least 50 % is needed)", and the last two earlier attempts
with their reasons. The four reasons are listed in
[troubleshooting.md](troubleshooting.md#calibration-failed).

When the headset did not follow the rig and the built-in sender is moving it, the page adds "The
next try moves the rig at half speed. It takes longer, but the moves are gentler and it is easier
to keep your head still", and **Record again** does that. After two such rejections it suggests
letting a controller on the headrest or the seat do the measuring (step 3b).

### 6b. "One question"

"Does your play space stay exactly the same between sessions?"

| Answer | Effect |
|---|---|
| "Yes - I use base stations (Lighthouse)" | The solved pivot is stored as a fixed place in the room (`tracker.load_ref_pose_from_file = 1`, the "locked" reference pose). Later calibrations restore exactly that pose. |
| "No, or not sure - inside-out tracking" | The pivot is found again from your head position and the stored offsets each time you calibrate. Choose this for Quest, Pico, Windows Mixed Reality and similar. |

Do not lock on a headset whose tracking origin moves between sessions. A locked pose would then
sit in the wrong place.

Either way the driver now writes the offsets, gains and latency into the settings, sets the
translation and rotation filter strengths to 0 (motion-software telemetry is already smooth and
the filters would only add lag), calibrates onto the solved pose, saves the ini and switches
compensation on.

### 7. Checking the result

<img src="images/wizard-verify.png" alt="Verification result" width="600">

The rig has to move again while compensation is on:

- With your own motion software: "Start a test move again in your motion software (roll or pitch
  test). Keep your head still against the seat."
- With the built-in sender: countdown, then it moves by itself, all calibrated axes together and at
  the speed of the recording. At half speed the check lasts twice as long.
- With a tracker: "Move the rig now (any test move) and keep your head still against the seat."

Measuring starts when the rig's rotation telemetry has changed by 0.5°. It lasts 15 seconds and
shows "Remaining movement" live. **Skip the check** goes straight to the last page.

The verdict page reports, for example: "While the rig moved 4.2°, your view moved 2.6 mm on
average (5.9 mm at most) and turned 0.11°. This includes any movement of your own head in the
seat."

| Average movement | Title | Buttons |
|---|---|---|
| under 2 mm | "Excellent - rock solid" | Check again, Refine, Finish |
| 2 to 5 mm | "Good" | Check again, Refine, Finish |
| 5 mm or more | "Not quite there yet" | Keep it anyway, Refine |
| Rig moved less than 1° | "The rig hardly moved" | Check again, Finish anyway |

**Refine** switches compensation off and records again. It is offered up to three times. With a
tracker, or if the driver delivers no measurement, the automatic check is skipped with a note to
drive a little and look at the cockpit.

### 8. Finish — "All set"

- Toggle **Switch on automatically when SteamVR starts**. It is preselected only if you locked the
  pivot, because only a fixed pivot is safe to activate unattended.
- Reminders: `CTRL+INS` switches compensation on and off; `CTRL+DEL` re-centres it.
- **Vibration filter** opens the filter page, see [daily-use.md](daily-use.md#vibration-filter).
- **Save and close** stores `auto_activate`, sets `wizard_completed = 1` and saves. An end card follows: who made the software, the projects it builds on, and two charities that help more people play video games. **Close** ends the wizard.

### "Something needs your attention"

Any failure in the flow stops the sender and shows this page with the reason and **Try again**.
Examples: "The connection to the driver was lost. Is SteamVR still running?" and "The headset is
no longer tracked, so the rig was brought back to rest."

## Using a controller as a probe

The headset sits on a head, and a head wobbles. A controller fixed to the seat does not. On the
probe page you can let a controller (or a spare tracker) do the measuring.

**It is a one-time test.** The controller or tracker only has to be on the rig while the wizard
records and checks, a few minutes in all. Take it off again afterwards: nothing has to stay
mounted for daily use, and the result is kept until you run the wizard again.

**Where to put it.** The best place is the headrest or the top of the seat back, strapped or
taped so that it cannot shift or rattle:

- It is far from the rig's pivot, so it swings further for the same tilt. Tracking noise is then
  a smaller part of what it measures, and the pivot and gains come out more accurately.
- It rides on the part that carries your head. If the seat back flexes against the seat base, the
  headrest shows the movement your head actually gets.

**Next best: your headset.** If you cannot fix a controller to the headrest, skip the probe and
measure with the headset. It measures at your head itself, so the result follows how the rig's
motion physically reaches your head through the seat and your body. The price is that you have
to keep your head still against the headrest; your own head movement is what makes a headset
recording fail.

**Acceptable, but less accurate: a controller on the seat.** Rest it on the part your body rides
on, not the frame underneath. It cannot wobble, but the result is less accurate for two reasons:

- Low on the seat it is close to the pivot, so it moves only a little when the rig tilts.
  Tracking noise is then a larger part of what it measures, and the pivot and gains are pinned
  down less precisely.
- It does not see what the seat back and headrest do. If they flex against the seat base, that
  movement reaches your head but not the controller.

1. Fix the controller to the headrest, or rest it on your seat. It must not shift, and the base
   stations must see it.
2. Select it in the list. Not sure which one it is? Select it and pick it up: the entry shows
   "moving: this is the one in your hand".
3. Optional: touch the controller to the middle of your seat base and press **Mark my seat base**.
   The result page then tells you how far the solved reference point is from that mark.
4. Put the controller where it will stay and press **Use this controller**. The button is enabled
   when the controller is tracked and holding still.

During the recording the page reads "The controller is measuring - you do not need to hold your
head still." If the controller loses tracking the recording pauses until it is visible again.
During the check, the verdict is taken from the controller: "Rig motion left over: 0.8 mm on
average…", with your own head movement listed separately.

If the result page says the controller "seems to have shifted on the rig", fix it more firmly and
record again.

The probe is cleared when the wizard finishes. Base stations and virtual devices are never offered
as probes. This step has only been run in the simulator.

## The dashboard tab

<img src="images/dashboard-home.png" alt="Dashboard tab" width="600">

With `[startup] dashboard_companion = 1` (the default) the wizard program stays running for the
whole SteamVR session and registers a tab named "Motion Compensation" in the SteamVR dashboard.
It exits with SteamVR.

| Element | Function |
|---|---|
| Status line | "Driver is running · rig position from: SimHub · calibrated", or what is missing. |
| "Motion compensation is ON / OFF" | Switches compensation on and off. |
| "Re-centre" | Calibrates: takes the current situation as the rig's resting position. Sit normally, rig at rest. |
| "Show pivot marker (RGB arrows)" | Shows or hides the marker, see below. |
| "Reference point: … to the right of your head, facing …" | Where the reference currently sits, for telemetry sources. |
| "Vibration filter: on (0.50)" / "off" | Opens the vibration filter page. |
| "Run setup again" | Starts the wizard. |
| "Quit" | Closes the companion for this session. |
| Bottom line | The driver's last message. |

The dashboard tab was written against the OpenVR headers and has not been confirmed in a headset
in its current form. The floating wizard panel has.

If `dashboard_companion = 0`, the driver starts nothing, not even the first-run wizard. Start
`ovrmc-wizard.exe --force` by hand in that case.

## The marker

The marker shows where the reference pose is, as three arrows: red to the right, green up, blue
forward. There are two implementations.

**Marker device.** If another driver provides a virtual controller whose serial number starts
with `MotionPoseVirtualController` (the separate `motionPose` driver does), this driver takes over
its pose and places it:

- at the reference pose moved by the current rig telemetry, so the arrows tilt with the rig;
- during a recording, at the running estimate, so you can watch it settle;
- after a solve and before Apply, at the solved pose.

`[startup] drive_marker_device` enables this, and `show_marker` shows or hides the arrows. The
dashboard toggle switches `show_marker` and saves. The wizard switches the marker on for the
recording, result and check pages and puts it back afterwards.

**Overlay marker.** Without such a device the wizard draws its own small overlays: a triad at the
reference pose, a yellow "pivot" label at the physical pivot, and a second triad in cyan, magenta
and yellow for the rig's current pose while compensation is active. It appears on the result and
check pages and with the dashboard toggle. This overlay marker has not been confirmed in a
headset.

How to read it: after a good calibration the triad's origin sits where the result page said, and
the blue arrow points where the rig faces. If it is clearly off to one side or turned, record
again with your head straight against the seat.

## Running the wizard again

- Dashboard tab → **Run setup again**.
- `ovrmc-wizard.exe --force` from the driver's `wizard` folder.
- Set `[startup] wizard_completed = 0` and restart SteamVR.

Useful options:

| Option | Effect |
|---|---|
| `--force` | Run even if setup was completed. If a wizard is already running, it is asked to show the setup. |
| `--desktop` | Desktop window only, no VR overlay. |
| `--demo` | No driver needed: runs against a built-in simulated rig. Good for looking at the pages. |
| `--target-deg <2..6>` | Rig amplitude the built-in sender aims for. Default 5. |
| `--slow` | Start with the test moves at half speed. |
| `--no-yaw-test` | The built-in sender does not try the yaw axis, and the yaw question is not asked. |
| `--yaw yes\|no` | With `--auto`: the answer to "Can your rig turn (yaw)?". Default: yes when the wizard moves the rig, no with your own motion software. |
| `--filter on\|off` | Vibration filter for the calibration. Default on. |
| `--sender-port <n>` | UDP port for the built-in sender. Default 20777 (DiRT) or 33001 (SRS). |
| `--sender-rate <60..1000>` | Packet rate of the sender in Hz. Default 333. |
| `--verify-seconds <3..120>` | Length of the check. Default 15. |
| `--no-countdown` | Skip the countdown. For tests. |
| `--auto`, `--source`, `--motion`, `--lock`, `--probe`, `--report` | Test mode that clicks through by itself. **With `--motion dirt` or `srs` it moves the rig without asking.** See [developer/building.md](developer/building.md). |
