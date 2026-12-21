# BioShock VR Launcher

A Windows launcher for playing **BioShock Remastered** (Steam) in VR with
[kschk24's BioShock Remastered VR mod](https://github.com/kschk24/Bioshock-Remastered-VR).
Set your options on one screen, then press **Launch VR**.

Unofficial fan project, not affiliated with 2K, Take-Two or the author of the mod.

## What it does

- **Comfort, Display, Menus, Controls:** the mod's most useful settings with plain descriptions, including turning,
  resolution, HUD size, weapon wheel, floating menus and left-handed play.
- **Buttons:** a picture of the Quest 3 controllers with what every button does. It follows your settings.
- **Tools:** reset to defaults, run the mod's `Setup.bat`, open the game folder and logs.
- **Launch VR:** saves your settings, prepares the game's config and starts BioShock through Steam.

It only writes the settings you changed, so comments, weapon grip tuning and everything else in `BioshockVR.ini` stay as
they are. Resolution, field of view and texture filtering are also written to the game's own `Bioshock.ini`, as the mod's
setup does. Settings are locked while the game is running.

## Download

Get `BioShock.VR.exe` from the [latest release](https://github.com/letmein-vr/BioShockVRLauncher/releases/latest) and run it from
any folder. There is nothing to install.

## You need

- BioShock Remastered on Steam, started at least once
- The VR mod installed in the game folder, with its `Setup.bat` run once. **The launcher does not include the mod.**
- A headset with an active OpenXR runtime (32-bit), or SteamVR

## Build

You need Visual Studio with the *Desktop development with C++* workload, and BioShock Remastered in your Steam library.

```bat
_build.bat
```

The result is a single file, `dist\BioShock VR.exe`, which needs nothing else installed.

The background and icon are 2K's artwork, so they are not in this repository. The first build makes them from the copy in
your own Steam library cache (`tools\make_assets.ps1`).

## Code

| File | Contents |
|---|---|
| `src/core.cpp` | Settings table, ini editing, finding and starting the game |
| `src/main.cpp` | Window, drawing and the tabs |
| `tools/make_assets.ps1` | Makes the background and the icon |

To add an option, add a line to `Settings::Settings()` in `src/core.cpp` and a `Draw("...")` in a tab in `src/main.cpp`.

These switches check the launcher without showing its window:

| Switch | Use |
|---|---|
| `--data <dir>` `--exe <BioshockHD.exe>` | Work on a copy instead of the real install. Set `GameIniPath=` in the copied `BioshockVR.ini`, or the real `Bioshock.ini` is written |
| `--set <option> <value>` `--save` | Change options and save |
| `--shot <png>` `--tab <0-5>` | Draw a tab into a PNG |
| `--launch` | Press Launch VR |

## Credits

- [kschk24](https://github.com/kschk24/Bioshock-Remastered-VR) for the VR mod
- [Dear ImGui](https://github.com/ocornut/imgui) (MIT, see `third_party/imgui/LICENSE.txt`)
- BioShock and its artwork belong to 2K / Take-Two Interactive
