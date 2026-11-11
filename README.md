# CommonwealthEngine (working name)

A clean-room, not-for-profit community engine built on Unreal Engine 5.8.4 that loads your own legally owned Fallout 4 data at runtime. No Bethesda code or data is included or distributed.

- Design: [SPEC.md](SPEC.md)
- Decisions: [docs/adr](docs/adr)
- Licence: MIT for engine code (see [LICENSE](LICENSE)); separate tools may be GPL-3.0 (ADR 0002)

## Building and testing
- Build: `powershell -ExecutionPolicy Bypass -File Scripts\Build.ps1`
- Tests: `powershell -ExecutionPolicy Bypass -File Scripts\RunTests.ps1`
- Network smoke test (listen server + remote client, both headless on localhost): `powershell -ExecutionPolicy Bypass -File Scripts\NetTest.ps1 -Scenario basic` (or `-Scenario reject`)

## Test data
Real-data tests use `TestData/` (git-ignored); they are skipped when it's empty. Never commit game data.
- Copy a few `.ba2` archives and plugins (`.esm/.esp/.esl`) from your own Fallout 4 `Data` folder into it.
- To test your full load order, copy `docs/testdata.ini.example` to `TestData/testdata.ini` and point it at your Mod Organizer 2 instance and profile.
