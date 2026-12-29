// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEWorld/CESkeletalAdjustments.h"

class UCEScriptSubsystem;

/**
 * The Screen Archer Menu's posing (stage 1), done by the engine over SAF's adjustments (CESafNatives.cpp keeps them per
 * actor): what the menu (Source/CommonwealthEngine/CESamMenu.cpp) lists and changes. Every function runs on the host
 * (authority) only; edits go through the same state SAF's natives change, so they are drawn through
 * ACECharacter::BoneAdjustments, replicate and save as SAF adjustments do. Files are written only under
 * Saved/Setups/<setup>/SAF/ (Adjustments, Poses); the mod's own files are read through the game data's VFS.
 */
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

	// ---- Additions (not in the contract's list; safe to ignore)

	/** Whether an undo / redo step is there for the actor (to grey the menu's buttons). */
	CEWORLD_API bool CanUndo(const UCEScriptSubsystem& S, FFormKey Actor);
	CEWORLD_API bool CanRedo(const UCEScriptSubsystem& S, FFormKey Actor);
	/** Drops the actor's undo history (the menu closing or the target changing). */
	CEWORLD_API void ClearHistory(UCEScriptSubsystem& S, FFormKey Actor);
	/** SAM/Menus/*.txt "Type groups" for the actor (Head, Torso, Left Arm...: AdjustmentNegate's list; NegateAdjustment's
	 *  Category is one of these labels, or a BoneCategories label). */
	CEWORLD_API TArray<FBoneCategory> BoneGroups(const UCEScriptSubsystem& S, FFormKey Actor);
	/** Reads SAM/Menus and SAM/Idles again on next use (`sm reloadmenus`; SAM.ReloadMenus does this itself). */
	CEWORLD_API void ReloadData(const UCEScriptSubsystem& S);
	/** SAF's offset nodes for the actor (NodeMaps/*.txt "Category Offset": LButt, LBreast...; race+sex, human fallback):
	 *  GetNodeIsOffset and the BoneEdit offset toggle. The engine draws every node's adjustment as an offset on top of the
	 *  animation, so editing one needs nothing else. */
	CEWORLD_API TArray<FString> OffsetNodes(const UCEScriptSubsystem& S, FFormKey Actor);
	CEWORLD_API bool IsOffsetNode(const UCEScriptSubsystem& S, FFormKey Actor, const FString& Bone);

	/** Pure parts, for tests and the menu: no subsystem needed. */
	struct FMenuFile
	{
		FString Race, Mod, Sex, Type; // header lines ("Race<tab>HumanRace"...); Sex "" = either
		TArray<FBoneCategory> Categories;
	};
	/** Reads a SAM/Menus/*.txt file (tab-separated header lines, then "Category<tab>label" blocks of "node<tab>label"
	 *  lines; CRLF or LF). False if it has no categories. */
	CEWORLD_API bool ParseMenuFile(const FString& Text, FMenuFile& Out);
	/** A whole-skeleton pose as SAF v1 JSON with "type": "pose", and back (false if Json isn't an adjustment file). */
	CEWORLD_API FString WritePose(const FString& Name, TConstArrayView<TPair<FString, FCESafTransform>> Nodes);
	CEWORLD_API bool ParsePose(const FString& Json, FString& OutName, TArray<TPair<FString, FCESafTransform>>& OutNodes);
}
