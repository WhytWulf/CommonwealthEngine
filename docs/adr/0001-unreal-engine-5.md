# ADR 0001: Unreal Engine 5 for engine and networking

*Date: 2026-11-12 · Status: accepted*

## Context
The project is a clean-room, drop-in replacement for Fallout4.exe. It loads the user's own Bethesda data at runtime, must be very performant in rendering and networking, needs native DLSS (including DLSS 5) and listen-server multiplayer, and must support a native mod plugin API.

The options considered were Unreal 5, Unity 6, Godot 4, a custom renderer, Source 2, O3DE and Flax.

## Decision
Use **Unreal Engine 5** for both the engine and networking.

## Reasons
- Native C++ with full engine source, so performance bottlenecks can be fixed at any level.
- Mature listen-server networking, with the Iris replication system for scale.
- Official NVIDIA DLSS plugin, including DLSS 5.
- C++ plugin DLLs work as the native mod plugin API.
- Editor MCP servers are available for AI-assisted work.
- Bethesda's small fixed set of shader types maps to a few master materials, so runtime loading needs no runtime shader compilation.

## Consequences
- Raw-loaded data gets no Nanite and no software Lumen, because both depend on cook-time processing. The baseline is hardware Lumen, FO4's own LODs and precombines, and DLSS with Ray Reconstruction. A lazy local cache for Nanite and distance fields is a possible later engine modification.
- FO4 world streaming is built as its own system, not World Partition.
- Networking is split: Unreal replication (Iris) for players and combat, and a custom compact protocol over Unreal's net layer for bulk world state.
- Pinned to **Unreal Engine 5.8.4**; upgrades are deliberate and recorded as new ADRs.

## Rejected alternatives
- **Unity 6:** no engine source; its fastest path (DOTS + IL2CPP) clashes with runtime mod code loading; DLSS 5 support unconfirmed.
- **Godot 4:** weakest for large open worlds and heavy networking.
- **Custom renderer:** too much effort.
- **Source 2:** not licensable.
- **O3DE, Flax:** small ecosystems and no official DLSS 5.
