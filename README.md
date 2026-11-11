# CommonwealthEngine (working name)

A clean-room, not-for-profit community engine built on Unreal Engine 5.8.4 that loads your own legally owned Fallout 4 data at runtime. No Bethesda code or data is included or distributed.

- Design: [SPEC.md](SPEC.md)
- Decisions: [docs/adr](docs/adr)
- Licence: MIT for engine code (see [LICENSE](LICENSE)); separate tools may be GPL-3.0 (ADR 0002)

## Test data
Real-data tests read archives from `TestData/` (git-ignored). Copy a few `.ba2` files from your own Fallout 4 `Data` folder there. Never commit game data.
