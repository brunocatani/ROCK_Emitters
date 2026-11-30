# ROCK Emitters

[![License: personal mod](https://img.shields.io/badge/license-personal%20mod-orange.svg?style=flat-square)](LICENSE)

> A Fallout 4 VR addon for ROCK that makes the things mounted on your weapon work in VR: laser sights put a dot where the muzzle points, weapon flashlights light the scene, and optic reticles stay on the point you will hit.

**ROCK Emitters is a personal mod.** The author will not release it on Nexus Mods, so do not expect it there: what is in this repository is all that is provided. It has no packaged release and no support, and you build and use it at your own risk. You may use its code in your own mods. You may not release it, or bundle it into your own mod, mod list or pack, without the author's explicit permission. See [License](#license).

## Table of Contents

- [Background](#background)
- [Install](#install)
- [Using it](#using-it)
- [Configuration](#configuration)
- [Building ROCK Emitters from source](#building-rock-emitters-from-source)
- [Credits](#credits)
- [License](#license)

## Background

[ROCK](https://github.com/brunocatani/ROCK) holds your weapon as a physical object, so its muzzle points wherever your hands put it. Weapon mods author their lasers, lights and reticles for the flat game: a laser beam is a fixed mesh, and a reflex sight's dot is drawn for one eye at one distance. ROCK Emitters replaces those with effects that follow the real muzzle.

What it provides:

- **Laser sights** - a weapon with a laser attachment casts a ray from its muzzle. Where the ray lands you see a dot, and a small light spills onto the surfaces around it. The dot is red, green or purple.
- **Weapon flashlights** - a weapon with a flashlight attachment gets a real light at the weapon, aimed along the barrel.
- **One trigger for both** - the trigger of your support hand cycles the weapon through Off, Laser and Flashlight, skipping what the weapon does not have. The attachment's own beam, dot and light are hidden, because ROCK Emitters draws them itself.
- **Corrected sight reticles** - the reticle of a reflex, holographic or similar sight is redrawn for each eye so it marks the point the muzzle ray reaches, seen through the sight's own glass. With a weapon in each hand, each sight follows its own weapon.
- **Reticle visibility** - weak reticle artwork is brightened, and reticles that would be missing or only a few pixels wide are recovered.

Lasers and flashlights are found from the emitters ROCK reports for the weapon and from the names weapon mods give their parts (laser sight, laser beam, flashlight, weapon light and the like), never from a list of supported mods. A weapon on which neither finds one keeps its original effects.

With a weapon in each hand, both sights are corrected, while the laser, the flashlight and their trigger serve one weapon.

## Install

ROCK Emitters has no packaged release. This repository is its source, kept as a reference for other mods: [build it](#building-rock-emitters-from-source) to use it.

### Requirements

- Fallout 4 VR `1.2.72.0` and [F4SEVR](https://f4se.silverlock.org/). The plugin refuses any other game version.
- [ROCK](https://github.com/brunocatani/ROCK) 1.0.4 or newer with its requirements. Without ROCK, or with a ROCK older than the one this build was made for, the addon stays off and the game keeps running.
- Optional: Mods Config FO4 VR, the in-game settings menu, to change the settings in the headset.
- Optional: [RPS UI Framework](https://github.com/brunocatani/RPS_UI_Framework), only for the laser's debug ray.

### Files

The build puts these into the mod folder you configure, under `Data`:

```text
F4SE/Plugins/ROCK_Emitters.dll
Textures/ROCK_Emitters/WeaponFlashlight.dds
ModsConfigFO4/Config/ROCK_Emitters/spec.json
ROCK_Emitters/third-party/
```

## Using it

- **Laser and flashlight:** hold the weapon with both hands and press the trigger of your support hand. Each press moves to the next mode the weapon has: Off, Laser, Flashlight, then Off again. Changing weapons starts at Off.
- **Sights:** nothing to do. Look through the sight and the reticle marks where the shot goes.

When another mod holds your support hand on a weapon part (a charging handle, a slide), the trigger belongs to that mod until the hand lets go.

## Configuration

With Mods Config FO4 VR installed, ROCK Emitters has its own page in that menu, with every option below. The game keeps running while the menu is open, and each change shows on your weapon as you make it, so you can tune the dot's size and brightness by eye. Save writes the settings file; Discard, or closing the menu without saving, puts back the values the file has.

The settings file is in your Windows Documents folder:

```text
My Games/Fallout4VR/Mods_Config/ROCK_Emitters/ROCK_Emitters.toml
```

The mod creates it with every option at its default the first time it starts, and later adds options a new version brings. Each option has its help above it as `##` lines, which the mod rewrites; your own notes on single-`#` lines above an option stay with it. Changes apply while the game runs. A value outside its range is logged and the last valid settings stay active.

All options are in `[Main]`:

| Option | Default | Purpose |
| --- | --- | --- |
| `Enabled` | `true` | Turns ROCK Emitters on. Every other option needs it. |
| `LaserEnabled` | `true` | The laser, with its dot, hit light and debug ray. |
| `WeaponEmitterControl` | `true` | Only weapons with a laser or flashlight attachment get one, switched by the support hand's trigger. Off gives every weapon an always-on laser, for testing. |
| `FlashlightEnabled` | `true` | The weapon flashlight. |
| `FlashlightIntensity` | `1.8` | Flashlight brightness (0.1 to 20). |
| `CorrectedReticles` | `true` | Corrects sight aim and parallax. Off keeps each sight's original reticle. |
| `ReticleVisibilityAssist` | `true` | Brightens weak reticle artwork and recovers missing or tiny aim marks. |
| `ReticleBrightness` | `2.0` | Brightness of corrected reticles while the visibility assist is on (0.25 to 16). |
| `DotEnabled` | `true` | The laser's dot. |
| `HitLightEnabled` | `true` | The light around the laser's dot. |
| `LaserColor` | `"Red"` | `Red`, `Green` or `Purple`. |
| `DotRadius` | `0.55` | Dot radius in game units (0.05 to 4). |
| `DotEmissionScale` | `32.0` | Dot brightness at distance (1 to 128). |
| `DotNearEmissionScale` | `64.0` | Dot brightness nearby (1 to 128), never less than `DotEmissionScale`. |
| `DotSurfaceOffset` | `0.05` | How far the dot stands off the surface, in game units (0.001 to 0.5). |
| `HitLightIntensity` | `6.0` | Brightness of the light around the dot (0.05 to 10). |
| `HitLightRadius` | `96.0` | Radius of that light in game units (1 to 512). |
| `HitLightSurfaceOffset` | `0.75` | How far that light stands off the surface, in game units (0.05 to 4). |
| `DebugVisualizer` | `false` | Draws the laser's ray. Needs RPS UI Framework. |
| `StereoDiagnostics` | `false` | Logs sight diagnostics for each eye. |
| `RenderPassTrace` | `false` | Crash research: logs which code frees a render pass while the frame is still being drawn. |

[ROCK_Emitters_example.toml](data/config/ROCK_Emitters_example.toml) is the file the mod writes for all defaults. It is a reference only, never a file to install.

Upgrading from a version that used `ROCK_Emitters.ini`: the first start carries every option you changed into the TOML file.

The log is `Documents/My Games/Fallout4VR/F4SE/ROCK_Emitters.log`. When reporting a problem, include the weapon, its attachments, the mod they come from and the log from that game session.

## Building ROCK Emitters from source

### Prerequisites

- Windows x64 with Visual Studio 2022 (v143 toolset and a Windows SDK), with Desktop development with C++.
- CMake 4.2 or newer.
- [vcpkg](https://github.com/microsoft/vcpkg), with the `VCPKG_ROOT` environment variable pointing to it.
- Checkouts of [CommonLibF4VR](https://github.com/ArthurHub/CommonLibF4VR), [ROCK](https://github.com/brunocatani/ROCK), [RPS UI Framework](https://github.com/brunocatani/RPS_UI_Framework) and [RPS Framework](https://github.com/brunocatani/RPS_Framework).

The mod uses C++23. vcpkg installs the other libraries from `vcpkg.json`.

### Build

First build RPS Framework from its own checkout. Its `custom-fast` preset stages the package this mod links for its settings file:

```powershell
cmake --preset custom-fast
cmake --build --preset custom-fast
```

Then copy [CMakeUserPresets.json.template](CMakeUserPresets.json.template) to `CMakeUserPresets.json`, which Git ignores, and set:

- `COPY_PLUGIN_BASE_PATH` to the mod folder the build deploys into (a mod manager's mod folder or the game's `Data` folder);
- `COMMON_LIB_F4VR_PATH` to your CommonLibF4VR checkout;
- `ROCK_INCLUDE_DIR` and `RPSUI_INCLUDE_DIR` to the `include` directories of ROCK and RPS UI Framework;
- `RPSFramework_DIR` to `build-fast/stage/lib/cmake/RPSFramework` in your RPS Framework checkout.

From this repository's root:

```powershell
cmake --preset custom-fast
cmake --build build-fast --config Release --target ROCK_Emitters
```

The build copies `ROCK_Emitters.dll`, its `.pdb` and `ROCK_Emitters_CrashCapture.exe` to `F4SE/Plugins` in that folder, and the contents of `data/mod` to its root.

The addon requires each ROCK interface at the minor version of the headers it was compiled against, so build against the headers of the ROCK you run.

`ROCK_Emitters_CrashCapture.exe` is a diagnostic helper that does nothing unless the build sets `ROCK_EMITTERS_CRASH_CAPTURE_DIRECTORY` to a folder for crash snapshots; [tools/inspect_crash_snapshot.py](tools/inspect_crash_snapshot.py) reads them.

### Tests

Tests share `build-fast` but are built only on request:

```powershell
cmake --build build-fast --config Release --target build_tests
ctest --test-dir build-fast -C Release --output-on-failure
```

They cover the settings file and its example, the Mods Config page against the options the mod reads (each option on the page with the mod's default, and slider ends the mod accepts), the muzzle ray and laser dot rules, reticle qualification and projection, the trigger's mode cycle and part naming, the ROCK connection and the crash capture helper.

### Source layout

| Path | Contents |
| --- | --- |
| [data/config](data/config/) | Example settings file, a reference only |
| [data/mod](data/mod/) | Files installed with the plugin: the Mods Config page (`ModsConfigFO4/Config/ROCK_Emitters/spec.json`), the flashlight texture and third-party notices |
| `src/ROCKEmittersMain.cpp` | F4SE Query and Load |
| `src/runtime/LaserRuntime.cpp`, `src/runtime/RockConnection.h` | The ROCK connection, the per-weapon muzzle ray and the trigger |
| `src/runtime/WeaponEmitterScene.cpp`, `src/runtime/WeaponEmitterPolicy.h` | Finding a weapon's laser and flashlight parts and hiding their own effects |
| `src/runtime/LaserDotScene.cpp`, `src/runtime/LaserHitLightScene.cpp` | The dot, its light and the flashlight |
| `src/runtime/ReticleRenderer.cpp`, `src/runtime/ReticleQualification.cpp`, `src/runtime/ReticlePolicy.cpp` | Finding a sight's reticle and glass, and redrawing the reticle |
| `src/runtime/EmitterConfig.cpp`, `src/runtime/EmitterSettingsFile.cpp` | The settings file, and the preview values laid over it while the Mods Config page is edited |
| `src/mods-config` | The client of Mods Config FO4 VR's native API; `ModsConfigFO4Api.h` is Mods Config's own header, copied as is |
| `src/support` | Logging and the crash capture helper |
| [tests](tests/) | Tests |

## Credits

Thanks to [Arthur](https://github.com/ArthurHub) for [F4VR-ImmersiveFlashlight](https://github.com/ArthurHub/F4VR-ImmersiveFlashlight): the flashlight's light pattern, `WeaponFlashlight.dds`, is that mod's `4_F4_PA_Dim.DDS` texture, and the weapon light's appearance follows it. Its license and a notice are installed with the texture and kept in [data/mod/ROCK_Emitters/third-party/ImmersiveFlashlightVR](data/mod/ROCK_Emitters/third-party/ImmersiveFlashlightVR/).

## License

[Personal Mod License](LICENSE): the GNU GPL v3's terms with two added rules. In short:

- You may read, build, run and change ROCK Emitters for yourself.
- You may copy parts of its code into a different mod of your own. Those parts are then under the GNU GPL v3.
- You may not release ROCK Emitters, a build of it or a renamed or repackaged version of it, on Nexus Mods or any other mod site, mod list, collection or pack, without the author's explicit permission.
- You may not bundle it into your own mod, mod list or pack without that permission. Name it as a requirement and link to this repository.

The license text decides; this summary does not replace it. The flashlight texture named in the credits keeps its own license.
