# ADR 0002: Licensing — MIT for project code, GPL only in separate tools

*Date: 2026-11-12 · Status: accepted*

## Context
This is a not-for-profit community project that will be distributed. The engine is built on Unreal Engine 5.8.4, whose EULA is incompatible with copyleft code linked into the engine binary. Some useful existing tools, such as HKX decoders, are GPL.

## Decision
- **All project code linked into the Unreal executable** (plugins, modules, game code): **MIT License**.
- **Standalone tools that reuse GPL code** (e.g. the HKX converter): the licence of the code they reuse, normally **GPL-3.0**. They run as separate processes and are never linked into the engine.
- Each standalone tool carries its own LICENSE file. The repository root LICENSE (MIT) covers everything else.
- Contributions are accepted under the licence of the directory they land in. No contributor licence agreement.

## Reasons
- MIT is the simplest licence that is compatible with the Unreal EULA, so anyone can build on the spec with almost no conditions.
- Keeping GPL code in separate processes lets the project reuse existing community decoders without placing the engine under the GPL.

## Consequences
- GPL code must never be copied into engine modules. A reviewer checks this for new dependencies.
- Unreal engine source changes, if any, follow Epic's rules: they are shared only with other Unreal licensees, separately from the MIT project code.

## Update 2026-11-15: HKX animations decoded in the engine
The user chose an **MIT decoder of our own** for HKX skeletons and spline-compressed animations, written from public format descriptions and the files themselves, instead of a GPL converter built on HavokLib. It lives in CEData next to the Havok physics reader, so no separate converter process or glTF cache is needed for animations. No GPL or LGPL decoder source is read while writing it.
