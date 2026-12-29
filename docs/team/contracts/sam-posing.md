# Contract: Screen Archer Menu (SAM), stage 1 — posing only

Status: agreed 2026-12-29 (user chose a posing-only first stage).
Research notes (facts about the mod's menu, JSON files and natives) are in the
orchestrator's scratchpad as `sam_research.md`; the parts needed are repeated
here.

## Scope

In stage 1 the menu (`Interface/ScreenArcherMenu.swf`, opened by the console
command `sm` and by `SAM.ToggleMenu`/MCM hotkey) works for:

- choosing the target: the console-selected reference, else the player;
- posing: the AdjustmentSelect -> BoneCategory -> BoneNames -> BoneEdit chain
  (list, new, remove, reorder, rename, scale, reset, negate, save and load
  adjustments; per-bone rotation/position/scale sliders; undo/redo; offset
  toggle);
- poses: save, load and reset a whole-skeleton pose;
- idles: play an idle from the scanned list, reset idle, A-pose, rotate actor;
- positioning: move/rotate/scale the target, reset each;
- camera and time: free camera on/off with zoom/rotate/pan, pause the game
  with the menu still working;
- the Papyrus round trip (menu functions of type form/global, and the
  `SAM.Set*` replies) and the 26 `SAM.*` natives.

Every other page (lights, weather, cells, worldspaces, image spaces, effects,
inventory, outfits, object mods, statics, face morphs, eyes, hacks, hotkey
rebinding, extensions) answers `{type: 2, result: "$SAM_NotSupported"}` (or
plain text "Not supported yet" if the key has no translation). Bone overlay
markers and the rotate gizmo widgets stay off (SetWidget answers success, draws
nothing).

**Multiplayer:** stage 1 is host-only. On a client the menu opens and shows the
notification "Posing is host-only for now" and edits do nothing. Edits on the
host reach everyone through the existing replicated
`ACECharacter::BoneAdjustments`.

## Ownership for this feature

| Agent | Files |
| --- | --- |
| script-engineer | NEW `Plugins/CEWorld/Source/CEWorld/Public/CEWorld/CESamPosing.h`, NEW `Plugins/CEWorld/Source/CEWorld/Private/CESamPosing.cpp`, NEW `Plugins/CEWorld/Source/CEWorld/Private/CESamNatives.cpp`, `CESafNatives.cpp`, `Public/CEWorld/CESkeletalAdjustments.h`, `Public/CEWorld/CEScriptSubsystem.h` (hook members only), `CEScriptSave.cpp` if SAF state saving changes, new tests under `Plugins/CEWorld/Source/CEWorld/Private/Tests/` |
| ui-engineer | NEW `Source/CommonwealthEngine/CESamMenu.h`, NEW `Source/CommonwealthEngine/CESamMenu.cpp`, `CECustomMenus.cpp/.h` (registering the menu), `Plugins/CEUI/` if the AS3 player needs something, and `CEPhotoMode.cpp` only to reuse/extract its free camera and pause (keep Photo Mode working) |

Nobody edits `CEPlayerController.h`, `CECharacter.h` or `CEGameState.*` in
this feature. If one of those is unavoidable, stop and report it.

## Interface (script-engineer writes this header first, exactly)

`Plugins/CEWorld/Source/CEWorld/Public/CEWorld/CESamPosing.h`, namespace
`CESam`. All functions run on the host (authority) only and take the script
subsystem that owns the SAF state (the state `CESafNatives.cpp` already keeps
per actor; edits go through the same path SAF natives use, so they replicate
and save as SAF adjustments do).

```cpp
namespace CESam
{
	struct FAdjustmentRow { int32 Handle = 0; FString Name; float Scale = 1.f; FString Type; bool bFromFile = false; };
	struct FBoneCategory { FString Label; TArray<FString> Bones; TArray<FString> BoneLabels; /* "$BONE_x" keys or the node name */ };
	struct FIdleEntry { FString Label; FFormKey Idle; FString EditorId; };
	struct FPoseFile { FString Label; FString Path; /* data path or Saved/... path */ };

	// Target and data
	CEWORLD_API FFormKey Target(const UCEScriptSubsystem& S); // console-selected ref, else the player
	CEWORLD_API TArray<FBoneCategory> BoneCategories(const UCEScriptSubsystem& S, FFormKey Actor); // SAM/Menus/*.txt "Type pose" for the actor's race+sex; human fallback

	// Adjustments (SAF) on Actor
	CEWORLD_API TArray<FAdjustmentRow> Adjustments(const UCEScriptSubsystem& S, FFormKey Actor);
	CEWORLD_API int32 NewAdjustment(UCEScriptSubsystem& S, FFormKey Actor, const FString& Name); // 0 on failure
	CEWORLD_API bool RemoveAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle);
	CEWORLD_API bool MoveAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, int32 Direction); // -1 up, +1 down
	CEWORLD_API bool RenameAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Name);
	CEWORLD_API bool SetAdjustmentScale(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, float Scale); // 0..1
	CEWORLD_API bool ResetAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle);
	CEWORLD_API bool NegateAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Category); // "" = all bones
	CEWORLD_API bool SaveAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& FileName); // under Saved/Setups/<setup>/SAF/Adjustments
	CEWORLD_API int32 LoadAdjustment(UCEScriptSubsystem& S, FFormKey Actor, const FString& Path); // handle, 0 on failure
	CEWORLD_API TArray<FPoseFile> AdjustmentFiles(const UCEScriptSubsystem& S, const FString& Folder); // data + saved, for GetFolder

	// Bones within an adjustment
	CEWORLD_API FCESafTransform BoneTransform(const UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Bone);
	CEWORLD_API bool SetBoneTransform(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Bone, const FCESafTransform& T);
	CEWORLD_API bool ResetBone(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Bone);
	CEWORLD_API void BeginBoneEdit(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Bone);
	CEWORLD_API void EndBoneEdit(UCEScriptSubsystem& S, FFormKey Actor);
	CEWORLD_API bool Undo(UCEScriptSubsystem& S, FFormKey Actor);
	CEWORLD_API bool Redo(UCEScriptSubsystem& S, FFormKey Actor);

	// Whole-skeleton poses (JSON, the SAF adjustment v1 shape with "type": "pose"; written under Saved/Setups/<setup>/SAF/Poses)
	CEWORLD_API TArray<FPoseFile> PoseFiles(const UCEScriptSubsystem& S);
	CEWORLD_API bool SavePose(UCEScriptSubsystem& S, FFormKey Actor, const FString& Name);
	CEWORLD_API bool LoadPose(UCEScriptSubsystem& S, FFormKey Actor, const FString& Path);
	CEWORLD_API void ResetPose(UCEScriptSubsystem& S, FFormKey Actor);

	// Idles (SAM/Idles/*.json per race: reset idle, A-pose idle, scan filter over IDLE records)
	CEWORLD_API TArray<FIdleEntry> Idles(const UCEScriptSubsystem& S, FFormKey Actor);
	CEWORLD_API FString ResetIdle(const UCEScriptSubsystem& S, FFormKey Actor); // editor id
	CEWORLD_API FString APoseIdle(const UCEScriptSubsystem& S, FFormKey Actor); // editor id
}
```

The script-engineer may add functions or fields but must not change these.
Types such as `FFormKey` and `FCESafTransform` are the existing ones.

### Hooks in `UCEScriptSubsystem` (script-engineer declares, ui-engineer assigns)

```cpp
/** SAM natives -> the menu (game module). Command: "toggle", "open", "close", "reregister", "reload",
 *  "push", "pop", "popto", "notify", "log", "title", "error", "success"; Arg: menu name or text. */
TFunction<void(const FString& Command, const FString& Arg)> SamMenuCommand;
/** SAM.SetValues/SetItems/SetNames replies -> the menu's pending latent call. Type is the menu's RESULT
 *  code (5 values, 6 items, 7 names); Names may be empty. Values are the script's values as strings,
 *  numbers or bools (whatever the VM's value type is; convert in the menu). */
TFunction<void(int32 Type, const TArray<FString>& Names, const TArray<FCEScriptValue>& Values)> SamLatentReply;
```

(`FCEScriptValue` stands for the VM's existing value type; script-engineer
uses the real name and tells the orchestrator.)

### Calling Papyrus from the menu

script-engineer provides on `UCEScriptSubsystem` (or in `CESamPosing.h`):

```cpp
/** Calls Script.Function (global, or on Self if Self is set) with Args; Done runs once with the result, or with
 *  bOk false after TimeoutSeconds. Returns false if the function doesn't exist. */
bool CallForMenu(const FString& Script, const FString& Function, FFormKey Self, TArray<FCEScriptValue> Args,
	float TimeoutSeconds, TFunction<void(bool bOk, const FCEScriptValue& Result)> Done);
```

The menu answers `{type: 3}` (waiting) at once and passes the result to
`root.LatentCallback` when `Done` runs or when a `SamLatentReply` arrives.

## Menu side (ui-engineer)

- `FCESamMenu` builds the `BGSCodeObj` for ScreenArcherMenu.swf and opens it
  through the custom-menu path. It compiles `SAM/Data/*.json` menus (plus
  `SAM/Override`, from the VFS) into the movie's objects, turning the string
  enums into the ints in the research notes, and marks every set function
  `default: true` (so set calls receive `(index, value, ...args)`).
- It implements the direct methods the swf calls (GetMenu, GetFolder,
  GetSkeletonAdjustments, GetPathRelative, GetPathStem, FilterMenu,
  SaveState/ClearState, CloseMenu, ToggleMenus, GetButtonData, PlaySound,
  the cursor methods, AllowTextInput, IsFreeCamera, UpdateCameraZoom,
  GetBoneInit, MoveAdjustment, LoadSkeletonAdjustment,
  ResetSkeletonAdjustment, SetWidget) and the posing-related "sam" functions,
  each mapped to `CESam::*`. Unsupported ones answer the "not supported"
  error.
- It calls the root methods: MenuOpened, ConsoleRefUpdated (when the console
  selection changes), ProcessKeyDown/ProcessKeyUp, TryClose, LatentCallback,
  OnFlycamStart/OnFlycamEnd.
- Idles and positioning act on the target's `ACECharacter`/placed reference
  on the host (PlayIdle, transforms), using existing public functions.
- The console command `sm` (and `sm reloadmenus`) is registered as an Unreal
  console command in `CESamMenu.cpp`, not in the controller.
- Menu state between openings (SaveState) is kept for the session.
- Files are written only under `Saved/Setups/<setup>/`, never to the game's
  Data folder.

## Acceptance (checked by the orchestrator in game, 1280x720)

1. `sm` opens the menu on the player; Tab/Esc closes it; game input comes
   back.
2. AdjustmentSelect -> New -> BoneCategory -> a bone -> BoneEdit: moving a
   rotation slider visibly bends that bone (third person) and the value
   survives closing and reopening the menu.
3. Save the adjustment, reset it, load it back: the pose returns.
4. Undo/redo after two slider edits.
5. Play an idle from the list; reset idle.
6. Free camera on, zoom; pause on: the world stops, the menu still works.
7. A non-posing page shows "not supported" without errors or a stuck menu.
8. Multiplayer: a friend sees the host's posed character; a friend's own
   menu says host-only.
9. All automation tests and `NetTest -Scenario basic` pass; saves checksum
   unchanged.
