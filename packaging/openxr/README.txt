OXRMC AutoCal
=============

Motion compensation for OpenXR headsets on motion rigs: keeps the VR view steady while
the seat moves, and finds your rig's pivot point by itself. It is the OpenXR edition of
OVRMC AutoCal: the same engine, calibration, setup wizard and desktop app, as an OpenXR
API layer instead of a SteamVR driver. Use it with headsets that do not run through
SteamVR (Meta Link, Virtual Desktop's VDXR, Pimax, Varjo, Windows Mixed Reality, ...).

If your headset runs through SteamVR, use OVRMC AutoCal (the SteamVR driver) instead.
With both installed, the SteamVR driver does the work in SteamVR and this layer stays
out of the way.

Requirements: Windows 10/11 (64-bit), an OpenXR runtime, motion software that publishes
the rig position (SimHub, FlyPT Mover, Sim Racing Studio, Yaw VR, Roto VR).

STATUS: release candidate. Its engine, calibration and wizard are those of OVRMC AutoCal,
which has been run on a Bigscreen Beyond and a Shiftall MeganeX Neo (SteamVR). The OpenXR
layer itself has only had short runs in a headset, with SteamVR as the OpenXR runtime.
Other OpenXR runtimes have only been covered by automated tests against a simulated
headset and rig.


INSTALL
-------
1. Unpack the whole zip file to any folder.
2. Close every VR game.
3. Double-click  install.bat  and answer the Windows administrator prompt with Yes.

The installer copies everything to
    %ProgramFiles%\OXRMC-AutoCal
registers the layer with OpenXR and asks whether you want Start Menu shortcuts.
If the original OpenXR-MotionCompensation is installed and switched on, the installer
offers to switch it off (two of them would compensate twice). uninstall.bat switches
it on again.


FIRST RUN
---------
1. Start your motion software and switch on its motion-compensation output.
2. Switch the headset on and start its software.
3. Start "OXRMC AutoCal Setup" from the Start Menu and put the headset on.
   The wizard appears in front of you; look at a button for 1.5 seconds to press it,
   or use the mouse or the Enter key on the desktop window.
4. Follow the wizard: it records while the rig makes small roll and pitch moves
   (your motion software's test, or it moves the rig itself if you choose so),
   works out the pivot and checks its own result.

Afterwards every OpenXR game is compensated.
    CTRL+INS   switch compensation on / off
    CTRL+DEL   re-centre
"OXRMC AutoCal Desktop App" shows the live status and all settings while a VR game or
the setup wizard is running.


SAFETY
------
This works around a physical motion platform with a person in it. The wizard can move
the rig by itself if you choose "Move the rig for me". Keep people and objects clear,
sit belted, keep the emergency stop within reach and start with small moves. If the
picture moves in a way that feels wrong, press CTRL+INS.


UNINSTALL
---------
Double-click  uninstall.bat  in  %ProgramFiles%\OXRMC-AutoCal  (or the Start Menu entry).
Your settings in %LOCALAPPDATA%\OXRMC-AutoCal are kept unless you run
    uninstall.bat -RemoveSettings

To switch the layer off without uninstalling, set the environment variable
DISABLE_OXRMC_AUTOCAL=1.


FILES
-----
Settings and logs:  %LOCALAPPDATA%\OXRMC-AutoCal   (OXRMC-AutoCal.ini, layer.log)
Guides:             docs\  in this folder, starting with docs\openxr.md

Licence: GPL-3.0 (see LICENSE). Third-party notices: THIRD-PARTY.md.