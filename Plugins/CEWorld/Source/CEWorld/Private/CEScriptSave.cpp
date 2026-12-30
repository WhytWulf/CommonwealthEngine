// SPDX-License-Identifier: MIT
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEScriptState.h"
#include "CEScriptIndexes.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEData/ScriptData.h"
#include "CEData/PluginHeader.h"
#include "CEScript/ScriptSave.h"
#include "CEWorld/CEWorldLog.h"

using namespace CEScript;

namespace
{
	/** Bumped when what the subsystem writes changes; older saves are refused (with a message). */
	constexpr uint32 SubsystemVersion = 29;
	/** The oldest save this game still reads (1: before discovered map markers). */
	constexpr uint32 OldestReadVersion = 1;

	/** Weak instance lists: the live ones, by reference. */
	template <typename TList>
	void WriteInstances(FScriptSaveWriter& W, const TList& List)
	{
		TArray<TSharedPtr<FScriptInstance>> Live;
		for (const TWeakPtr<FScriptInstance>& I : List) if (const TSharedPtr<FScriptInstance> P = I.Pin()) Live.Add(P);
		int32 Num = Live.Num();
		W.Ar() << Num;
		for (const TSharedPtr<FScriptInstance>& I : Live) W.WriteInstance(I);
	}
	TArray<TWeakPtr<FScriptInstance>> ReadInstances(FScriptSaveReader& R)
	{
		int32 Num = 0;
		R.Ar() << Num;
		TArray<TWeakPtr<FScriptInstance>> Out;
		for (int32 i = 0; i < Num && !R.Ar().IsError(); ++i) if (const TSharedPtr<FScriptInstance> I = R.ReadInstance()) Out.Add(I);
		return Out;
	}
}

TArray<uint8> UCEScriptSubsystem::SaveState(FString* OutSummary)
{
	if (!VM || !State) return {};
	NotifyPclEvent(EPclEvent::PreSave, FFormKey());
	FScriptSaveWriter W(*VM);
	FArchive& Ar = W.Ar();
	uint32 Version = SubsystemVersion;
	Ar << Version << Clock << NextHostId << bGameQuestsStarted;

	// The form objects (and through them their scripts).
	int32 NumObjects = Objects.Num();
	Ar << NumObjects;
	for (TPair<FFormKey, TSharedPtr<FScriptGameObject>>& O : Objects)
	{
		Ar << O.Key;
		W.WriteObject(O.Value);
	}
	Ar << Bound << Blocked << EnableOverrides;
	int32 NumVariables = AnimationVariables.Num();
	Ar << NumVariables;
	for (TPair<TPair<FFormKey, FName>, FScriptValue>& V : AnimationVariables)
	{
		FString Name = V.Key.Value.ToString();
		Ar << V.Key.Key << Name;
		W.WriteValue(V.Value);
	}
	int32 NumLayers = InputLayers.Num();
	Ar << NumLayers;
	for (FInputLayer& L : InputLayers)
	{
		W.WriteObject(L.Object);
		W.WriteInstance(L.Instance.Pin());
		Ar << L.Disabled;
	}
	int32 NumMenus = MenuListeners.Num();
	Ar << NumMenus;
	for (TPair<FString, TArray<TWeakPtr<FScriptInstance>>>& M : MenuListeners)
	{
		Ar << M.Key;
		WriteInstances(W, M.Value);
	}
	int32 NumAnimation = AnimationListeners.Num();
	Ar << NumAnimation;
	for (TPair<TPair<FFormKey, FString>, TArray<TWeakPtr<FScriptInstance>>>& A : AnimationListeners)
	{
		Ar << A.Key.Key << A.Key.Value;
		WriteInstances(W, A.Value);
	}

	// What scripts changed about the game.
	FCEScriptState& S = *State;
	int32 NumAliases = S.AliasObjects.Num();
	Ar << NumAliases;
	for (TPair<TPair<FFormKey, int32>, TSharedPtr<FScriptGameObject>>& A : S.AliasObjects)
	{
		Ar << A.Key.Key << A.Key.Value;
		W.WriteObject(A.Value);
	}
	Ar << S.AliasOfHost << S.BoundForms << S.Globals << S.ListAdded << S.Values << S.BaseValues << S.KeywordsAdded << S.KeywordsRemoved
		<< S.Inventories << S.FactionRanks << S.Perks << S.Spells << S.Links << S.LockLevels << S.Locked << S.Dead << S.Destroyed << S.Deleted
		<< S.Essential << S.Protected << S.Teammates << S.MapMarkers << S.Moved << S.Created << S.CreatedAt << S.NextCreated << S.NextSoundId
		<< S.GameSettings << S.Journal << S.QuestLog;
	int32 NumFilters = S.InventoryFilters.Num();
	Ar << NumFilters;
	for (TPair<TPair<uint64, FName>, TArray<FFormKey>>& F : S.InventoryFilters)
	{
		FString Class = F.Key.Value.ToString();
		Ar << F.Key.Key << Class << F.Value;
	}
	int32 NumHits = 0;
	for (const FCEScriptState::FHitListener& H : S.HitListeners) NumHits += H.Listener.IsValid() ? 1 : 0;
	Ar << NumHits;
	for (FCEScriptState::FHitListener& H : S.HitListeners)
	{
		if (!H.Listener.IsValid()) continue;
		Ar << H.Target << H.Aggressor;
		W.WriteInstance(H.Listener.Pin());
	}
	int32 NumExternal = 0;
	for (const FCEScriptState::FExternalListener& E : S.ExternalListeners) NumExternal += E.Listener.IsValid() ? 1 : 0;
	Ar << NumExternal;
	for (FCEScriptState::FExternalListener& E : S.ExternalListeners)
	{
		if (!E.Listener.IsValid()) continue;
		FString Callback = E.Callback.ToString();
		Ar << E.Event << Callback;
		W.WriteInstance(E.Listener.Pin());
	}
	int32 NumDetached = S.Detached.Num();
	Ar << NumDetached;
	for (TSharedPtr<FScriptGameObject>& D : S.Detached) W.WriteObject(D);
	if (S.Quests) S.Quests->Serialize(Ar);
	Ar << S.DiscoveredMarkers;
	Ar << S.WorkshopPlaced << S.WorkshopRemoved;
	Ar << S.WorkshopWires;
	Ar << BrokenLights;
	Ar << S.FactionReactions << S.Ghosts << S.Restrained << S.Unconscious << S.IgnoringFriendlyHits << S.CrimeFactions << S.Outfits << S.MotionTypes
		<< S.ClearedLocations << S.EverClearedLocations << S.Stats << S.TextTokens << S.AppliedAliases << S.ReferenceMods << S.LocationKeywordData;
	Ar << S.FormNames << S.HiddenFromStealthMeter << S.AllowPCDialogue << S.CombatStyles << S.AnimFlavors;
	Ar << S.HeadPartsAdded << S.HeadPartsRemoved;
	Ar << S.DestructionDamage << S.DestructionStages;
	Ar << BlockedHidden;
	Ar << S.ItemMods;
	Ar << S.ShownOutfits;
	Ar << S.PluginValues;
	Ar << S.InContainer;
	Ar << S.LeveledAdded;
	Ar << S.RefForms << S.RefFlags << S.RefTexts << S.LocationLinks << S.RelationshipRanks;
	Ar << S.DroppedCounts;
	Ar << S.InfosSaid << S.StoryNodeRun << S.StoryQuestRun;
	Ar << S.PlacedIn;
	// Distance and line-of-sight registrations (the vault lift waits on its riders' distance events across a save).
	int32 NumDistance = 0;
	for (const FDistanceWatch& D : DistanceWatches) NumDistance += D.Listener.IsValid() ? 1 : 0;
	Ar << NumDistance;
	for (FDistanceWatch& D : DistanceWatches)
	{
		if (!D.Listener.IsValid()) continue;
		W.WriteInstance(D.Listener.Pin());
		for (FWatchEnd* End : { &D.A, &D.B })
		{
			Ar << End->Ref << End->Quest << End->Alias;
			W.WriteValue(End->Value);
		}
		Ar << D.Distance << D.bLess;
	}
	int32 NumLos = 0;
	for (const FLosWatch& L : LosWatches) NumLos += L.Listener.IsValid() ? 1 : 0;
	Ar << NumLos;
	for (FLosWatch& L : LosWatches)
	{
		if (!L.Listener.IsValid()) continue;
		W.WriteInstance(L.Listener.Pin());
		Ar << L.Viewer << L.Target << L.bGain << L.bDetection;
	}
	// The cells (and worldspaces) scripts moved actors into: where the world builds them after a load (the spouse in Vault 111).
	Ar << MovedCells << MovedWorlds;
	// Scripts' edits to items (F4SE InstanceData / Form setters).
	Ar << S.WeaponEdits << S.BaseItemEdits;
	// Scenes running (radio stations' loops, ambient talk): each with its phase, resumed there after a load.
	TArray<TPair<FFormKey, int32>> Scenes = RunningScenes();
	Ar << Scenes;
	Ar << S.Eaten;
	Ar << S.UnloadedMorphs;
	// Scripts' edits to records (recipes, components, junk, object mods, embedded mods, location parents).
	Ar << S.RecordEdits;
	// SAF's skeletal adjustments (scripts' and the Screen Archer Menu's poses), per actor.
	Ar << S.SafActors << S.SafNextHandle;
	// Start game enabled quests tried already (a refused one isn't tried on every load).
	Ar << S.StartQuestsTried;

	W.WriteVM();
	TArray<uint8> Out = W.Finish();
	NotifyPclEvent(EPclEvent::PostSave, FFormKey());
	if (OutSummary)
	{
		int32 NumQuests = 0;
		if (S.Quests) S.Quests->ForEachQuest([&NumQuests](const FFormKey&) { ++NumQuests; });
		*OutSummary = FString::Printf(TEXT("%d script objects, %d running stacks (%d host callbacks dropped), %d quests with state, %.1f KB"),
			W.NumObjects(), W.NumStacks(), W.NumStacksDropped(), NumQuests, Out.Num() / 1024.0);
	}
	return Out;
}

bool UCEScriptSubsystem::LoadState(const TArray<uint8>& Bytes, FString& OutError)
{
	if (!EnsureVM() || !State)
	{
		OutError = TEXT("scripts aren't running (no game data, or ce.Scripts 0)");
		return false;
	}
	// A fresh VM: nothing from before the load runs on. (A profile window logs what the old one measured.)
	if (ProfileWindow.bOn) ReportProfile(true);
	VM.Reset();
	// (The load order's indexes stay: the same game data, read once.)
	const TSharedPtr<FCEScriptIndexBuild> Indexes = State->IndexBuild;
	State.Reset();
	Objects.Reset();
	ObjectForms.Reset();
	Bound.Reset();
	InputLayers.Reset();
	MenuListeners.Reset();
	AnimationListeners.Reset();
	AnimationWaits.Reset();
	AnimationVariables.Reset();
	HeldEvents.Reset();
	// Scenes and lines of the game left end with it (saved ones resume below).
	SceneRuns.Reset();
	ActiveLines.Reset();
	bPlayerLocationKnown = false;
	if (!EnsureVM())
	{
		OutError = TEXT("scripts couldn't restart");
		return false;
	}
	if (State && Indexes && Indexes->IsFor(State->Data)) State->IndexBuild = Indexes;

	FScriptSaveReader R(*VM, Bytes);
	if (!R.IsValid())
	{
		OutError = R.GetError();
		return false;
	}
	FArchive& Ar = R.Ar();
	uint32 Version = 0;
	Ar << Version;
	if (Version < OldestReadVersion || Version > SubsystemVersion)
	{
		OutError = FString::Printf(TEXT("the save's scripts are version %u, this game reads %u"), Version, SubsystemVersion);
		return false;
	}
	Ar << Clock << NextHostId << bGameQuestsStarted;
	int32 NumObjects = 0;
	Ar << NumObjects;
	for (int32 i = 0; i < NumObjects && !Ar.IsError(); ++i)
	{
		FFormKey Form;
		Ar << Form;
		if (const TSharedPtr<FScriptGameObject> Object = R.ReadObject())
		{
			Objects.Add(Form, Object);
			ObjectForms.Add(Object->HostId, Form);
		}
	}
	Ar << Bound << Blocked << EnableOverrides;
	OnEnableOverridesReset.Broadcast();
	int32 NumVariables = 0;
	Ar << NumVariables;
	for (int32 i = 0; i < NumVariables && !Ar.IsError(); ++i)
	{
		FFormKey Form;
		FString Name;
		Ar << Form << Name;
		AnimationVariables.Add({ Form, FName(*Name) }, R.ReadValue());
	}
	int32 NumLayers = 0;
	Ar << NumLayers;
	for (int32 i = 0; i < NumLayers && !Ar.IsError(); ++i)
	{
		FInputLayer L;
		L.Object = R.ReadObject();
		L.Instance = R.ReadInstance();
		Ar << L.Disabled;
		if (L.Object && L.Instance.IsValid()) InputLayers.Add(MoveTemp(L));
	}
	int32 NumMenus = 0;
	Ar << NumMenus;
	for (int32 i = 0; i < NumMenus && !Ar.IsError(); ++i)
	{
		FString Menu;
		Ar << Menu;
		MenuListeners.Add(Menu, ReadInstances(R));
	}
	int32 NumAnimation = 0;
	Ar << NumAnimation;
	for (int32 i = 0; i < NumAnimation && !Ar.IsError(); ++i)
	{
		FFormKey Form;
		FString Event;
		Ar << Form << Event;
		AnimationListeners.Add({ Form, Event }, ReadInstances(R));
	}

	FCEScriptState& S = *State;
	int32 NumAliases = 0;
	Ar << NumAliases;
	for (int32 i = 0; i < NumAliases && !Ar.IsError(); ++i)
	{
		FFormKey Quest;
		int32 Alias = 0;
		Ar << Quest << Alias;
		if (const TSharedPtr<FScriptGameObject> Object = R.ReadObject()) S.AliasObjects.Add({ Quest, Alias }, Object);
	}
	Ar << S.AliasOfHost << S.BoundForms << S.Globals << S.ListAdded << S.Values << S.BaseValues << S.KeywordsAdded << S.KeywordsRemoved
		<< S.Inventories << S.FactionRanks << S.Perks << S.Spells << S.Links << S.LockLevels << S.Locked << S.Dead << S.Destroyed << S.Deleted
		<< S.Essential << S.Protected << S.Teammates << S.MapMarkers << S.Moved << S.Created << S.CreatedAt << S.NextCreated << S.NextSoundId
		<< S.GameSettings << S.Journal << S.QuestLog;
	// Difficulty multipliers a script set to 0 (from the 0 we gave before they had their built-in values) are dropped.
	for (auto It = S.GameSettings.CreateIterator(); It; ++It)
	{
		float BuiltIn = 0.f;
		if (It->Value == 0.f && CEWorld::BuiltInGameSetting(It->Key, BuiltIn)) It.RemoveCurrent();
	}
	int32 NumFilters = 0;
	Ar << NumFilters;
	for (int32 i = 0; i < NumFilters && !Ar.IsError(); ++i)
	{
		uint64 Host = 0;
		FString Class;
		TArray<FFormKey> Forms;
		Ar << Host << Class << Forms;
		S.InventoryFilters.Add({ Host, FName(*Class) }, MoveTemp(Forms));
	}
	int32 NumHits = 0;
	Ar << NumHits;
	for (int32 i = 0; i < NumHits && !Ar.IsError(); ++i)
	{
		FCEScriptState::FHitListener H;
		Ar << H.Target << H.Aggressor;
		H.Listener = R.ReadInstance();
		if (H.Listener.IsValid()) S.HitListeners.Add(MoveTemp(H));
	}
	int32 NumExternal = 0;
	Ar << NumExternal;
	for (int32 i = 0; i < NumExternal && !Ar.IsError(); ++i)
	{
		FCEScriptState::FExternalListener E;
		FString Callback;
		Ar << E.Event << Callback;
		E.Callback = FName(*Callback);
		E.Listener = R.ReadInstance();
		if (E.Listener.IsValid()) S.ExternalListeners.Add(MoveTemp(E));
	}
	int32 NumDetached = 0;
	Ar << NumDetached;
	for (int32 i = 0; i < NumDetached && !Ar.IsError(); ++i) if (const TSharedPtr<FScriptGameObject> D = R.ReadObject()) S.Detached.Add(D);
	if (S.Quests) S.Quests->Serialize(Ar);
	if (Version >= 2) Ar << S.DiscoveredMarkers;
	if (Version >= 3) Ar << S.WorkshopPlaced << S.WorkshopRemoved;
	if (Version >= 4) Ar << S.WorkshopWires;
	BrokenLights.Reset();
	if (Version >= 5) Ar << BrokenLights;
	if (Version >= 6)
	{
		Ar << S.FactionReactions << S.Ghosts << S.Restrained << S.Unconscious << S.IgnoringFriendlyHits << S.CrimeFactions << S.Outfits << S.MotionTypes
			<< S.ClearedLocations << S.EverClearedLocations << S.Stats << S.TextTokens << S.AppliedAliases << S.ReferenceMods << S.LocationKeywordData;
	}
	if (Version >= 7) Ar << S.FormNames << S.HiddenFromStealthMeter << S.AllowPCDialogue << S.CombatStyles << S.AnimFlavors;
	if (Version >= 8) Ar << S.HeadPartsAdded << S.HeadPartsRemoved;
	if (Version >= 9) Ar << S.DestructionDamage << S.DestructionStages;
	BlockedHidden.Reset();
	if (Version >= 10) Ar << BlockedHidden;
	if (Version >= 11) Ar << S.ItemMods;
	if (Version >= 12) Ar << S.ShownOutfits;
	if (Version >= 13) Ar << S.PluginValues;
	if (Version >= 14) Ar << S.InContainer;
	if (Version >= 15) Ar << S.LeveledAdded;
	if (Version >= 18) Ar << S.RefForms << S.RefFlags << S.RefTexts << S.LocationLinks << S.RelationshipRanks;
	if (Version >= 16) Ar << S.DroppedCounts;
	if (Version >= 19) Ar << S.InfosSaid << S.StoryNodeRun << S.StoryQuestRun;
	if (Version >= 20) Ar << S.PlacedIn;
	DistanceWatches.Reset();
	LosWatches.Reset();
	Glides.Reset(); // (saved where they were going)
	if (Version >= 21)
	{
		int32 NumDistance = 0;
		Ar << NumDistance;
		for (int32 i = 0; i < NumDistance && !Ar.IsError(); ++i)
		{
			FDistanceWatch D;
			D.Listener = R.ReadInstance();
			for (FWatchEnd* End : { &D.A, &D.B })
			{
				Ar << End->Ref << End->Quest << End->Alias;
				End->Value = R.ReadValue();
			}
			Ar << D.Distance << D.bLess;
			if (D.Listener.IsValid()) DistanceWatches.Add(MoveTemp(D));
		}
		int32 NumLos = 0;
		Ar << NumLos;
		for (int32 i = 0; i < NumLos && !Ar.IsError(); ++i)
		{
			FLosWatch L;
			L.Listener = R.ReadInstance();
			Ar << L.Viewer << L.Target << L.bGain << L.bDetection;
			if (L.Listener.IsValid()) LosWatches.Add(MoveTemp(L));
		}
	}
	MovedCells.Reset();
	// (Belts set themselves up again as they load.)
	ConveyorBelts.Reset();
	MovedWorlds.Reset();
	if (Version >= 22) Ar << MovedCells << MovedWorlds;
	if (Version >= 23) Ar << S.WeaponEdits << S.BaseItemEdits;
	++S.WeaponEditRevision;
	TArray<TPair<FFormKey, int32>> Scenes;
	if (Version >= 24) Ar << Scenes;
	S.Eaten.Reset();
	if (Version >= 25) Ar << S.Eaten;
	S.UnloadedMorphs.Reset();
	if (Version >= 26) Ar << S.UnloadedMorphs;
	S.RecordEdits = FCERecordEdits();
	if (Version >= 27) Ar << S.RecordEdits;
	// (Saves before 28 had no skeletal adjustments: scripts make theirs again.)
	S.SafActors.Reset();
	S.SafNextHandle = 1;
	if (Version >= 28)
	{
		Ar << S.SafActors << S.SafNextHandle;
		// Drawn again: a revision characters can't already have (they compare it with the one they last drew).
		static int32 LoadedRevision = 1 << 20;
		LoadedRevision += 1 << 10;
		for (TPair<FFormKey, FCESafActor>& A : S.SafActors) A.Value.Revision = LoadedRevision;
		S.SafNextHandle = FMath::Max(S.SafNextHandle, 1);
	}
	// (Saves before 29: none known tried, the next load tries the ones that never ran once.)
	S.StartQuestsTried.Reset();
	if (Version >= 29) Ar << S.StartQuestsTried;
	if (Version < 27)
	{
		// Older saves kept the recipe setters' values as reference forms and texts: moved into the record edits.
		auto TakeForm = [&S](const TCHAR* Key, TFunctionRef<void(FCERecordEdits::FRecipe&, const FFormKey&)> Into)
		{
			TMap<FFormKey, FFormKey> Old;
			if (!S.RefForms.RemoveAndCopyValue(FName(Key), Old)) return;
			for (const TPair<FFormKey, FFormKey>& P : Old) Into(S.RecordEdits.Recipes.FindOrAdd(P.Key), P.Value);
		};
		auto TakeInt = [&S](const TCHAR* Key, TFunctionRef<void(FCERecordEdits::FRecipe&, int32)> Into)
		{
			TMap<FFormKey, FString> Old;
			if (!S.RefTexts.RemoveAndCopyValue(FName(Key), Old)) return;
			for (const TPair<FFormKey, FString>& P : Old) Into(S.RecordEdits.Recipes.FindOrAdd(P.Key), FCString::Atoi(*P.Value));
		};
		TakeForm(TEXT("CreatedObject"), [](FCERecordEdits::FRecipe& R, const FFormKey& F) { R.Created = F; });
		TakeForm(TEXT("WorkbenchKeyword"), [](FCERecordEdits::FRecipe& R, const FFormKey& F) { R.Workbench = F; });
		TakeInt(TEXT("CobjPriority"), [](FCERecordEdits::FRecipe& R, int32 V) { R.Priority = FMath::Clamp(V, 0, 65535); });
		TakeInt(TEXT("CobjCount"), [](FCERecordEdits::FRecipe& R, int32 V) { R.Count = FMath::Clamp(V, 1, 65535); });
	}
	if (Version < 20 && State->Data)
	{
		// Older saves kept leveled list additions with the form lists', without level or count.
		for (auto It = S.ListAdded.CreateIterator(); It; ++It)
		{
			const FFormDatabase::FLocation* Location = State->Data->GetDatabase().Find(It.Key());
			if (!Location || (Location->Type != CEData::MakeTag("LVLI") && Location->Type != CEData::MakeTag("LVLN"))) continue;
			TArray<FCELeveledInjections::FEntry>& Into = S.LeveledAdded.FindOrAdd(It.Key());
			for (const FFormKey& Form : It.Value()) { FCELeveledInjections::FEntry E; E.Form = Form; Into.Add(E); }
			It.RemoveCurrent();
		}
	}
	if (Version < 17)
	{
		// Saves from before PlaceActorAtMe was read right: it took the level modifier (4 by default) for a count and
		// made four actors where the script asked for one, three of which nothing ever held (Workshop Framework's
		// start-up check left settlers by Sanctuary's workbench each session). The script kept the last of each four.
		TArray<TPair<uint32, FFormKey>> Runtime;
		for (const TPair<FFormKey, FFormKey>& C : S.Created) Runtime.Emplace(C.Key.LocalId, C.Key);
		Runtime.Sort([](const TPair<uint32, FFormKey>& A, const TPair<uint32, FFormKey>& B) { return A.Key < B.Key; });
		int32 Dropped = 0;
		for (int32 i = 0; i + 3 < Runtime.Num(); )
		{
			const FFormKey& First = Runtime[i].Value;
			const FFormKey Base = S.Created[First];
			const FFormKey* At = S.CreatedAt.Find(First);
			FRecordData BaseRecord;
			bool bRun = ReadRecord(Base, BaseRecord) && (BaseRecord.Type == CEData::MakeTag("NPC_") || BaseRecord.Type == CEData::MakeTag("LVLN"));
			for (int32 k = 1; bRun && k < 4; ++k)
			{
				const FFormKey& Next = Runtime[i + k].Value;
				const FFormKey* NextAt = S.CreatedAt.Find(Next);
				bRun = Runtime[i + k].Key == Runtime[i].Key + uint32(k) && S.Created[Next] == Base && (At ? NextAt && *NextAt == *At : !NextAt);
			}
			if (!bRun) { ++i; continue; }
			for (int32 k = 0; k < 3; ++k)
			{
				if (!S.Deleted.Contains(Runtime[i + k].Value)) { S.Deleted.Add(Runtime[i + k].Value); ++Dropped; }
			}
			i += 4;
		}
		if (Dropped) UE_LOG(LogCEWorld, Log, TEXT("Save: %d actors an old PlaceActorAtMe made too many of removed"), Dropped);
	}
	State->PushLeveledAdded();
	// (Records read before the load may have had edits laid over them that the loaded game doesn't have.)
	RecordCache.Reset();
	Placements.Reset();
	++ItemModsRevision;
	OnBrokenLightsReset.Broadcast();

	R.ReadVM();
	if (!R.Finish())
	{
		OutError = R.GetError();
		return false;
	}
	RepairUnattachedScripts();
	// The VM's clock is the subsystem's (it ticks the VM with it).
	Clock = FMath::Max(Clock, VM->GetTime());
	for (const TPair<FFormKey, int32>& Scene : Scenes) ResumeScene(Scene.Key, Scene.Value);
	UpdateInputLayers();
	OnWorkshopRestored.Broadcast();
	// Effects running before belong to the game left; abilities scripts gave take effect again (they last while had).
	ActiveEffects.Reset();
	HeldSpells.Reset();
	PlayerPerkAbilities.Reset();
	PendingHealth.Reset();
	MagicListeners.Reset();
	ActorCauses.Reset();
	for (const TPair<FFormKey, TSet<FFormKey>>& Had : S.Spells)
	{
		for (const FFormKey& Spell : Had.Value)
		{
			FRecordData SpellRecord;
			FSpellInfo Info;
			if (ReadRecord(Spell, SpellRecord) && SpellRecord.Type == CEData::MakeTag("SPEL") && CEData::DecodeSpell(SpellRecord, Info)
				&& (Info.Type == FSpellInfo::TypeAbility || Info.Type == FSpellInfo::TypeDisease || Info.Type == FSpellInfo::TypeAddiction))
			{
				CastSpell(Spell, Had.Key, Had.Key);
			}
		}
	}
	// The game's load event, to the player's scripts and aliases and those registered for it (mods re-register here).
	// Sent once the player's character is in the world (Tick), as the game sends it with the player loaded: mods read
	// the inventory there.
	bPlayerLoadGamePending = true;
	bStartQuestsAfterLoad = true;
	bPlayerCharacterRestored = false;
	LoadHoldSeconds = 0.f;
	bPclStartupPending = true;
	bPclFromSave = true;
	PclStartupWait = 0.f;
	PlayerLoadGameSince = Clock;
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: loaded %d script objects, %d stacks, %d quests; game hours %.2f"), R.GetObjects().Num(), VM->NumStacks(),
		S.Quests ? [&S] { int32 N = 0; S.Quests->ForEachQuest([&N](const FFormKey&) { ++N; }); return N; }() : 0, VM->GetGameHours());
	NotifyPclEvent(EPclEvent::PostLoad, FFormKey(), FFormKey(), FFormKey(), 1);
	return true;
}

void UCEScriptSubsystem::RepairUnattachedScripts()
{
	if (!VM || !State) return;
	// A non-quest, non-reference form whose record has scripts that its object hasn't (never attached, or bound by an
	// older engine without them).
	TMap<FFormKey, bool> Checked;
	auto Unattached = [&](const FFormKey& Form)
	{
		if (const bool* Known = Checked.Find(Form)) return *Known;
		bool bOut = false;
		const uint32 Kind = FormType(Form);
		if (Kind != 0 && Kind != CEData::MakeTag("QUST") && Kind != CEData::MakeTag("REFR") && Kind != CEData::MakeTag("ACHR") && !Bound.Contains(Form))
		{
			const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Form);
			const FFormKey* Base = State->Created.Find(Form);
			FRecordData R;
			FScriptData Scripts;
			bOut = !(Obj && (*Obj)->Scripts.Num()) && ReadRecord(Base ? *Base : Form, R) && CEData::DecodeScripts(R, Scripts)
				&& Scripts.Scripts.ContainsByPredicate([](const FScriptAttachment& S) { return !S.IsRemoved() && !S.ScriptName.IsEmpty(); });
		}
		Checked.Add(Form, bOut);
		return bOut;
	};
	// Each saved script's record attachments, by owner.
	struct FOwner { TSharedRef<FScriptGameObject> Obj; TArray<FScriptAttachment> Scripts; };
	TArray<FOwner> Owners;
	const TArray<FFormKey> BoundNow = State->BoundForms.Array(); // (binding adds to it)
	for (const FFormKey& Form : BoundNow)
	{
		if (FormType(Form) == CEData::MakeTag("QUST"))
		{
			QuestRecord(Form);
			const TSharedPtr<FScriptData> Scripts = State->QuestScripts.FindRef(Form);
			if (!Scripts) continue;
			if (const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Form)) Owners.Add({ Obj->ToSharedRef(), Scripts->Scripts });
			for (const TPair<int32, TArray<FScriptAttachment>>& Alias : Scripts->AliasScripts)
			{
				if (const TSharedPtr<FScriptGameObject>* Obj = State->AliasObjects.Find({ Form, Alias.Key })) Owners.Add({ Obj->ToSharedRef(), Alias.Value });
			}
			continue;
		}
		const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Form);
		const FFormKey* Base = State->Created.Find(Form);
		FRecordData R;
		FScriptData Scripts;
		if (Obj && (*Obj)->Scripts.Num() && ReadRecord(Base ? *Base : Form, R) && CEData::DecodeScripts(R, Scripts)) Owners.Add({ Obj->ToSharedRef(), Scripts.Scripts });
	}
	// Bound forms without their scripts: attached now.
	int32 Attached = 0;
	for (const FFormKey& Form : BoundNow)
	{
		if (!Unattached(Form)) continue;
		State->BoundForms.Remove(Form);
		BindForm(Form);
		++Attached;
		UE_LOG(LogCEWorld, Log, TEXT("Save: %s was bound without its scripts; attached now"), *Form.ToString());
	}
	// Properties saved None that name a form whose scripts weren't attached (the cast failed then, so the game would
	// have had it): what the record says, the form bound as it is cast.
	int32 Filled = 0;
	for (const FOwner& Owner : Owners)
	{
		for (const FScriptAttachment& S : Owner.Scripts)
		{
			if (S.IsRemoved()) continue;
			const TSharedPtr<FScriptInstance> Instance = VM->InstanceAs(Owner.Obj, FName(*S.ScriptName));
			if (!Instance || !Instance->Class) continue;
			for (const FScriptProperty& P : S.Properties)
			{
				if (P.Flags == 3 || P.Value.Type != FScriptPropertyValue::EType::Object || P.Value.Alias >= 0 || P.Value.Form.IsNull()) continue;
				const FScriptClass::FProperty* Prop = Instance->Class->FindProperty(FName(*P.Name));
				if (!Prop || Prop->AutoVariable == INDEX_NONE || !Instance->Variables[Prop->AutoVariable].IsNone()) continue;
				if (!Unattached(P.Value.Form)) continue;
				FScriptValue Value = ToValue(P.Value, Prop->Pex->Type);
				if (Value.IsNone()) continue;
				Instance->Variables[Prop->AutoVariable] = MoveTemp(Value);
				++Filled;
				UE_LOG(LogCEWorld, Log, TEXT("Save: %s.%s was None; now %s"), *S.ScriptName, *P.Name, *P.Value.Form.ToString());
			}
		}
	}
	if (Attached || Filled) UE_LOG(LogCEWorld, Log, TEXT("Save: %d forms' scripts attached, %d properties filled in"), Attached, Filled);
}
