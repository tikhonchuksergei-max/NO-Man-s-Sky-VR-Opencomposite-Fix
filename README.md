# No Man's Sky VR — Enhanced OpenComposite

This x64 OpenComposite build restores controller input and lets No Man's Sky use its built-in eye-tracked foveated rendering through OpenXR. It runs without SteamVR and keeps the game's original controller bindings.

**Eye Tracking, Dynamic Foveated Rendering & Controller Fixes**

## v1.1.0

[Releases](https://github.com/tikhonchuksergei-max/NO-Man-s-Sky-VR-Opencomposite-Fix/releases) · [Tested build](https://github.com/tikhonchuksergei-max/NO-Man-s-Sky-VR-Opencomposite-Fix/actions/runs/49422468224) · [Matching source](https://github.com/tikhonchuksergei-max/NO-Man-s-Sky-VR-Opencomposite-Fix/tree/59526d9dc1f6025b95385c073b46ce75f18327fc)

The Windows x64 DLL is identical to the RC1 binary tested on both headsets. Its diagnostic line still reads `v1.1.0-rc1`. DLL SHA-256 is `904e6c8bb4310d55dad8417fed76e6319f678b74e31d972d1a6c447bcf68c267`.

### Eye tracking

Select the headset's OpenXR runtime and calibrate eye tracking. Enable foveated rendering and eye tracking in the game. With your head still, look from side to side and check that the sharp area follows your gaze.

The runtime must expose `XR_EXT_eye_gaze_interaction` and report gaze support for the headset. OpenComposite projects the combined gaze direction into each eye and supplies the centers to the game. No Quad Views layer is required. The game controls the size of the sharp area. Invalid or stale samples are discarded.

On headsets without gaze support, including Quest 3, the eye tracking option should stay unavailable. Controller fixes work independently of gaze. For diagnostics check `%LOCALAPPDATA%\OpenComposite\logs\opencomposite.log` for `[NMS-DFR]`. The log omits gaze coordinates.

## What is fixed

- D-pad inputs no longer depend on pointing at wrist menus or other UI elements.
- Galactic map filters, inventory navigation and teleportation D-pad inputs work again.
- Original spacewalk controls are restored: the left stick translates normally; holding the right stick click (R3) switches horizontal left-stick movement to rotation.
- Original game bindings are preserved. No custom R3 chord or modified binding JSON is required.

### Technical details

Both fixes are in `OpenComposite-NMS/OpenOVR/Reimpl/BaseInput.cpp`:

1. **D-pad action-set isolation:** parent actions are keyed by their owning action set as well as the input path and controller profile, preventing unrelated contexts from sharing the same parent.
2. **Digital action availability:** inactive D-pad parents and inactive click/touch sources are skipped. Valid digital action availability and change information are preserved when combining sources. Previously, an inactive D-pad parent could overwrite the availability of a bound but released button, including the spacewalk `run` action.

## Download and installation

1. Download the appropriate x64 `openvr_api.dll` from [Releases](https://github.com/tikhonchuksergei-max/NO-Man-s-Sky-VR-Opencomposite-Fix/releases). Extract the archive if necessary.
2. Close No Man's Sky.
3. Back up your existing `openvr_api.dll` in the game's `Binaries` directory.
4. Replace it with the downloaded DLL.
5. Ensure your headset's OpenXR runtime is configured and launch the game in VR.

If upgrading an existing OpenComposite installation, retain your working configuration and original game bindings. To revert, restore the backed-up DLL.

The DLL is a replacement runtime library, not a standalone installer. No controller editor is needed.

## Testing and compatibility

Both configurations passed the same Steam build tests for spacewalk rotation, galaxy map filters, inventory navigation and teleportation.

| Headset | OpenXR runtime | Controllers | Status |
| --- | --- | --- | --- |
| Pimax Dream Air | Pimax OpenXR | Pimax controllers | Dynamic foveation and controls verified |
| Meta Quest 3 | Virtual Desktop (VDXR) | Touch Plus | Fixed foveation and controls verified |

Both configurations used the Oculus Touch OpenXR interaction profile. Other headsets, controller profiles and game-store versions have not yet been verified for this fork. The fixes are not hardcoded to Pimax or Oculus Touch.

## Troubleshooting

### Pimax Dream Air

1. Open Pimax Play.
2. Set Pimax OpenXR as the active OpenXR runtime.
3. Ensure the headset and controllers are connected and tracking.
4. Launch No Man's Sky VR.

### Meta Quest 3 — Virtual Desktop

1. Open Virtual Desktop Streamer on your PC.
2. Navigate to **Options → OpenXR Runtime**.
3. Select **VDXR** explicitly instead of Automatic or SteamVR.
4. Connect your headset through Virtual Desktop.
5. Launch No Man's Sky VR.

SteamVR is not required for either tested configuration.

### Switching between headsets

Always verify the active OpenXR runtime before launching the game. Switching between Virtual Desktop and Pimax Play may change the active runtime.

### XR_ERROR_FORM_FACTOR_UNAVAILABLE

If the game fails to launch with this error in `opencomposite.log`, check that the correct runtime is selected and the headset is connected and ready. Close the game completely before switching runtimes.

To check the registered active OpenXR runtime on Windows:

```cmd
reg query "HKLM\SOFTWARE\Khronos\OpenXR\1" /v ActiveRuntime
```

An incorrect runtime can prevent initialization. Reinstalling the DLL or modifying controller bindings is not necessary to resolve an incorrect runtime selection.

## Build from source

The [Build OpenComposite workflow](.github/workflows/build-opencomposite.yml) builds the x64 runtime on Windows using Visual Studio 2022, CMake, Python 3.11 and the Vulkan SDK. It prepares the Vulkan headers and libraries under `OpenComposite-NMS/libs/vulkan`.

After preparing those dependencies, run:

```powershell
cmake -S OpenComposite-NMS -B build/opencomposite -G "Visual Studio 17 2022" -A x64
cmake --build build/opencomposite --config Release --target OCOVR --parallel
```

The workflow copies `build/opencomposite/bin/Release/vrclient_x64.dll` to `dist/openvr_api.dll` and uploads it as the `OpenComposite-NMS-x64` artifact.

## Reporting issues

Please include your headset, controllers, OpenXR runtime, game version, DLL version, steps to reproduce and relevant excerpts from `opencomposite.log`. Remove personal information from logs before sharing.

## Credits and license

- Original No Man's Sky VR fork: [j0ta4p3265-droid/no-mans-sky-vr-controller-tool](https://github.com/j0ta4p3265-droid/no-mans-sky-vr-controller-tool).
- OpenComposite upstream: [OpenOVR](https://gitlab.com/znixian/OpenOVR).
- This fork's input fixes were developed through iterative hardware testing and source/log analysis with assistance from OpenAI's ChatGPT.

The modified runtime and inherited controller tool are distributed under GPL-3.0. Third-party components retain their respective license notices.

This is an unofficial community project and is not affiliated with Hello Games, Valve or Pimax.
