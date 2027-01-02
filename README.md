# Vergil's Sin Devil Trigger (SKSE plugin)

Source of `VergilSinDevilTrigger.dll`, the SKSE plugin of
[Vergil's Sin Devil Trigger](https://www.nexusmods.com/skyrimspecialedition/mods/93726) on Nexus Mods (version 2.1.0),
by OmecaOne. Repository: https://github.com/OmecaOne/Vergil_Devil_Trigger
The plugin implements the mod natively (no Papyrus scripts):
- one all-in-one shout: tap to summon / dismiss the doppelganger, hold for the Sin Devil Trigger transformation;
- the transformation: buffs, magicka cost, size, and the devil costume drawn over the worn gear (it forms and dissolves);
- the doppelganger: a copy of the player that holds the player's gear and copies their moves and casts. It has a recall / sync
  key, a shift key (swap places, body double), the SSS taunt, and a stand guard while the player blocks;
- the taunt: draws, enrages or frightens the enemies around and gives magicka back; a dodge or block cancels it;
- optional support for Chaos Yamato: its scabbard, and its devil sword models during the transformation.

The DLL alone does nothing: it looks up forms in `OmecaOneVergilSDT.esp`, which ships with the Nexus release
together with the meshes, textures, sounds, Open Animation Replacer sections and `OmecaOneVergilSDT.ini`.

## Runtime requirements
- Skyrim SE 1.5.97 or AE 1.6.640+/1.7.x: one DLL for all of them, addresses and struct layouts are chosen at launch.
  Tested on 1.7.104, partly on 1.5.97; 1.6.x is untested. The plugin's log (`VergilSinDevilTrigger.log`) names the game version it runs on.
- [SKSE64](https://skse.silverlock.org/)
- [Address Library for SKSE Plugins](https://www.nexusmods.com/skyrimspecialedition/mods/32444)
- [Open Animation Replacer](https://www.nexusmods.com/skyrimspecialedition/mods/92109) 3.1.0 or newer: plays the shout clips and tells
  the DLL when they start. With an older version (or when another mod's shout animation wins) the DLL acts 0.6 s after the key
  press without the clip and logs a warning.
- Optional: [SKSE Menu Framework](https://www.nexusmods.com/skyrimspecialedition/mods/120352) (in-game settings page),
  [Precision](https://www.nexusmods.com/skyrimspecialedition/mods/72347) (ghost shield against arrows and spells),
  [True Directional Movement](https://www.nexusmods.com/skyrimspecialedition/mods/51614) (lock-on target for the doppelganger).

The mod's other requirements (animations, effects, masters of the ESP) are listed on the Nexus page.
[Flames of Coldharbour](https://www.nexusmods.com/skyrimspecialedition/mods/85425) is optional for the DLL: without it the summon's cold
fire and the body double's cold fire spells are left out.

## Building
Requirements:
- MSVC with C++23 support (Visual Studio 2022 17.x or newer), CMake 3.21+, Ninja
- [vcpkg](https://github.com/microsoft/vcpkg) with the environment variable `VCPKG_ROOT` set
- [CommonLibSSE-NG](https://github.com/alandtse/CommonLibSSE-NG) 16.x checked out somewhere, with the environment variable
  `COMMONLIB_SSE_FOLDER` pointing to it (17.0 changed its API and doesn't build this plugin yet)

```bat
git clone https://github.com/OmecaOne/Vergil_Devil_Trigger.git
cd Vergil_Devil_Trigger
cmake --preset relwithdebinfo
cmake --build build/relwithdebinfo
```

Run this in a Visual Studio x64 developer prompt. The DLL and PDB end up in `build\relwithdebinfo\`.
If the environment variable `SKYRIM_MODS_FOLDER` points to a mod manager's `mods` folder, each build is copied into the mod
folder `Vergil's Sin Devil Trigger` there (another name: `-DMOD_NAME="<name>"`, none: `-DDEPLOY_TO_MO2=OFF`).
`-DPLUGIN_RUNTIME=SE` or `AE` builds for one runtime only (for debugging); the default `ALL` covers both.

## Layout
| File | Contents |
|---|---|
| `src/plugin.cpp` | SKSE entry point, messaging, load order of the modules |
| `src/settings.cpp` | reads/writes `OmecaOneVergilSDT.ini`, applies values to perks, effects and globals |
| `src/menu.cpp` | SKSE Menu Framework settings pages |
| `src/input.cpp` | the doppelganger's keys (recall / sync, shift, taunt), key capture for the menu |
| `src/shout.cpp` | the all-in-one shout: tap / hold decision, OAR clip requests, clip markers and timings, the ready ring |
| `src/transform.cpp` | transformation stages, size, end conditions, Dante's Devil Trigger cross-check, cleanup of 1.3 saves |
| `src/cost.cpp` | magicka drain and activation cost |
| `src/visual.cpp` | the costume drawn over the worn gear (visual-only), its fade in / out, preloading |
| `src/doppel.cpp` | the doppelganger: spawn / banish, gear, combat style and AI gates, stats, perks, ghost shield, friendly hits, player name, effects, taunt, sneak, keys |
| `src/mimic.cpp` | the doppelganger copies the player's moves, casts and OAR animation picks |
| `src/taunt.cpp` | what a taunt or the doppelganger's dance does to the enemies (draw, enrage, fear), magicka back |
| `src/yamato.cpp` | Chaos Yamato: automatic scabbard, devil sword models during the transformation |
| `src/mute.cpp` | the doppelganger never speaks |
| `src/util.cpp` | form lookup, effects, delayed tasks |
| `include/PrecisionAPI.h`, `include/TrueDirectionalMovementAPI.h` | third-party API headers |

## Credits
- [VR3039x](https://www.nexusmods.com/profile/VR3039x?gameId=1704): VSDT Equip Fix (their SKSE rebuild of this mod's 1.3). Reused with
  their permission: the crash prevention for a banish during an attack (the disable waits until the attack ends) and the idea to
  copy the player's perks onto the doppelganger.
- Darenii ([Flames of Coldharbour](https://www.nexusmods.com/skyrimspecialedition/mods/85425)): the cold fire hand flames and
  ground fire hazard used at the summon and banish, and the body double's cold fire spells.
- ap05 (Judgement Cut End - ap05's Remake): effects, sounds and meshes the mod builds on.
- ItsMern ([Fitting Room](https://www.nexusmods.com/skyrimspecialedition/mods/185342), GPL-3.0): the two weapon model hooks in `src/yamato.cpp` follow its `WeaponHooks.cpp`.
- Kittytail: the arrival streak mesh (Wizarding Traversal) and the BodyRushingFireEffect flames of the devil form.

## License
GPL-3.0 with the modding exceptions in [`EXCEPTIONS`](EXCEPTIONS) (from the libxse plugin template).
The third-party headers (`include/PrecisionAPI.h`, `include/TrueDirectionalMovementAPI.h`) belong to their authors and are under their own terms.
