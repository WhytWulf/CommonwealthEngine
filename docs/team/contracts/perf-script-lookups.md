# Contract: game-thread slowdown from script reference lookups

Status: done, uncommitted (2026-12-29): same capture went from 27 frames over 50 ms to 0; game thread 11.3 ms a frame, scripts 1.8%. Review: no blockers; the profiler fixes are in. Biggest script cost left: NAC MFXlibrary.CheckAround -> FindAllReferencesOfType, ~2.5 ms twice a second.

## Evidence

A playtest log (Sanctuary at night, in rain) had 559 frames over 50 ms in about 8 minutes, averaging 62 ms. All but 3 of
them were game-thread bound: render took 7-26 ms and the GPU 6-26 ms. A 90-second capture from the same save with
`ce.Debug.HitchStacks 40` showed this on most named stacks:

```
FScriptVM::Tick > Run > Invoke > RegisterMoreNatives lambda_48 > lambda_42
  > UCEScriptSubsystem::LocateReference
      > ACEGameMode::InitGame lambda_115 (LocateCharacter) > lambda_1 (Find)
          > TActorIterator<ACECharacter>   (walks every character, on every call)
      > ReadRecord + CEData::DecodeReference (a decode on every call)
  > UCEScriptSubsystem::IsDisabled > IsPlayerReference
FCEHud::UpdateMeters > ACECharacter::GetActionPointsMax > CombatValue > GetScriptReference > PlayerReferenceFor
```

Some mod script loops a position/distance native over many references every frame. The VM's per-frame budget is
50,000 instructions (`ce.Scripts.Budget`), so lookups that cost microseconds add up to tens of milliseconds. We don't yet
know which script it is: there is no per-script profiler.

## Goals

1. Reference lookups that scripts make many times per frame cost O(1) and allocate nothing.
2. A profiler that names the scripts, functions and natives that take the game thread's time, so the next round can
   target the mod's hot loop.
3. No behaviour change: same positions, enable states and results, in single player and multiplayer.

## Work and ownership (files must not overlap)

### script-engineer: `Plugins/CEScript/**`, `Plugins/CEWorld/Source/CEWorld/Private/CEScript*.cpp`, `CEScriptSubsystem.h`, `CEMoreNatives.cpp`

- **Profiler** `ce.Scripts.Profile <seconds>` (0 = off). While on, time each native call and each script function, both
  self time and calls, keyed by `Script.Function` and native name. When the window ends, log the top 25 of each by
  total ms, plus the share of game-thread frame time. Cost when off: one branch per call.
- **Placement cache**: `LocateReference` for a reference that isn't a character and hasn't moved
  (`State->Moved`) decodes its record once. Keep the decoded `FPlacement` in a map like `EnableInfos`, reset with the
  record cache when the game data changes. Moved, glided and character references keep their current path, and come first.
- `IsDisabled` / `IsPlayerReference`: check for any per-call allocation or record read on the hot path, and cache it if so.
- Identify lambda_42 / lambda_48 in `RegisterMoreNatives` (most likely the distance/position natives) and make sure
  they don't call `LocateReference` twice for the same reference per call.
- Unit tests for the placement cache (same answer as the decode; a moved reference wins; a reset on data change).

### gameplay-engineer: `Source/CommonwealthEngine/CEGameMode.cpp`, `CECharacter.h/.cpp` (only what's needed)

- Replace the `TActorIterator<ACECharacter>` walk in the `Find` lambda bound in `ACEGameMode::InitGame` (used by
  `LocateCharacter`, `LocateCharacterBody`, `MoveCharacter` and the rest) with an index from script reference to
  `TWeakObjectPtr<ACECharacter>`, kept up to date when a character takes, changes or drops its script reference, or is
  destroyed. Stale weak entries count as missing. No UObjects in statics.
- A failed lookup (the common case: the reference isn't a character) must cost a single map lookup.
- The player-reference branch stays as it is.
- `ACECharacter::GetScriptReference`, as called from the HUD every frame: make sure it's cheap (cache it if it's derived).

## Rules

TEAM.md project rules apply. Don't build or run the game: the build engineer builds, tests and measures. Don't call
`UCEScriptSubsystem::Flush()` from live paths. MIT headers on new files.

## Acceptance

- The build passes; RunTests shows every test passing (133 plus the new ones); `NetTest -Scenario basic` and `sync` PASS.
- Same capture (Save 0041, night, 90 s, `ce.Debug.HitchStacks 40`): `LocateReference` and `TActorIterator` no longer
  show in the hitch stacks, and there are clearly fewer frames over 50 ms.
- `ce.Scripts.Profile 30` logs a readable top list naming the hot mod script.
