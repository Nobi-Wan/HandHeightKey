# HandHeightKey

**Press a key by raising your hand – in any OpenXR game.**

HandHeightKey is an OpenXR API layer for Windows that watches your tracked hands and presses a
key (or key combo) when a hand moves beyond a threshold: up, forward or back, measured from a
reference point you set yourself, for example your hands' rest position on throttle and stick.
It can also start an app, open a file or a URL. A small companion app lets you set everything
up while the game is running and shows your hands live.

Typical use: lift your hand off the HOTAS to toggle VR Hands Passthrough in Virtual Desktop to 
use a keyboard, a kneeboard, your streamdecks or button boxes without looking for a button.

![HandHeightKey companion app](docs/screenshot.png)

## Features

- Works with **any 64-bit OpenXR game** (DCS World, Microsoft Flight Simulator, …). No game
  mod needed: the layer is loaded by the OpenXR loader.
- **Per hand** choose what counts: *up*, *forward*, *back* or *off*, each with its own threshold.
- **Reference point** set with a key, key combo or **joystick button** (e.g. `JOY1 BUTTON5`).
  Holding that button for more than a second also sends the key once.
- **Tap** or **hold** mode, optional second tap when the hand comes back down, hysteresis and a
  minimum time against accidental triggers.
- **Start an app** (program, shortcut, batch file, document or URL) in addition to the key or
  instead of it.
- **Only while the game has the focus** (optional): no keys land in other windows after Alt+Tab.
- **Companion app** with a live view of both hands. Every change is saved and applied to the
  running game immediately. *Capture in 3 s* sets the thresholds from your real hand positions.
- **Lightweight:** about 0.2 µs of work per frame, no rendering, no GPU work.
- Installer.

## Requirements

- Windows 10 or 11, 64-bit
- An OpenXR runtime with hand tracking (`XR_EXT_hand_tracking`), e.g. Meta Quest Link,
  Virtual Desktop, SteamVR, Varjo or Pimax. If the runtime also offers
  `XR_EXT_hand_tracking_data_source`, hand poses derived from controllers work too.
- On Quest with Link: enable hand tracking in the headset, and in the Meta Horizon app's
  developer settings.

## Installation

1. Download `HandHeightKey-Setup-<version>.exe` from the [latest release](../../releases/latest).
2. Run it. It installs the companion app to `%ProgramFiles%\HandHeightKey\`, the layer to
   `%ProgramFiles%\HandHeightKey\OpenXrApiLayer\`, and registers the layer with OpenXR.
3. Start *HandHeightKey Companion* from the Start menu.

To uninstall, use *Settings → Apps*. The uninstaller asks whether to delete your settings as
well.

## Quick start

1. **Choose the key** in the companion app (*Action → Key / combo*), e.g. `F1` or `LCTRL+F2`.
2. **Choose the hand and direction** (*Hands*): e.g. right hand *up*, 0.20 m.
3. **Start the game**, put your hands in their rest position and press the **reference button**
   (assign one with *Learn…*) or click *Set in 3 s*. Nothing triggers until a reference point
   is set; the app shows that in red.
4. Raise your hand – the live view shows the value crossing the red threshold line and the key
   is sent. Fine-tune the threshold, or hold your hand where it should trigger and click
   *Capture in 3 s*.

Click **Info** in the app for a short guide with the same steps and the meaning of the live view.

## How it works

The reference point stores each hand's position plus the horizontal direction you were looking
at that moment, which defines "forward". It is saved and survives game restarts. Positions are
measured in the play area (OpenXR *stage* space), so recentering doesn't move the reference
point. Only if a runtime has no play area, the layer falls back to the head-based *local*
space; then recentering moves it, and the app says so.

A hand triggers once it stays beyond its threshold for the minimum time (default 150 ms). It
counts as lowered again when it comes back below *threshold − hysteresis* (default 10 cm).
If one active hand crosses its threshold, that is enough.

The reference button is read by the layer itself, so it works whatever window has the focus
and without the companion app running. Joystick buttons are read through the Windows joystick
API (up to 16 devices, 32 buttons each).

The key goes to the window that has the focus, normally the game. With **Game focus → Only
while the game has the focus**, gestures made while another window is in front are recognised
but held back. The app's header turns amber and counts them.

The app and the layer talk through named shared memory, so there is nothing to configure, and
it also works when the game runs as administrator.

## Settings

All settings can be changed in the companion app. They are stored in
`%LOCALAPPDATA%\HandHeightKey\`:

| File | Content |
|---|---|
| `HandHeightKey.ini` | all settings, with comments. Created with defaults if missing; delete it to reset. |
| `reference.ini` | the saved reference point (written by the layer). |
| `log.txt` | what the layer did, overwritten at each game start. |

The most important keys in `HandHeightKey.ini`:

| Key | Default | Meaning |
|---|---|---|
| `Key` | `F1` | key or combo, e.g. `SPACE`, `LCTRL+F2`, `NUMPAD5`, `0x4B` |
| `RefButton` | *(empty)* | sets the reference point: key, combo or `JOY1 BUTTON5` |
| `LeftAxis` / `RightAxis` | `off` / `up` | `off`, `up`, `forward` or `back` |
| `LeftThreshold` / `RightThreshold` | `0.20` | distance from the reference point in metres |
| `Mode` | `tap` | `tap` = short press, `hold` = held while the hand is beyond the threshold |
| `TapOnLower` | `1` | tap mode: tap again when the hand comes back |
| `Hysteresis` | `0.10` | metres the hand must come back below the threshold |
| `OnlyWhenForeground` | `0` | `1` = only while the game has the focus |
| `RunApp`, `RunPath`, `RunArgs`, `RunOn` | off | start a program, file or URL on `raise`, `lower` or `both` |
| `Joint` | `palm` | `palm`, `wrist`, `index_tip`, `middle_tip` |
| `LogHeights` | `0` | `1` = write hand values to `log.txt` once per second |

Changes made in the app apply to a running game immediately. Changes made by hand in the
file take effect at the next game start.

To switch the layer off for one launch, set the environment variable
`DISABLE_XR_APILAYER_NOVENDOR_HANDHEIGHTKEY=1`.

## Troubleshooting

- **Nothing happens:** check the companion app's header. Grey = the game hasn't loaded the
  layer (is it an OpenXR game? 64-bit?). Amber = hand tracking isn't available or key output is
  off. Red reference pill = set a reference point first.
- **Log says "Hand tracking: NOT available":** the runtime doesn't offer `XR_EXT_hand_tracking`.
  On Quest Link, enable hand tracking in the Meta Horizon app's developer settings.
- **Unreliable when raising the hand high:** the headset cameras may lose the hand above your
  head. By default the current state is kept while tracking is lost; lowering the threshold a
  bit usually helps.
- **Key doesn't arrive:** Windows blocks input into a window running as administrator when the
  layer runs in a non-elevated game. Run both the same way.
- **32-bit apps** can't load the 64-bit layer. OpenVR-only games need OpenComposite to run
  through OpenXR.
- **Other layers** (OpenXR Toolkit, OpenKneeboard, XRNeckSafer, …) coexist; this layer only
  reads poses and doesn't touch rendering.

## Performance

The layer's own work per frame – reading both hands, the state machine, polling the reference
button, publishing the live values – takes about **0.2 µs**, around 0.002 % of an 11.1 ms frame
at 90 Hz. It runs right after `xrWaitFrame`, never touches rendering or the GPU, and app starts
and file writes run on a background thread. Any noticeable cost would come from the runtime's
hand tracking itself, which the layer enables even if the game doesn't use it. To compare, start
the game once with the layer switched off (see above). The companion app is a separate process
and doesn't affect the game's frame time.

## Building from source

### Visual Studio 2022

Requirements: Visual Studio 2022 with the *Desktop development with C++* workload; optionally
[Inno Setup 6](https://jrsoftware.org/isdl.php) for the installer. No internet access needed:
the OpenXR headers are included in `third_party/openxr`.

Open `HandHeightKey.sln`, choose *Release* or *Debug* (x64) and build the solution.

| Project | Builds | Notes |
|---|---|---|
| Companion | `HandHeightKeyCompanion.exe` | start project |
| Layer | `XR_APILAYER_NOVENDOR_handheightkey.dll` | the JSON manifest is copied next to it |
| SelfTest | `layer_selftest.exe` | make it the start project and press F5 to test the layer |
| Installer | `HandHeightKey-Setup-<version>.exe` | Release only; warns and skips if Inno Setup is missing |

Output goes to `build\vs\bin\<Config>\`, the setup to `build\vs\installer\`. Shared compiler
settings are in `vs\HandHeightKey.props`. The static runtime is used, so no VC++
redistributable is needed.

### CMake

```
cmake -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --build build --config Release --target installer
```

Output lands in `build\bin\Release\`, the setup in `build\installer\`.

### Version number

The version is set only in `src/common/hhk_version.h`. The app, its file properties, CMake and
the installer read it from there.

### Testing a build without installing

Point the value under `HKLM\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit` at the JSON next to
your built DLL (and remove the installed one, or uninstall first).

## Tests

`tests/layer_selftest.cpp` loads the layer DLL the way the OpenXR loader does, with a mock
runtime underneath. It checks negotiation, `xrGetInstanceProcAddr` results and errors, instance
and session lifecycles without leaks, several instances and sessions, runtimes without hand
tracking, the trigger logic, the reference point, the app start and the focus option. It uses
its own temporary settings folder and never sends keystrokes.

### OpenXR Conformance Test Suite

The CTS certifies runtimes; there is no conformance certification for API layers. What it can
show is that the layer is transparent: a runtime must give the same result with the layer as
without it.

1. Download `openxr-cts-<version>-x64.zip` from the
   [OpenXR-CTS releases](https://github.com/KhronosGroup/OpenXR-CTS/releases) and unpack it.
2. Set a harmless key in the companion app (e.g. `F24`) and leave the layer enabled.
3. Run the non-interactive tests twice, with the headset on and the runtime started:
   ```
   set DISABLE_XR_APILAYER_NOVENDOR_HANDHEIGHTKEY=1
   conformance_cli "exclude:[interactive]" -G d3d11 --reporter ctsxml::out=without_layer.xml --reporter console

   set DISABLE_XR_APILAYER_NOVENDOR_HANDHEIGHTKEY=
   conformance_cli "exclude:[interactive]" -G d3d11 --reporter ctsxml::out=with_layer.xml --reporter console
   ```
4. Compare both summaries. Only tests that pass without the layer and fail with it point at the
   layer; runtimes are rarely 100 % conformant on their own.

## Project layout

```
HandHeightKey.sln          Visual Studio solution (projects in vs\)
CMakeLists.txt             CMake build
src/layer/                 the OpenXR API layer
src/gui/                   companion app (Win32 + GDI+), icon, manifest, resources
src/common/                settings, shared memory, version
tests/                     self-test with a mock runtime
installer/                 Inno Setup script and build script
third_party/openxr/        OpenXR headers 1.1.43 (Apache-2.0)
tools/make_icon.py         generates the icon (needs Pillow)
```

## Updating from 1.x

Version 1.x also had a *floor* mode (absolute heights) and a *reference space* setting. Both are
gone. Absolute thresholds can't be converted into distances from a reference point, so they are
replaced by starting values (up 0.20 m, forward/back 0.30 m); the axes are kept. After updating,
set a reference point once and adjust or capture the thresholds.

## License

HandHeightKey is released under the [MIT License](LICENSE).
The OpenXR headers in `third_party/openxr` are © The Khronos Group Inc., Apache License 2.0
(see `third_party/openxr/LICENSE`).

OpenXR™ is a trademark of The Khronos Group Inc. This project is not affiliated with or endorsed
by Khronos.
