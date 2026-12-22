# Clean-Room FO4-Compatible Engine — Specification

*Status: draft, design phase (2026-11-12). No code exists yet. Engine and networking: **Unreal Engine 5** (see "Engine Choice" and ADR 0001).*

## Problem Statement

I play Fallout 4 with a large Mod Organizer 2 setup (hundreds of mods). Modern rendering features such as DLSS 5 neural rendering and ReShade-style post-processing are only available through stacked injection layers (ReShade + RenoDX + DLSS5 feeder + ENB). These layers fight each other, cost frame rate (turning DLSS5 off improved performance), depend on unofficial or leaked DLLs, and can never get the clean scene data a native integration would. The original engine is also strictly single player, and the community multiplayer attempts have to fight the engine's single-player assumptions from outside the exe.

I can't change the original executable. Rebuilding it from decompiled code would be a derivative of Bethesda's code, and it isn't practical.

## Solution

A new, clean-room engine that works as a **drop-in replacement for Fallout4.exe**:

- It loads the user's own, legally owned Bethesda data files (ESM/ESP/ESL, BA2, NIF, DDS, BGSM/BGEM, PEX) natively at runtime. It ships no Bethesda code or data.
- It runs from the game folder and works under MO2's virtual file system without changes.
- It renders with a modern pipeline that has **DLSS (via NVIDIA Streamline, official SDK only)** and native post-processing passes built in.
- It is **multiplayer by design**: a server-authoritative listen server where the host plays and hosts, friends join, and everyone shares one world and one quest state while roaming freely and separately.
- It supports mods through a **three-tier mod system** and its own native plugin API. Binary F4SE compatibility is not a goal.

The engine is written from a specification built mainly from **public community documentation** (xEdit record definitions, NifSkope nif.xml, BA2 format docs, Creation Kit wiki, UESP). It is not written from decompiled code.

## Clean-Room Rules

1. **Separation.** Anyone (human or AI session) who has viewed disassembly or decompiled output of Fallout4.exe may write specifications but must not write engine code. Implementers work only from specifications and public documentation.
2. **Specs describe behaviour, not code.** Allowed: file layouts, observable behaviour, ordering of events, formulas observable from play or documented publicly. Forbidden: pseudocode, control flow, internal class layouts, copied tables or shaders from the exe.
3. **Nothing shipped from the original.** No code, shaders or data. The engine needs the user's install.
4. **Paper trail.** Record each spec's sources (public doc, observation, or analysis by a named session) and keep a log of who has seen what.
5. **Ownership check (optional).** The presence of Fallout4.exe or a Steam ownership check is a courtesy, not a legal safeguard.

## Licensing

*The project is a not-for-profit community project and will be distributed. This section is design guidance, not legal advice.*

- **Unreal Engine EULA:**
  - Packaged builds may be shared freely for non-commercial use.
  - The engine's source code, and any modified engine source, may only be shared with other Unreal licensees (for example via a GitHub fork linked to Epic's organisation).
  - Contributors therefore need their own (free) Epic account to work on engine changes.
- **GPL is acceptable, but must not be linked into the Unreal executable.**
  - The GPL requires that the whole linked program can be released under the GPL, and Unreal's code can't be.
  - Epic's EULA also forbids combining Unreal with licences that would require that.
  - So GPL code (such as an existing HKX decoder) lives in **separate programs** that the engine runs as a separate process, exchanging data through files or pipes. A separate program doesn't count as part of the Unreal binary.
- **Decided (ADR 0002):** all project code linked into the Unreal executable is **MIT**. Standalone tools that reuse GPL code (none so far; HKX is decoded by our own MIT code) are **GPL-3.0** and carry their own LICENSE file.
- **Bethesda data is never distributed.** Users supply their own installation.
- **Clean-room discipline matters more for a public project:**
  - keep the paper trail described in "Clean-Room Rules"
  - any contributor who has seen decompiled Fallout4.exe code may write specs, but must not write engine code

## Engine Choice

**Decided: Unreal Engine 5 for both the engine and networking** (ADR 0001, `docs/adr/0001-unreal-engine-5.md`).

### Why Unreal

| Need | How Unreal meets it |
|---|---|
| Very high performance | Native C++; full engine source, so any bottleneck can be fixed |
| Huge object counts in FO4 cells | Instanced static meshes and the Mass entity system (not one Actor per reference) |
| Listen-server multiplayer | Built-in listen-server support; Iris replication system for scale |
| DLSS, including DLSS 5 | Official NVIDIA plugin (Streamline-based) |
| Native mod plugin API | C++ plugin DLLs load at runtime |
| AI-assisted development | Community MCP servers for the editor |

### Alternatives considered

| Alternative | Why not chosen |
|---|---|
| Unity 6 | No engine source; its fastest path (DOTS + IL2CPP) clashes with loading mod code at runtime; DLSS 5 support unconfirmed |
| Godot 4 | Easiest runtime loading, but weakest for large open worlds and heavy networking |
| Custom renderer | Most control, far more work |
| Source 2 | Not licensable to third parties |
| O3DE, Flax | Smaller ecosystems; no official DLSS 5 |

### Consequences
- Bethesda materials (a small fixed set of shader types with flags and parameters) map to a handful of **master materials**. Each NIF/BGSM becomes a runtime mesh plus a material instance. No runtime shader compilation.
- DDS textures (BC-compressed) are uploaded directly as runtime textures.
- Features that depend on cook-time processing don't apply to raw-loaded data (see "Rendering approach").
- Package size stays modest (engine only, roughly 100–200 MB after disabling unused plugins), because almost no content is cooked.
- Fallout4.exe drop-in: MO2 launches the packaged Unreal executable. If an exact filename is needed, a small launcher named for the original exe starts it.
- **Pinned version: Unreal Engine 5.8.4.** Check runtime Nanite/distance-field support in its release notes before any engine modification. Upgrades are deliberate, recorded as new ADRs.

## User Stories

### Install and launch
1. As a player, I want to drop the engine exe into my Fallout 4 folder, so that I don't have to reinstall or convert the game.
2. As a player, I want the engine to launch from Mod Organizer 2 like Fallout4.exe, so that my existing modlist workflow keeps working.
3. As a player, I want the engine to read my Data folder through MO2's virtual file system, so that I don't need to deploy mods to disk.
4. As a player, I want the engine to refuse to start without the original game data, so that it can't be used as a substitute for owning the game.
5. As a player, I want a clear error that names the missing or corrupt file, so that I can fix my install quickly.
6. As a player, I want the engine to read my existing Fallout4.ini/Fallout4Prefs.ini settings where they make sense, so that my preferences carry over.

### Data loading
7. As a player, I want my full load order (ESM/ESP/ESL, light plugins) resolved with the same override rules as the original, so that mods behave as their authors intended.
8. As a player, I want BA2 archives (general and texture) loaded with loose files overriding archives, so that loose-file mods work.
9. As a player, I want NIF meshes, DDS textures and BGSM/BGEM materials loaded at runtime, so that mesh and texture mods work without conversion.
10. As a player, I want a load-order report on startup (counts, errors, unsupported records), so that I can see what the engine understood.
11. As a player with a large load order, I want loading of hundreds of plugins and archives to finish in reasonable time, so that startup isn't a chore.
12. As a player, I want the decompressed archive data and nearby cells cached in system RAM, so that streaming rarely touches my slow or unreliable disk.

### World and rendering
13. As a player, I want interior cells to render with their lighting, so that I can explore indoors.
14. As a player, I want exterior worldspaces streamed seamlessly as I move, so that the Commonwealth feels continuous.
15. As a player, I want LOD for distant terrain and objects, so that the horizon looks right.
16. As a player, I want weather, time of day and image spaces applied, so that the world's mood matches the original.
17. As a player, I want precombined/previs data used or replaced by an equivalent, so that dense areas like Boston perform well.
18. As a player with 8 GB VRAM, I want texture streaming with a hard VRAM budget, so that I get slightly blurrier distant textures rather than stutters or crashes.
19. As a player, I want a debug overlay with frame time, VRAM use and streaming stats, so that I can tune settings.
20. As a player on an ultrawide 3440x1440 screen, I want correct ultrawide FOV and UI layout, so that nothing is stretched or cropped.

### Upscaling and post-processing
21. As a player, I want DLSS Super Resolution built in, so that I can render at a lower internal resolution and upscale.
22. As a player, I want DLSS Multi Frame Generation and Reflex built in, so that motion is smoother with low latency.
23. As a player, I want DLSS 5 neural rendering available as an optional toggle with intensity presets once the official SDK is available, so that I can use it when performance allows.
24. As a player without an NVIDIA GPU, I want an FSR fallback, so that upscaling still works.
25. As a player, I want the engine to feed DLSS clean depth, motion vectors, normals, material data and jitter from its own G-buffer, so that image quality beats injected solutions.
26. As a player, I want native post-processing passes (colour grading, tone mapping, sharpening, AO, bloom and similar) configurable in-game, so that I no longer need ReShade or ENB.
27. As a player, I want post-processing applied before the UI is drawn, so that menus and HUD stay crisp.
28. As a player, I want post-processing presets saved as data files I can share, so that friends can use my look.

### Gameplay simulation
29. As a player, I want movement, collision and physics, so that I can walk the world and interact with objects.
30. As a player, I want characters and creatures animated, so that the world is alive.
31. As a player, I want compiled Papyrus scripts (PEX) executed by the engine's own virtual machine, so that quests and mods that use scripts work.
32. As a mod user, I want the F4SE Papyrus extension functions re-implemented natively, so that script mods depending on F4SE functions work.
33. As a player, I want quests, dialogue, scenes, AI packages and factions working, so that I can play the game's content.
34. As a player, I want real-time combat without VATS, so that combat stays consistent in multiplayer.
35. As a player, I want VATS-dependent perks to stay in the data but have no effect, and be marked "No effect (VATS disabled)" in the perk chart, so that mods referencing them don't break and I don't waste points.
36. As a player, I want critical hits removed along with VATS, with crit-related perks and effects (e.g. Better Criticals, Critical Banker, Four Leaf Clover, crit-meter legendary effects) kept in the data but having no effect and marked in the UI, so that combat is simple and mods referencing them don't break.
37. As a player, I want settlements (building, workshops, supply lines), so that I can build with friends.
38. As a player, I want inventory, crafting, Pip-Boy and the map, so that core RPG systems work.

### Multiplayer: hosting and joining
39. As a host, I want to host a game from my own client (listen server), so that I don't need a separate server machine.
40. As a host, I want single-player to be the same listen server with networking closed, so that there is one code path.
41. As a friend, I want to join a host's world over the internet without port forwarding (relay via Steam or Epic Online Services), so that connecting is easy.
42. As a friend, I want to see exactly which required mods or versions I'm missing when I can't join, so that I can fix it.
43. As a host, I want the session to end cleanly when I quit, with everyone's character saved, so that nobody loses progress.

### Multiplayer: shared world and quests
44. As a host, I want one authoritative world and quest state on my machine, so that everyone experiences the same story.
45. As a player, I want to roam freely in a different area from my friends, so that we can each do our own thing.
46. As a host, I want every area a player is in fully simulated at once, so that nobody's area is frozen.
47. As a player, I want quest events credited to the player who triggered them, so that scripts know who "the player" is.
48. As a player, I want timer-driven or untriggered quest events to fall back to the player who started the quest (or the host), so that every event has an owner.
49. As a player, I want mutually exclusive quest choices decided first come, first served, with everyone notified, so that conflicts resolve predictably.
50. As a player, I want cutscenes and dialogue menus only on my screen when I trigger them, so that friends aren't interrupted.
51. As a nearby player, I want to see NPCs in someone else's scene move and talk normally, so that the world looks consistent.
52. As a player, I want settlement building to work with several builders at once, with server-side locks, so that we don't corrupt each other's work.
53. As a player, I want looting to be first come, first served from shared bodies and containers, so that the world has one consistent state.
54. As a player, I want to share loot by dropping items or using containers, so that we can trade without a special system.

### Multiplayer: time and sleep
55. As a player, I want solo sleep to give faster healing without skipping world time, so that I don't disrupt friends.
56. As a host, I want to set the sleep duration in the sleep menu, with the time skip happening only once every player is in a bed, so that time skips are agreed.
57. As a player, I want time-driven systems (respawns, settlement production, vendor restocks, NPC schedules) to catch up after a skip, so that the world advances consistently even in unoccupied areas.

### Multiplayer: characters and saves
58. As a player, I want my character saved locally, so that I can take it between my own world and friends' worlds.
59. As a host, I want the world saved on my machine, so that the shared world persists between sessions.
60. As a joining player behind the world's progress, I want required quest items, keys, passwords and map markers granted on join, so that I can follow the current quests.
61. As a joining player ahead of the world's progress, I want quest items that conflict with this world held back and restored when I return home, so that I can't break a friend's quests.
62. As a player, I want my quest progress stored per world, so that returning to my own world restores my own story exactly.
63. As a player, I want quest rewards granted once per character, so that repeating a quest in another world advances that world without farming.
64. As a player, I want companion affinity stored on my character while companions belong to the world, so that relationships persist without duplicating NPCs.

### Multiplayer: difficulty
65. As a host, I want a global difficulty preset (Very Easy to Very Hard), so that I can set the overall challenge.
66. As a host, I want a Survival toggle with sub-options (hunger/thirst, no fast travel, bed-only saves), so that I can choose a hardcore style.
67. As a group, I want enemy difficulty to scale with the number of players near an encounter, not the total in the session, so that a solo player elsewhere isn't punished.
68. As a group, I want enemy health to scale more than damage, so that bigger groups get longer fights, not instant deaths.
69. As a player joining mid-fight, I want enemies to keep their health percentage when scaling changes, so that fights don't reset.
70. As a group, I want enemy levels based on the average level of players in the area, locked on first visit, so that mixed-level groups get fair fights.
71. As a group, I want full XP for every player within range of a kill, so that we don't compete for last hits.
72. As a host, I want sliders for every scaling value (health, damage, extra spawns, legendary chance, nearby range, level offset, XP and loot multipliers, caps), so that I can tune the experience.
73. As a host, I want slider sets saved as shareable preset files, so that groups can share "Classic", "Borderlands-style" or "Brutal" setups.

### Mods
74. As a mod user, I want mods classified into three tiers (client visual, server rules, shared content), so that only the mods that matter must match between players.
75. As a player, I want my client-only visual mods (textures, meshes, lighting looks, UI skins, sounds) to work even if friends don't have them, so that everyone can use their own look.
76. As a host, I want server-rule mods (game settings, leveled lists, NPC stats, balance) installed only on my machine, so that friends don't need them.
77. As a group, I want shared-content mods (new weapons, armour, NPCs, cells, quests) required on all machines and checked by hash on join, so that everyone sees the same world.
78. As a mod user, I want the engine to auto-classify mods by scanning their records and assets, so that most mods need no manual setup.
79. As a mod author or user, I want a small manifest to override a mod's tier, with a warning if the declared tier doesn't match its contents, so that mixed mods are handled correctly.
80. As a player, I want forms identified on the network by plugin filename plus local ID, not load-order index, so that different client-only plugins don't break form references.
81. As a host, I want server-rule mods restricted to referencing base-game or shared-content forms, so that clients never receive forms they can't display.
82. As a player, I want the server's collision to be authoritative, so that a client-only mesh replacer can't let anyone walk through walls.
83. As a plugin developer, I want a native plugin API for the new engine, so that feature plugins (animation frameworks, MCM-style menus) can be ported.
84. As a player, I want engine-fix plugins (Buffout 4, High FPS Physics Fix and similar) to be unnecessary, so that my modlist gets simpler.

### Animation
109. As a player, I want FO4's own animations (HKX) loaded and played, so that characters move as in the original.
110. As a player, I want locomotion that blends smoothly (motion matching, inertial blending, foot IK), so that movement looks lifelike.
111. As a mod user, I want OAR-style conditional animation replacement: folders of animations with conditions and priorities, so that I can swap animations per weapon, actor, state or situation without editing records.
112. As a mod author, I want replacement conditions declared in a simple data file, so that animation mods need no scripting.
113. As a player, I want OStim/OSA-style synchronised multi-actor scenes, with stages, transitions, navigation and actor alignment, so that paired animations look connected and smooth.
114. As a mod user, I want existing FO4 AAF and NAF animation packs (their XML/JSON definitions plus HKX files) to load in the scene system, so that my current packs keep working.
115. As a player, I want actors in a scene aligned automatically (shared root, per-actor offsets, height scaling, IK contact), so that animations line up for different body sizes.
116. As a group, I want scene progress synchronised across players from the host, so that everyone sees the same stage at the same time.
117. As a player, I want animation replacers to be purely visual, with gameplay timing (attack windows, hit frames) taken from game data, so that client-only animation mods can't change combat.

### Save compatibility and mod lifecycle
85. As a player, I want saves from older engine versions to load in newer versions, so that engine updates never cost me progress.
86. As a player, I want the engine to keep the original save untouched and write a new save after any migration, so that I can always go back.
87. As a player, I want a pre-load report listing mods added, updated, removed or renamed since the save was made, with what will happen to each, so that nothing changes silently.
88. As a player, I want to cancel loading from that report, so that I can fix my load order first.
89. As a player, I want reordering mods to keep every saved reference valid, while the new order still decides which mod's override wins, so that I can fix conflicts without breaking my save.
90. As a player, I want an updated mod's new base values to apply to my save automatically, so that balance fixes and bug fixes take effect without starting over.
91. As a player, I want my own changes to a world object (moved, looted, killed, renamed) kept across a mod update, so that my world stays as I left it.
92. As a player, I want forms that a mod update deleted to be handled like a removed mod (held back, not crashing), so that partial removals are safe.
93. As a player, I want removing or disabling a mod to hold back its data in the save rather than delete it, so that re-enabling the mod restores everything.
94. As a player, I want objects placed by a removed mod taken out of the world cleanly, so that there are no invisible or broken objects.
95. As a player, I want items from a removed mod held back in my inventory and returned if the mod comes back, so that I don't lose gear permanently.
96. As a player, I want perks, spells and effects from a removed mod stripped and my stats recalculated, so that removal never leaves permanent stat corruption.
97. As a player, I want quests from a removed mod stopped cleanly, and quests that depended on it notified, so that nothing waits forever.
98. As a player, I want settlement objects from a removed mod removed, with their build components refunded, so that settlements stay usable.
99. As a player, I want scripts from an updated mod to keep their saved variables where names still match, so that mod state survives updates.
100. As a player, I want scripts that were mid-run in a changed script file stopped safely and given a chance to restart, so that a script update never corrupts a save.
101. As a mod author, I want to declare a data version and provide update and uninstall hooks, so that my mod can migrate its own state.
102. As a mod author, I want an event fired when my mod is updated, so that my scripts can reinitialise.
103. As a player, I want to map a renamed plugin file to its old name, so that renaming a mod doesn't count as removing it.
104. As a joining player, I want items from Tier 3 mods the server doesn't have held back while I'm in that world, so that my character works anywhere.
105. As a host, I want to be told which players' characters carry held-back items, so that I know why someone's gear is missing.
106. As a player, I want a Missing Mods panel listing each missing mod with what is held back (objects, items, perks, quests, settlement pieces, script data), so that I can decide whether to reinstall it.
107. As a player, I want to permanently discard a missing mod's held-back data from the panel, after a confirmation, so that I can finish removing a mod I won't use again.
108. As a player, I want the Missing Mods panel to show a mod's held-back items in my inventory as greyed-out entries, so that I know they're kept, not lost.

### Front end: menus, character creation, loading
109. As a player, I want a main menu with Continue, New Game, Load, Multiplayer, Settings and Quit, so that I start the game the way I expect instead of on a test cell.
110. As a player, I want Continue to load my most recent save, so that getting back into the game is one click.
111. As a player, I want New Game to start the game's own opening (or a mod's alternate start, if my load order replaces it), so that the engine plays my modlist's intended beginning.
112. As a player, I want character creation (sex, preset, face sliders and morphs, head parts, hair, colours, body shape) built from my load order's races, presets and head parts, so that face and body mods show up as options.
113. As a player, I want to reopen character creation later (as the game's mirror and surgeon do), so that I can change my look.
114. As a player, I want a Multiplayer screen to host (with a name, password and player limit), join by address, or join a friend from a list, so that starting a session is easy.
115. As a joining player, I want to pick or create a character before entering a host's world, so that I arrive as the character I want.
116. As a player, I want Settings for display, graphics (upscaler, frame generation, ReShade-style effects), audio, controls (rebinding) and gameplay (difficulty, HUD), applied without restarting where possible, so that I can tune the game in place.
117. As a player, I want a pause menu with the same Settings, Save, Load and Quit to main menu, so that I can change things mid-game.
118. As a player, I want a loading screen with progress and what is loading, instead of a black screen, whenever the game data, a new game or save, or a cell or exterior area loads, so that I know it hasn't hung.
119. As a player, I want loading screens to show my load order's loading screen art and tips (the game's LSCR records) when available, so that loading screen mods work.

### Multiplayer: everyone sees the same world
120. As a player, I want every change to how another player or an NPC looks (worn clothes and armour, weapon and its mods, colour and skin mods, face, hair, body shape, overlays, scale, effects such as burning or stealth shimmer, power armour, face expressions, what they hold) to show on my screen as it shows on theirs, so that we see the same characters.
121. As a player, I want changes made by scripts and mods to look the same on every screen as changes made by the game, so that modded content works in multiplayer.
122. As a player, I want weather, time of day, rain and snow, lightning and thunder, and fades or screen effects the story applies to the whole world to be the same for everyone in an area, so that we share one world.
123. As a player, I want the world's visible state (objects shown, hidden, placed, moved, animated, broken, burning, lit or switched, doors and locks, settlement builds, radios playing) to match the host's, so that what I see is what is there.
124. As a player joining late, I want to see the world as it is now, not only the changes made after I joined, so that a fire, a broken object or a playing radio is still there for me.

## Implementation Decisions

### Architecture
- **Simulation and presentation are separate modules even in one process.** The server simulation talks to clients only through a message interface. The host's local client uses an in-memory transport; remote clients use the network transport. Single-player is the listen server with networking closed.
- **Listen server, not dedicated.** The host plays and hosts. A dedicated build remains possible later because of the separation above, but is not a goal.
- **Server-authoritative, trusting clients.** Clients send inputs and requests; the server decides on conflicts (loot, quest stages, settlement edits). No anti-cheat. Friends-only play makes cheating a non-concern.

### Modules (implemented as Unreal C++ modules/plugins)
- **VFS / Archive:** BA2 (general and DX10 texture) reading, loose-file override, MO2 usvfs-compatible plain file access, RAM cache.
- **Plugin / Record loader:** ESM/ESP/ESL parsing, load-order resolution, override merging, light-plugin form ID space. Definitions follow public xEdit record definitions.
- **Asset loaders:** NIF (per public nif.xml), DDS, BGSM/BGEM materials, sound formats.
- **Form identity:** an internal form handle mapped to and from a network form ID of (plugin filename, local ID).
- **World streaming:** FO4 cell/grid management (own system, not World Partition, because the data isn't cooked), FO4 LODs and precombines, multiple simultaneous active areas (one per player location). Static references are drawn as instanced static meshes; dynamic objects and NPCs are Actors or Mass entities.
- **Renderer:** Unreal's deferred renderer with master materials for the Bethesda shader types; VRAM budget manager with texture streaming; post-processing implemented as Unreal post-process materials and custom render passes, executed before UI.
- **Upscaler layer:** NVIDIA's official Unreal DLSS plugin (Super Resolution, Multi Frame Generation, Reflex, Ray Reconstruction, and DLSS 5 when the official SDK is accessible) plus AMD's FSR plugin as fallback, behind one settings abstraction.
- **Physics:** Unreal's Chaos physics with collision built from NIF collision data at load; the host's (server's) collision is authoritative.
- **Animation:** see "Animation system" below. HKX decoding is the highest-risk area.
- **Papyrus VM:** executes PEX bytecode; multiplayer semantics built in from the first version. `GetPlayer` resolves to the event's triggering player, falling back to the quest starter, then the host. Includes native implementations of the F4SE Papyrus functions.
- **Game systems:** quests, dialogue, scenes, AI packages, factions, combat (no VATS, no critical hits), perks (VATS and critical-hit perks kept in data but with no effect), crafting, settlements, inventory.
- **Networking (Unreal), split in two:**
  - **Players and combat:** Unreal's actor replication with the Iris replication system, and its built-in movement prediction and server-side checks.
  - **Bulk world state** (quest stages, containers, references changed in the world, settlement edits): a custom compact protocol over Unreal's net layer, so tens of thousands of world references never become replicated Actors. Interest management by area for both.
  - Relay and NAT traversal through Unreal's online subsystems (Steam or Epic Online Services).
- **Session & sync:** join handshake (Tier 3 hash comparison), quest-log sync (grant required items, hold back conflicting quest items), per-world quest progress on the character.
- **Time system:** world clock; "catch up N hours" step implemented by every time-dependent system; time skip only when every player is in a bed, with the duration set by the host in the sleep menu (other players see the chosen duration and a "waiting for N players" status).
- **Difficulty:** difficulty = global preset × player-count scaling (per encounter area) × level scaling (area-average level, locked on first visit). All values come from a data file exposed as host sliders and presets.
- **Mod manager:** tier classification (auto-scan plus manifest override), tier rules enforcement, native plugin API.

### Rendering approach (raw data, no pre-caching)
- **Lumen with hardware ray tracing.**
  - Software Lumen needs mesh distance fields, which are generated only when content is cooked. Raw-loaded meshes don't have them.
  - Hardware Lumen uses ray-tracing structures built at runtime and works with them.
  - On the reference laptop, this relies on DLSS upscaling and Ray Reconstruction to be playable, and its ray-tracing structures count against the VRAM budget.
- **No Nanite for raw data.** Nanite data is built by an editor-only builder that isn't in packaged games. FO4's own LOD meshes and precombines cover most of what Nanite would give for 2015-era, low-poly assets.
- **Shadows:** Virtual Shadow Maps (they work on non-Nanite meshes, less efficiently), with cascaded shadow maps as the performance setting.
- **Fallback lighting setting:** Lumen off, FO4-style lighting with screen-space AO. Lumen's dynamic global illumination changes the look compared with FO4, so lighting and weather mods may look different from what their authors intended.
- **Lazy local cache (approved; engine modification, after the core works).** Bring the Nanite and distance-field builders into the runtime (engine modification). Build data in the background for meshes as they're encountered, store it in a local cache that is never distributed, and swap cached versions in when ready. A mod update invalidates only that mod's entries. Play never waits on it.

### Animation system

The design takes its ideas from OAR (Open Animation Replacer) and OStim/OSA (Skyrim), and adds compatibility with FO4's AAF and NAF packs. It uses only public format and behaviour documentation for those frameworks; none of their code.

**1. HKX decoding**
- Decode FO4 HKX skeletons and animations (Havok 2014 packfiles, spline-compressed tracks) into Unreal animation data.
- **Decided (ADR 0002 update, 2026-11-15):** an MIT decoder of our own inside the engine (CEData), written from public format descriptions; no GPL converter process and no glTF cache. Animations are decoded on first use (a few milliseconds each) and kept in a RAM cache like other assets.
- Status: every spline-compressed clip in the game's animation archive decodes (13,514). Lossless-compressed clips (856, mostly first-person and additive) are still to do.

**2. Skeletons**
- FO4 has a small fixed set of race skeletons (human, super mutant, deathclaw, dog and others).
- Skeletons are built in the one-time setup step (above) from the user's skeleton files and kept in the local cache.
- Unreal's IK Retargeter shares animations between compatible skeletons.

**3. Smooth locomotion**
- Motion Matching (Unreal's Pose Search) selects locomotion poses from the animation set.
- Inertialization blending between animations.
- Foot and hand IK, and Control Rig for adjustments.
- This is what gives lifelike, smooth movement even from FO4's original clips.

**4. Conditional replacement (OAR-style)**
- Animation mods supply folders of replacement animations plus a data file of conditions (actor, race, weapon type, equipped items, state, faction, keyword, random chance and so on) and a priority.
- At runtime the highest-priority replacement whose conditions match is used. Built on Unreal's Chooser tables.
- **Tier 1 (client visual):** replacements are cosmetic. Gameplay timing (attack windows, hit frames, reload times) comes from game records on the server, never from animation files, so per-player animation mods can't affect combat.

**5. Scene framework (OStim/OSA-style)**
- A scene is a graph of stages: each stage holds the animations for each actor role, its transitions, its duration or loop rules, and its camera hints.
- Players move through stages via a navigation UI, or scenes progress automatically.
- **Alignment:**
  - shared scene root (ground point or furniture)
  - per-role offsets
  - height and scale compensation
  - full-body IK for contact points
- **Importers** for FO4 AAF (XML) and NAF (JSON) pack definitions, so existing packs load as scenes.
- **Multiplayer:** the host owns scene state (stage plus start time on the shared clock) and clients play in sync.
- **Tiers:** scene packs that involve other players' or shared NPCs are **Tier 3**, so every viewer can see them. Purely personal idle and gesture packs may be Tier 1.

### Default scaling values (starting points, all slider-adjustable)

| Players nearby | Enemy health | Enemy damage | Extra spawns | Legendary chance |
|---|---|---|---|---|
| 1 | ×1.0 | ×1.0 | base | base |
| 2 | ×1.6 | ×1.1 | +1 | +5% |
| 3 | ×2.2 | ×1.2 | +2 | +10% |
| 4 | ×2.8 | ×1.3 | +3 | +15% |

### Mod tiers

| Tier | Contents | Required on | Join check |
|---|---|---|---|
| 1: Client visual | Textures, mesh replacers, visual-only records (image spaces, lighting templates, weather visuals), UI, sounds | Only the player who wants it | None |
| 2: Server rules | Game settings, leveled lists, NPC stats, scripts and balance changes that add no new forms; difficulty data files | Host only | None |
| 3: Shared content | Any new form: weapons, armour, NPCs, cells, worldspace edits, navmesh, quests | All players, same version | Strict filename + hash |

### Save model
- **World save** is kept on the host: quests, factions, cells, containers, settlements and NPC states.
- **Character save** is kept locally per player: stats, perks, inventory and level, plus per-world quest progress keyed by world ID, items on hold for each world, companion affinities, and a record of rewards already earned.

### Save compatibility and mod lifecycle

**Principles**
- **Store changes, not copies.** Saves record only what differs from the loaded data (changed fields, moved or killed references, inventory changes), never whole records. Updated mod base values then apply automatically, and saved changes are reapplied only where they still make sense.
- **Store sources, recompute everything derived.** Stats, carry weight, resistances and so on are recomputed at load from base values plus active perks and effects. Only the sources are saved. Removing a mod can never leave stats permanently corrupted.
- **Derived world data is rebuilt, not saved.** Leveled lists, the combined result of overrides from several mods, navmesh merges and similar are rebuilt from the current load order at every load.
- **Nothing is silently deleted.** Data whose mod is missing goes into a held-back section of the save, grouped by plugin. It is restored if the mod returns.
- **The original save is never overwritten by a migration.** Loading after any change writes a new save; the old one stays.

**Save format**
- Versioned, self-describing format: tagged sections per system, each with its own version number.
- Engine updates ship a chain of migration steps, so any older version can be stepped up to the current one.
- Unknown sections (for example from a newer engine or a plugin that's absent) are kept unchanged on resave.
- Every save contains a **mod manifest**: plugin filename, mod data version, content hash and tier for each plugin.
- All form references use the network form identity (plugin filename + local ID), so load order changes never invalidate saved references.
- **Load order is still essential.** It decides which mod's version of a record wins when several mods override it, and lets patches and add-ons build on the mods before them. Reordering changes which override wins, and the save's own changes are reapplied on top of whatever wins. It only stops mattering for *identity*.

**On load: compare the save's manifest with the current load order**

| Change | Handling |
|---|---|
| Unchanged | Load normally |
| Load order moved | References stay valid (filename-based IDs); override winners recalculated from the new order; report lists records whose winning mod changed |
| Updated (hash differs) | Load; reapply saved changes where the form still exists with the same type; forms that were deleted or changed type are held back; run the mod's update hook; fire the mod-updated script event |
| Removed or disabled | Hold back all its data (below) |
| Renamed | Treated as removed plus added unless the user maps old name to new name |
| Forms renumbered by the mod author | Always treated as removed plus added; no matching by editor ID (old forms held back) |
| Added | Load normally; new mod initialises |

A pre-load report shows this table for the save before anything happens, with Continue and Cancel. An automatic backup is made before any migration.

**Removing a mod (holding back)**
- **Placed objects and NPCs** from the mod are taken out of the world.
- **Inventory items** are held on the character (same mechanism as held-back quest items in multiplayer).
- **Perks, spells and active effects** are stripped; stats are recomputed.
- **Quests** from the mod are stopped; quests from other mods that reference it get a "dependency missing" event.
- **Settlement objects** are removed and their build components refunded to the workshop.
- **Script instances and variables** are held back.
- **References to its forms elsewhere** (in containers, leveled lists, script variables) become empty, never dangling, and are restored if the mod returns.

**Missing Mods panel** (main menu and pause menu)
- Lists each missing mod with counts and details of its held-back data: world objects, inventory items, perks and effects, quests, settlement pieces, script data.
- Held-back inventory items also appear greyed out in the inventory.
- Per mod, the player can:
  - keep the data (the default)
  - discard it permanently, after a confirmation (writes a new save; the previous save is kept)
- In multiplayer, the host's panel also shows which players carry held-back items.

**Script (Papyrus) state across updates**
- Script variables are saved by name. On a changed script, matching names are kept, removed ones held back, new ones get default values.
- Script calls that were mid-run in a script file whose hash changed are stopped safely at load, then a recovery event lets the script restart its work.
- The engine prefers saving at points where few scripts are mid-run, to reduce this case.

**Mod manifest additions:** an optional data version, update hook and uninstall hook, alongside the tier declaration.

**Tier behaviour**
- Tier 1 mods have no save data, so adding or removing them is always clean.
- Tier 2 rules are recomputed at load, and leave nothing behind apart from what they already spawned, which follows normal world rules.
- Tier 3 mods use the full hold-back process.

In multiplayer, held-back items from Tier 3 mods the server lacks use the same mechanism and are restored when the player returns to a world that has them.

### Multiplayer state sync
- **Rule: every machine draws from the same state.** Anything a player can see or hear in another player's area is either replicated from the host, or derived on every machine from replicated inputs alone (the shared server clock, replicated forms and seeds). Nothing visible may depend on the host's local script state, its own physics, or a per-machine random number.
- **Scripts run on the host only.** Script natives that change something visible must write the result to replicated state on the host (for example the character's appearance, worn items and item mods, playing shaders, face expression, bone adjustments, the world's enables, animations and image-space modifiers). Clients never read the script subsystem for something they draw; on a client it holds only copies the host sends.
- **State, not events, for lasting changes.** Something that stays changed (destruction stage, fire, placed-radio on/off, a looping sound, script-applied screen effects, activation blocks) is replicated as state, so late joiners get it. One-off events (a shot, an impact, a voice line) may be multicast.
- **Script race and graph variables.** `SetRace` becomes the character's replicated look's race (none: its own again), so every machine builds that body, skeleton and behaviour graph; it is kept in the script state of saves and re-applied after a load. `SetAnimationVariable*` on a character goes into a replicated list applied to its graph on every machine (before script graph events, and again for a graph rebuilt or a late joiner); on an object it goes into the host's object graph, whose animations already replicate. `GetAnimationVariable*` reads the graph's live value.
- **Per-player script identity.** Each player has their own script reference. A script acting on "the player" (`Game.GetPlayer()`, which resolves to the triggering player) changes only that player's look: their face expression, bone adjustments, heels, weapon edits and item mods.
- **A friend's menus show their own state.** The HUD and Pip-Boy read the friend's replicated character and controller (health, AP, inventory, S.P.E.C.I.A.L., quest journal, map pins). What only the host's scripts know is sent to them: scripts' activate texts (in the reference state), the values of the Pip-Boy's extra tabs (their actor values and the globals, `ClientPipTabValues`, when they change), and for what they look at their perks' activate choices and whether a container is empty (`ServerAskRollover`, asked on a new target and every 2 s). A friend's perk choice runs as them.
- **Per-player effects stay per player.** Screen effects tied to one player's view (scopes, their own injury or chem effects, their own menus and scenes) show only on that player's screen. World-wide effects (quest fades, weather image spaces) show for everyone in the area.
- **Physics.** Loose objects pushed by the host's simulation replicate their resting positions; clients don't simulate them on their own. A broken prop's pieces are cut the same way everywhere (a replicated seed) and fall on each machine; once the host's have all stopped (or after `ce.Destructo.SettleSeconds`) it sends where each came to rest, and everyone's lie there, at once for a late joiner. A limp body (dead, or knocked down) lies where the host's ragdoll lies: the host sends its ragdoll's body places ten times a second while it moves, and once when it comes to rest; clients steer their own ragdoll onto them (joints and the ground still hold), and a body built limp later (a late joiner, a corpse coming into view) starts in the host's pose.
- **Each player's own perks and level to scripts.** A player reference (PlayerRef for the player a script acts for, a friend's own reference) asks that player's character: HasPerk, AddPerk/RemovePerk, GetLevel and perk conditions, and the activate choices their perks offer (asked from the host on rollover, run on the host for them).
- **Script looks on objects.** A script's move, scale, material swap or effect shader on a placed object replicates as the object's look. Plain meshes are drawn by stand-ins; animated models and loose clutter take it on their own parts (an animated model's frame moves and its parts are posed there; its physics parts (chains, flaps) start again from rest at the new place, joined up there; a loose body is put at a new place only when scripts give it one, so a new size or swap leaves it where physics has it, and clients follow the host's body as usual). Script-placed objects follow scripts' moves and scale through their replicated settlement item; their swaps and shaders aren't drawn yet.
- **Motion as a timed glide.** A script move that takes time (`TranslateTo`, the spline translations) replicates as start, end and start time on the server clock; every machine draws the object at the same point along it, and late joiners see it part way.
- **Accumulated effects** (snow, sand and wet cover, and the wind the snow lies in) build on the host from the shared weather and replicate as state; clients ease to the host's amounts (late joiners within seconds) and drifts follow from them. The cover is kept while indoors.
- **Separate areas.** Each player explores on their own; nobody is pulled along by another's load door. The host simulates every area a player is in (story 46), so quests progress and complete in a friend's area with the host elsewhere, and the one quest state stays on the host. A client loads only its own area and receives that area's state when it enters it; leaving an area nobody else is in unloads it on the host (remembered NPCs and world changes are kept as state, as for single-player cell changes).
  - Outdoors, the host streams the ground round every player in the worldspace (`ce.Exterior.FriendRadius`, round the others), not only round itself.
  - Interiors and other worldspaces held at once are laid out on the host in slots 100 km apart along Unreal X (`CEWorld::AreaOrigin`); slot 0, at the origin, is the only one single player uses. A client builds its area in the slot the host gave it, so replicated positions need no translation. Game-space positions are always relative to the area's slot.
  - Only the area the host's own view is in lights, sounds and renders on the host; the others simulate (collision, characters, scripts) unseen.
  - Load doors in multiplayer take only the player who went through (a script's door: the player its script acts for). A friend's door loads the destination in a free slot, or joins the host's or another friend's place if it is already held. The host's door keeps the place it leaves while friends are still in it, and joins a friend's place if it goes there. Console and script journeys (coc, new game, load) still take everyone and drop the other places.
  - The host tells each friend which place and slot they are in (`ClientEnterArea`); their machine builds it once their body has arrived in that slot. A place nobody is in any more is unloaded on the host.
  - Saves store positions relative to their slot, so a game saved with the host in slot 1 loads in slot 0.
  - Everything measured in a place is laid out at its slot's origin: cells, terrain, grass, drifts, navmeshes (NPC paths), script positions, and settlement builds. A settlement's built things and script-placed objects keep game-space placements; their drawing, lights, wires, sounds, furniture and containers add the origin of their place's slot (`UCEWorkshopSubsystem::ItemTransform`). Build-area checks take world positions (`FWorkshop::Contains`) or placements (`ContainsLocal`).
- **Tests.** The network test (`Scripts/NetTest.ps1`) covers appearance and world state from the client's side: a host change is seen by a connected client, and by a client that joins afterwards. The `roam` scenario checks a friend outdoors three cells from the host; `areas` sends a friend alone to another interior (`cocfriend`), has the host join them there (`cochost`), then sends the friend outside alone, checking the slots on both sides and the unload after they leave. `build` sends the friend outside alone (the host stays in the vault, slot 0), puts them by the nearest settlement's workbench and builds through their build request, checking the built thing stands where asked in their slot on both machines. A script's SetRace changes how the character fights as well as its body: its race's hit locations, fists, values, attacks and abilities (the old race's abilities dispelled; health kept). Script-placed and built things take scripts' looks too (material swap, effect shader overlay) and their model's own swap (MODS): drawn in batches of their own per mesh, swaps and overlay. A knocked-down character is state as well as an event (`bKnockedState`, set only if it really went limp): a body coming into view while down starts limp where the host's lies. `sync` also kills and flings the host every 12 s (they revive after 6 s) and checks the friend's copy of the body comes to rest within 1 cm of the host's; it also makes the friend a ghoul by script, sets a graph variable on the host, scales an animated model and a loose body, gives the friend Cannibal and has them take its Eat on a dead NPC the host placed (offered by the host's answer, run through ServerPerkActivate, gone once eaten), moves an animated model with physics parts (its parts must hang within 25 cm of their rest at the new place on the friend's machine; an unmoved one restarted on the host is the control), sets an activate text, and has the friend's rollover answered by the host, all checked on the friend's machine.

### Hardware target (reference machine)
Laptop RTX 5070 (8 GB VRAM), 64 GB system RAM, 3440x1440.
- VRAM is the main constraint and only for the host's own view; remote players' areas are simulated but not rendered.
- System RAM is ample for multi-area simulation and caching.
- CPU is the main limit when hosting several active areas.

## Testing Decisions

- **Good tests check external behaviour only:** what a player can observe, or what the server sends, never internal data structures.
- **Primary seam: a listen-server instance in test mode.** It runs with a null renderer (Unreal's `-nullrhi`: no window, no GPU), orchestrated as multiple processes with Unreal's Gauntlet test framework. The host's local player is driven by a script, and extra scripted clients connect over the real network protocol. Tests send player actions and check world state and per-client messages. This seam covers:
  - quest ownership and first-come-first-served choices
  - join handshake and quest-log sync
  - the mod-tier rules
  - difficulty scaling
  - sleep and time catch-up
  - loot conflicts
  - settlement locks
  - the host quitting
- **Save compatibility (through the primary seam):**
  - Play a scripted session, save, then change the load order: add, update, remove, rename and reorder mods.
  - Load again, and check the pre-load report and the resulting world and character state.
  - Re-enable removed mods and check everything is restored exactly.
- **Save corpus across engine versions:** keep a growing set of saves made by every released engine version. Each new version must load all of them, and save→load→save must give identical results.
- **Format seam:** load real data (the reference modlist load order, plus small hand-made test plugins and archives) and check the resulting records, meshes and textures against values known from public documentation or xEdit output.
- **Rendering seam (later):** screenshot comparison of fixed camera positions with tolerance, plus VRAM-budget checks.
- **Prior art:** none in this project yet. Unreal's Automation and Gauntlet frameworks are the test harness; OpenMW's tests are useful reference for format loading.

## Out of Scope

- Rebuilding, patching or redistributing Fallout4.exe or any Bethesda code or data.
- Writing engine code from decompiled or disassembled output.
- Binary compatibility with F4SE native plugins. They are ported to the native plugin API; the F4SE Papyrus functions are re-implemented.
- VATS.
- Dedicated servers and host migration (v1).
- Anti-cheat.
- Public matchmaking or server browsers. Play is friends-only.
- Using unofficial or leaked DLSS builds.
- Distributing converted Bethesda assets in any form.

## Further Notes

- **Suggested milestones:**
  1. Client/server split with local server, plus VFS and BA2/plugin loading of the full reference modlist.
  2. World rendering of interiors, then exteriors, with DLSS Super Resolution and a VRAM budget; two clients walking the same world.
  3. Native post-processing; DLSS Frame Generation; DLSS 5 when the SDK is accessible.
  4. Player controller and physics.
  5. Animation (highest risk).
  6. Papyrus VM with multiplayer semantics and F4SE functions.
  7. Game systems: quests, dialogue, AI, combat, settlements, saves, difficulty.
- **DLSS 5 status (Nov 2026):**
  - Officially released and integrated via Streamline or the UE5 plugin.
  - The public Streamline repo (2.14.16) did not yet include a DLSS 5 programming guide when last checked, so access may need NVIDIA's developer programme.
  - The DLSS 5 builds used by community ReShade/RenoDX mods are unofficial and must not be used.
- **Existing multiplayer efforts** (Tilted Online's Fallout Together, the abandoned F4MP) work as injected mods. This project avoids their core difficulty by being multiplayer by design.
- **Open decisions:**
  - project name (avoid "Fallout" and Bethesda trademarks in the public name)
  - runtime glTF import route in 5.8.4 (Interchange vs glTFRuntime)