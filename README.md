# HKSR VR

Windows x64 OpenXR PCVR mod for Honkai: Star Rail, built on [HksrApi](https://github.com/Charl-Ep/hsr-api) and hosted by [Hksr.ModHost](https://github.com/Charl-Ep/hsr-mod-host).

## Features

- **Stereo PCVR rendering**: Dual-eye offscreen rendering via D3D11 shared textures and GPU fences (`Hksr.Vr.dll` + `HksrVr.exe`), with the 2D HUD projected onto a configurable spatial UI layer.
- **VR camera modes**: General follow/horizon/free camera modes plus an independent overworld first-person toggle (eye-locked, 6DOF head-follow, and fixed-height variants with configurable head visibility).
- **VR controls**: OpenXR controller mapping to virtual Xbox 360 gamepad input (via ViGEmBus), virtual pointer input with click stabilization for in-game UI and ModHost/SRMI overlays (including unfocused window support), and direct no-panel VR view manipulation (sticks, triggers, grip pull-world, and quick-switch buttons).
- **In-headset spatial settings & i18n**: 3-button forearm icon strip and modern Direct2D spatial settings panel with automatic 13-language localization following the game's language. Settings persist in `hksr-vr-settings.ini` beside `HksrVr.exe` with live reload.

## Behavior and risks

This is an unofficial third-party mod. `Hksr.Vr.dll` loads into the game process through `Hksr.ModHost.dll` and `Hksr.Api.dll`, hooks internal rendering/input paths, and streams stereo frames over local shared memory to `HksrVr.exe`.

> [!CAUTION]
> Provided as is, without guarantees of safety, stability, compatibility or account safety. **You decide whether to use this mod and assume the resulting risks and consequences.**

## Requirements

- Windows x64, D3D11, Microsoft Visual C++ x64 runtime
- An OpenXR-compatible PCVR runtime (e.g. Meta Quest Link, Virtual Desktop, SteamVR)
- [ViGEmBus](https://github.com/nefarius/ViGEmBus) driver (for virtual Xbox 360 gamepad input)
- [Hksr.ModHost](https://github.com/Charl-Ep/hsr-mod-host/releases/latest) and [HksrApi](https://github.com/Charl-Ep/hsr-api/releases/latest)

## Install and use

1. Install `Hksr.ModHost` (with `Hksr.Api.dll` and `api-manifest.json` inside `HksrModHost/`).
2. Download `HksrVr-<version>-win64.zip` from [Releases](https://github.com/Charl-Ep/hsr-vr/releases/latest) and extract the `HksrVr/` folder beside `HksrModHost/` (e.g. under `SRMI/Mods/`).
3. Launch the game through XXMI Launcher (with `Hksr.ModHost.dll` registered in Custom Libraries).
4. Start `HksrVr.exe` inside `HksrVr/`. VR activates automatically when your OpenXR headset session is ready; close the status window to exit VR.

## Configuration and logs

- Settings: `HksrVr/hksr-vr-settings.ini` (auto-saved from VR UI; editable while running).
- Game-side plugin logs: `HksrModHost/logs/hksr-latest.log` (accessible via **F7 → Open Logs**).
- VR app logs: `HksrVr/hksr-vr.log` (retains `hksr-vr-prev.log`).

## Build and test

Requires x64 MSVC (C++17), CMake 3.25+, Ninja, and an installed `HksrApi` SDK package (`HKSR_SDK_ROOT`):

```powershell
cmake -S . -B out/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON `
  -DHKSR_SDK_ROOT="C:/path/to/HksrApi" -DHKSR_VR_BUILD_DEVSIM=OFF
cmake --build out/release
ctest --test-dir out/release --output-on-failure
cpack --config out/release/CPackConfig.cmake -C Release -B out/packages
```

## License

[WTFPL v2](LICENSE). Third-party dependency licenses are included in `licenses/`.
