# CommonwealthEngine (working name)

A clean-room, not-for-profit community engine built on Unreal Engine 5.8 that plays your own legally owned copy of Fallout 4, with your own mods and co-op multiplayer. It reads the game's data files when it starts. No Bethesda code or data is included or distributed, and it never runs or loads `Fallout4.exe` or its DLLs.

- Design and user stories: [SPEC.md](SPEC.md)
- Decisions: [docs/adr](docs/adr)
- Licence: MIT for engine code (see [LICENSE](LICENSE)); separate tools may be GPL-3.0 (ADR 0002)

Status: early and in active development. You can start a new game and play the opening. Expect rough edges, missing features and frequent changes.

## What works

**Game data and mods**
- Plugins (`.esm`, `.esp`, `.esl`, light plugins included), `.ba2` archives and loose files, with the load order, priorities and ini settings taken from your setup. See [Using your own game and mods](#using-your-own-game-and-mods).
- The game's compiled Papyrus scripts run in our own script VM, covering the game's natives and the common script-extender functions, all re-implemented natively. Mod scripts that need a script-extender DLL only get those functions when that DLL is installed in your setup (the DLL itself is never loaded).
- The game's own Flash menus (HUD, Pip-Boy, inventory, barter, containers, workbenches, character creation, favourites), plus mods' custom menus and mod configuration menus, run in our own Flash player.
- Saves of our own, kept per setup. Game updates and changes to your mods are guarded so a load order isn't broken (see SPEC.md).

**World**
- Interiors and the open world, streamed around the player without stalls, with distant LOD from the game's pre-built (or generated) LOD files.
- Terrain, grass, trees and plants that sway in the wind, power lines, decals, glowing surfaces, mirrors, effects, particles, fire and explosions.
- Time of day, climate and weather from the game data: sky, sun and moon, clouds, fog, god rays, rain, snow, lightning. Rain wets surfaces and snow (or sand in sand storms) builds up under the wind; roofs keep both off.
- Optional world-weather modes: winter, gloom, storms, sand storms.
- Water with depth, waves, foam, flow and an underwater view; you can swim.
- Lighting tuned beyond vanilla: screen-space bounce light, low-sun haze, sky shadowing under roofs, filmic grading. Lumen GI is opt-in.
- Texture streaming and a video-memory budget that adapts to your GPU.

**Characters and animation**
- NPCs and creatures built from the game's races, bodies, heads, morphs, outfits and skin, with physics on hair and cloth.
- Character creation with the game's own menu, including presets and face sculpting.
- The game's animation graphs: locomotion, sneaking, combat, draw and holster, reloads, furniture, idles, knockdowns and get-ups, ragdolls.
- Faces: expressions, plus lip movement generated from the voice audio.
- First-person view shows your own body; there's also a third-person camera.

**Gameplay**
- Combat with guns, melee, weapon mods, aiming down sights, hit reactions, damage and gore; stealth and pickpocketing.
- NPC AI: packages, patrols, guards, conversations and combat tactics.
- Dialogue, scenes and voice, quests and the radio.
- Settlements: building, snapping, power and wiring, scrapping, turrets, ratings.
- Weapon, armour, chemistry and cooking benches; power armour; Pip-Boy light.
- The opening has been verified from character creation through Vault 111 to leaving the vault.

**Multiplayer (co-op)**
- The host plays and the others join (listen server). The host owns the world, quests, time and weather.
- Each player has their own character, inventory, perks and level. Players can be in different places, indoors or out, at the same time.
- Joining checks that both sides have the content mods that must match. Visual mods (textures, meshes, looks, sounds) can differ between players.

## What doesn't work yet

- VATS is out of scope for now.
- Joining over the internet needs the host's port forwarded (7777 by default). There's no relay or invite system yet.
- There's no first-run setup picker: choose your setup with `GameData.ini` or the command line (below).
- DLL-based mods: only their script functions and features that have been re-implemented natively work. The DLLs themselves are never loaded.
- Lights carried by actors and magic effects aren't drawn (for example a robot's thruster glow).
- Trees in the distance look rough.
- Clouds are painted layers, not volumetric, and don't cast shadows yet. Water doesn't reflect the sky and clouds yet. Both are next on the visuals roadmap.
- There's no radio static. `.lip` lip-sync files aren't read; mouths move from the audio instead.
- Mods that need a fully scripted HUD replacement, or a posing menu, aren't supported yet.
- NPCs appearing in large groups can cause a short stutter, because bodies are built on the game thread.
- The first run stutters while shaders compile (there's no shader cache yet).
- The Shipping build configuration is untested.

## Using your own game and mods

The engine never changes your game or mod folders: it only reads them. It picks the setup to play from the first of these that names one:

1. **The command line:**
   - `-CEMo2="<MO2 instance folder>"`, optionally with `-CEMo2Profile="<profile>"`. Without a profile it uses the one Mod Organizer 2 has selected.
   - Or `-CEGame="<Fallout 4 folder>"` for a game without Mod Organizer 2.
2. **`GameData.ini` beside `CommonwealthEngine.exe`.** Copy `GameData.ini.example` and fill in one section:

   ```ini
   ; A Mod Organizer 2 setup: the folder that holds ModOrganizer.ini
   [Mo2]
   Instance=D:\Modding\Fallout 4
   ; The profile to play; leave empty for the one MO2 has selected
   Profile=Default

   ; Or a game without Mod Organizer 2: the folder Fallout4.exe and Data are in
   [Game]
   Path=
   ```
3. **`TestData/testdata.ini`** (for development; see Test data).
4. **The Fallout 4 installed on this PC** (Steam's or GOG's registry entry, else Steam's default folder).

**Each kind of setup:**
- **Mod Organizer 2:** point `Instance=` at the folder holding `ModOrganizer.ini`, and use `Profile=` to choose between profiles. The engine reads the mod folders in priority order, the profile's `plugins.txt` and its ini files, falling back to My Games' ini files if the profile has none. It sees them the way MO2's virtual file system shows them to the game. MO2 doesn't need to be running. A portable instance works the same way.
- **Vortex or the plain game:** Vortex deploys mods into `Data`, so no file is needed if the game is installed in the usual place; otherwise set `[Game] Path=`. The load order comes from `%LOCALAPPDATA%\Fallout4\plugins.txt` and the ini files from `Documents\My Games\Fallout4`.

Saves, mod settings and scripts' own files are kept per setup in `Saved\Setups\<instance>-<profile>` (`Saved\Setups\Fallout4` without MO2). One copy of the engine can play several setups without their saves mixing.

The engine reads mods' plugins, archives, meshes, textures, compiled scripts and menus. Script-extender DLLs aren't loaded; whether one is installed only decides which re-implemented functions that mod's scripts get.

## Playing

- **Build:** `powershell -ExecutionPolicy Bypass -File Scripts\Build.ps1` builds the editor; add `-Target CommonwealthEngine` for the standalone game.
- **Package a copy to play:** `powershell -ExecutionPolicy Bypass -File Scripts\Package.ps1` produces `Packaged\Windows\CommonwealthEngine.exe`.
  - Add `-Configuration Shipping` for a release build, or `-Out <folder>` to put it somewhere else.
  - The folder carries no game data and needs no editor, so it can be copied anywhere. Put your `GameData.ini` beside the exe.
- **From the editor build:**

  ```
  "C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe" "C:\Projects\CommonwealthEngine\CommonwealthEngine.uproject" -game -windowed -ResX=1600 -ResY=900
  ```

  Give the full path to the `.uproject`. This opens the main menu: New Game, Load, Settings, and Host / Join for multiplayer.
- **Start somewhere directly:** `-CECell=<interior editor ID or Plugin.esm:FormID>`, `-CEWorldSpace=Commonwealth -CEGrid=X,Y`, or `-CELoad=<save>`.
- **Time and weather:** `-CEHour=`, `-CEWeather=`, `-CETimeScale=`, `-CEWorldWeather=winter|gloom|storms|sand|climate`.
- **Console:** open it with the key left of 1, as in the game. Familiar commands work, such as `coc`, `tcl`, `tgm`, `setstage`, `gamehour`, `fw` and `inspect` (names the object under the crosshair). Engine settings are `ce.*` console variables; set them at startup with `-dpcvars=name=value,...`.

## Building and testing

- **Tests:** `powershell -ExecutionPolicy Bypass -File Scripts\RunTests.ps1`
- **Network smoke test** (listen server and remote client, both headless on localhost): `powershell -ExecutionPolicy Bypass -File Scripts\NetTest.ps1 -Scenario basic`. Other scenarios include `reject`, `door`, `weather`, `areas` and `build`; the ones that load cells use your game data.
- **Materials:** base materials live in `Plugins/CEWorld/Content/Materials` and are generated by `Scripts\CreateMaterials.ps1`. Rerun it after changing `Scripts/CreateMaterials.py`.

## Test data

Real-data tests use `TestData/` (git-ignored); they are skipped when it's empty. Never commit game data.
- Copy a few `.ba2` archives and plugins (`.esm/.esp/.esl`) from your own Fallout 4 `Data` folder into it.
- To test with your full setup, copy `docs/testdata.ini.example` to `TestData/testdata.ini` and point it at your Mod Organizer 2 instance and profile.
