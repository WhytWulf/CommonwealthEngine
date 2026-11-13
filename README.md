# CommonwealthEngine (working name)

A clean-room, not-for-profit community engine built on Unreal Engine 5.8.4 that loads your own legally owned Fallout 4 data at runtime. No Bethesda code or data is included or distributed.

- Design: [SPEC.md](SPEC.md)
- Decisions: [docs/adr](docs/adr)
- Licence: MIT for engine code (see [LICENSE](LICENSE)); separate tools may be GPL-3.0 (ADR 0002)

## Building and testing
- Build: `powershell -ExecutionPolicy Bypass -File Scripts\Build.ps1`
- Tests: `powershell -ExecutionPolicy Bypass -File Scripts\RunTests.ps1`
- Network smoke test (listen server + remote client, both headless on localhost): `powershell -ExecutionPolicy Bypass -File Scripts\NetTest.ps1 -Scenario basic` (or `-Scenario reject`); `-Scenario door` uses your game data: the joining player loads the host's cell (Vault111Cryo) and sees a door the host opens

## Viewing an interior cell
Loads a cell from your own game data (through your Mod Organizer 2 setup) and drops you in at its entry marker; fly with WASD + mouse.

```
"C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe" "C:\Projects\CommonwealthEngine\CommonwealthEngine.uproject" -game -windowed -ResX=1600 -ResY=900 -CECell=DmndValentines01
```

- Give the full path to the `.uproject` (a bare file name only works from the project folder; otherwise Unreal says "failed to open descriptor file").
- Add `-CEMo2="D:\Your\MO2 Instance" -CEMo2Profile="Your Profile"` to choose a Mod Organizer 2 setup; without them `TestData/testdata.ini` is used.

- `-CECell=` takes an editor ID (`Vault111Cryo`) or `Plugin.esm:FormID` (`Fallout4.esm:001E47`).
- `-CEShot=C:\path\shot.png` saves four views from the entry point (`shot_0.png` to `shot_3.png`), logs frame/GPU time and the settled exposure, and quits.
- `-CEView=X,Y,Z,Yaw[,Pitch]` starts the camera elsewhere (game units; Unreal yaw/pitch in degrees), e.g. to screenshot a particular spot. Screenshot and `-CEView` runs start in no-clip; add `-CEWalk` to stay on foot (the log then reports where the player stands and how far walls are in eight directions).
- You start on foot at the cell's entry marker, at the game's size (about 1.83 m tall): WASD move, mouse look, Space jump, Shift sprint. Level meshes collide using their own solid surfaces (not effects, decals or see-through surfaces); `ce.Collision 0` turns that off. Open the console (`~`) and type `tcl`, as in the game, to fly through walls (Space/E up, C/Q down); `tcl` again to walk. Press E (the game's Activate) facing a door to open or close it; doors and other objects with the game's Open/Close animations (vault doors, gates, container lids) play them and their collision moves with them. Load doors take everyone to the destination cell, arriving where the game puts you, indoors or out. Doors the game marks as open by default start open.

Exteriors: `-CEWorldSpace=Commonwealth` starts outside, at `-CEView=X,Y,Z,Yaw,Pitch` (game units) or on the ground in the middle of grid square `-CEGrid=X,Y`. The cells around the viewer stream in and out as you move (`ce.Exterior.Radius`, default 2 = 5 x 5 cells, about 290 m), each with its terrain (heights, vertex tint and up to six painted layers per quadrant) and references, including the worldspace's persistent ones. Streaming doesn't stall the game: reading files, parsing meshes, building mesh descriptions, decoding textures and cooking collision all run on worker threads, and the game thread spends at most `ce.Exterior.FrameBudgetMs` (default 4 ms) a frame turning the results into Unreal objects, nearest cells first (`ce.Exterior.MaxLoading` cells in flight). Only the first batch around the start point loads before play begins. For diagnosing streaming: `ce.Debug.AutoFly=<speed>` moves the player straight ahead (flies in no-clip, walks otherwise), `ce.Exterior.HitchLogMs` logs long frames with the streaming work behind them, and `-CEQuitAfter=<seconds>` ends a run. For now the sky, sun (late morning) and haze are fixed rather than read from the game's weather, and nothing is drawn beyond the loaded cells (no distant LOD). Water is a plane per cell at the cell's water height (XCLW, or the worldspace's), with Unreal's single-layer water shading coloured from the water type's shallow and deep colours and rippled by its noise normal map; the terrain hides it where the ground is higher. Swimming isn't in yet. Tile size, scroll speed and murkiness aren't in the game data in a usable form and are tuned by eye (`ce.Water.TileCm`, `ce.Water.ScrollScale`, `ce.Water.Scatter`, `ce.Water.Absorb`; `ce.Water=0` hides water). Two terrain settings are assumptions, not documented by the game data: textures repeat 12 times per cell (`ce.Landscape.TexturesPerCell`, from OpenMW's observation), and quadrants with no base texture use the Commonwealth's default ground material (`ce.Landscape.DefaultMaterial`). Joined players load the host's cell from their own game data and see doors open and close; for now everyone shares one cell (a load door moves the whole session). `-CEActivate` activates whatever the start view looks at, for testing. The `inspect` console command (open the console with the key left of 1, as in the game: it works with Shift held and on layouts where that key is a dead key, such as NZ Aotearoa) names the object under the crosshair: its reference and base form IDs, the plugins that last changed them, its mesh, and how its collision was decided. Collision follows the game's Havok data: a mesh is solid only if one of its Havok bodies is on a layer characters bump into (plants are on the non-collidable layer), and alpha-tested grass, plant, vine and leaf shapes inside otherwise solid meshes (grass on mounds, tree canopies) aren't solid (`ce.FoliageNotSolid`).
- Lighting follows the cell's data: its lighting template (inherited ambient, fog, light fade distances), directional ambient (a colour per facing direction, applied as a sky light so screen-space AO darkens corners), per-light fade adjustments, and the image space's eye adaptation range, bloom and colour grading.
- Console variables (applied when a cell loads; set them on the command line with `-ini:Engine:[ConsoleVariables]:ce.Lighting=1`):
  - `ce.Lighting` 0 = game-style (cell ambient, screen-space AO), 1 = Lumen: hardware-traced GI, which adds bounced light, and software-traced reflections. It costs about 13 ms GPU at 720p on an RTX 5070 Laptop, against about 4 ms for game-style. Hardware-traced Lumen reflections hang the GPU on that machine even in a scene of engine cubes with no lights, so they're turned off.
  - Rooms: like the game, only the rooms visible from the camera's room through portals (doorways) are drawn, using the cell's room and portal markers. Gaps in level geometry then show darkness instead of the rest of the level. `ce.RoomCulling 0` draws everything; `ce.Debug.Rooms 1` logs the camera's room. With the camera outside every room (there's no collision yet, so you can fly through walls) everything is drawn.
  - Glowing surfaces (lamp bulbs, light fixtures, screens, signs) use their material's emittance colour and glow map: `ce.EmissiveBrightness` scales them; like effects they keep their on-screen brightness at any exposure.
  - `ce.VolumetricFog` (default 1, 0 = off): a faint haze the cell's lights scatter in, giving halos around lamps and shafts past shadow-casting edges. It adds no colour of its own.
  - Debugging: `ce.Debug.Meshes` (1 = engine default material, 2 = engine cubes), `ce.Debug.MaxLights`, `ce.Debug.SkipMeshes=<substrings>` (leave matching meshes out), `ce.Debug.Effects` (1 no palettes, 2 no vertex colours, 4/8 show palette/vertex colour).
  - `ce.LightIntensity`, `ce.AmbientScale`, `ce.AmbientOcclusion`, `ce.LumenAmbientScale`, `ce.ExposureBias` (EV, negative = darker), `ce.AutoExposure`, `ce.Fog`, `ce.LightFade`, `ce.AmbientSRGB`.
  - `ce.AllLightsCastShadows 1` shadows every light, not only the few the game flags. It roughly doubles GPU time and darkens rooms, because the game places fill lights inside fixtures and behind walls expecting them to shine through.
  - Effect surfaces (glow cards, light cones, mist, dust, screens): `ce.Effects 0` hides them, `ce.EffectBrightness` scales their glow. Their glow keeps the same on-screen brightness at any exposure. The part the game marks as lit by the room is lit, and soft effects fade out where they meet geometry. Looping texture scrolls (drifting mist, dust in light beams, drips) play. Animated objects show their resting state: a surface whose looping animation holds it transparent (a sink's water switched off) is hidden. Alpha pulses, colour and scale changes don't play yet.
  - Refraction surfaces (water streams and splash ripples, heat shimmer) bend the scene behind them by their normal map: `ce.Refraction 0` hides them, `ce.RefractionScale` scales the bend. Ones that bend nothing at rest (a gear door's shimmer only shows while it opens) are skipped, as are effect-shader refraction surfaces for now.
  - Decals are lifted `ce.DecalOffset` cm (default 0.15) off the surface beneath to avoid flicker.
  - Debugging: `ce.LogSurfaces`, `ce.NoNormalMaps`.
- Base materials live in `Plugins/CEWorld/Content/Materials` and are generated by `Scripts\CreateMaterials.ps1`; rerun it after changing `Scripts/CreateMaterials.py`.

Not drawn yet: the cell's directional light, light flicker, actors (NPCs, creatures), effect shaders (glows, FX cards), landscape and exteriors, animated parts, particles.

## Test data
Real-data tests use `TestData/` (git-ignored); they are skipped when it's empty. Never commit game data.
- Copy a few `.ba2` archives and plugins (`.esm/.esp/.esl`) from your own Fallout 4 `Data` folder into it.
- To test your full load order, copy `docs/testdata.ini.example` to `TestData/testdata.ini` and point it at your Mod Organizer 2 instance and profile.
