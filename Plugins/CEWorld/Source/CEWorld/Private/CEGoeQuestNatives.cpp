// SPDX-License-Identifier: MIT
// Garden of Eden's quest and game-state functions, from its published declarations: quests (stage, type, priority,
// failure, scenes, topics, aliased locations), quest alias flags (ALFL: read from the quest, and set on the engine's
// copy of it, so alias filling follows), the player and camera, and the VATS / menu state the engine has.
// - Alias flag bits as the Creation Kit documents them: 0x1 reserves, 0x2 optional, 0x4 quest object, 0x8 allow reuse,
//   0x10 allow dead, 0x20 in loaded area, 0x40 essential, 0x80 allow disabled, 0x100 stores text, 0x200 allow reserved,
//   0x400 protected, 0x800 forced from alias, 0x1000 allow destroyed, 0x2000 closest, 0x4000 uses stored text,
//   0x8000 initially disabled, 0x10000 allow cleared, 0x20000 clears name when removed, 0x40000 actors only,
//   0x80000 transient, 0x100000 external alias linked, 0x200000 no pickpocket, 0x400000 data alias,
//   0x1000000 scene optional.
// - VATS has no counterpart in this engine yet: its getters answer as when VATS is closed.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEQuests.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEData/ItemRecords.h"
#include "CEData/QuestRecords.h"
#include "CEData/RecordData.h"
#include "CEData/SceneRecords.h"
#include "CEScript/ScriptVM.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	SV GoeQuestArray(FName Type, TArray<SV> Items)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		A->Items = MoveTemp(Items);
		if (A->Items.Num() > 128) A->Items.SetNum(128);
		return SV::MakeArray(A);
	}
}

void UCEScriptSubsystem::RegisterGoeQuestNatives()
{
	FScriptVM& V = *VM;
	auto Reg = [&V](const TCHAR* Name, FNativeFunction Fn)
	{
		for (const TCHAR* Script : { TEXT("GardenOfEden"), TEXT("GardenOfEden2"), TEXT("GardenOfEden3") }) V.RegisterNative(Script, Name, Fn);
	};
	auto Int = [](const FNativeCall& C, int32 i, int32 Default = 0) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default = false) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Forms = [this](const TArray<FFormKey>& In, FName Type) { TArray<SV> Out; for (const FFormKey& K : In) Out.Add(FormValue(K, Type)); return GoeQuestArray(Type, MoveTemp(Out)); };
	auto Call = [this](const TCHAR* Class, const TCHAR* Function, const SV& Self, TArray<SV> Args = {}) { return CallNativeOn(Class, Function, Self, MoveTemp(Args)); };
	auto Player = [this]() { return FormValue(PlayerReference(), TEXT("Actor")); };

	// ---------------------------------------------------------------- Quests
	auto Record = [this](const FFormKey& Quest) -> FQuestRecord*
	{
		if (!QuestRecord(Quest) || !State) return nullptr;
		const TSharedPtr<FQuestRecord>* R = State->QuestRecords.Find(Quest);
		return R ? R->Get() : nullptr;
	};
	Reg(TEXT("GetQuestCurrentStage"), [this](FNativeCall& C) { FCEQuests* Q = GetQuests(); C.Result = SV::MakeInt(Q ? Q->GetStage(ArgForm(C, 0)) : 0); });
	Reg(TEXT("GetQuestAlreadyRun"), [this](FNativeCall& C) { FCEQuests* Q = GetQuests(); const FFormKey K = ArgForm(C, 0); C.Result = SV::MakeBool(Q && (Q->GetStarts(K) > 0 || Q->IsCompleted(K))); });
	Reg(TEXT("IsQuestFailed"), [this](FNativeCall& C) { FCEQuests* Q = GetQuests(); C.Result = SV::MakeBool(Q && Q->IsFailed(ArgForm(C, 0))); });
	Reg(TEXT("SetQuestFailed"), [this, Bool](FNativeCall& C) { FCEQuests* Q = GetQuests(); if (Q && Bool(C, 1, true)) Q->FailQuest(ArgForm(C, 0)); });
	Reg(TEXT("GetQuestType"), [Record, this](FNativeCall& C) { const FQuestRecord* R = Record(ArgForm(C, 0)); C.Result = SV::MakeInt(R ? R->Type : 0); });
	Reg(TEXT("GetQuestPriority"), [Record, this](FNativeCall& C) { const FQuestRecord* R = Record(ArgForm(C, 0)); C.Result = SV::MakeInt(R ? R->Priority : 0); });
	Reg(TEXT("SetQuestPriority"), [Record, this, Int](FNativeCall& C) { FQuestRecord* R = Record(ArgForm(C, 0)); if (R) R->Priority = uint8(FMath::Clamp(Int(C, 1), 0, 255)); C.Result = SV::MakeBool(R != nullptr); });
	Reg(TEXT("GetQuestEventID"), [Record, this](FNativeCall& C) { const FQuestRecord* R = Record(ArgForm(C, 0)); C.Result = SV::MakeInt(R ? int32(R->EventType) : 0); });
	Reg(TEXT("GetQuestTotalRefsAliased"), [Record, this](FNativeCall& C)
	{
		const FFormKey Quest = ArgForm(C, 0);
		const FQuestRecord* R = Record(Quest);
		FCEQuests* Q = GetQuests();
		int32 N = 0;
		if (R && Q) for (const FQuestRecord::FAlias& A : R->Aliases)
		{
			if (A.Kind == FQuestRecord::FAlias::EKind::Reference) N += !Q->GetAlias(Quest, A.Id).IsNull();
			else if (A.Kind == FQuestRecord::FAlias::EKind::Collection) N += Q->GetCollection(Quest, A.Id).Num();
		}
		C.Result = SV::MakeInt(N);
	});
	Reg(TEXT("GetLocationsAliased"), [Record, this, Forms](FNativeCall& C)
	{
		const FFormKey Quest = ArgForm(C, 0);
		const FQuestRecord* R = Record(Quest);
		FCEQuests* Q = GetQuests();
		TArray<FFormKey> Out;
		if (R && Q) for (const FQuestRecord::FAlias& A : R->Aliases) if (A.Kind == FQuestRecord::FAlias::EKind::Location) { const FFormKey L = Q->GetAlias(Quest, A.Id); if (!L.IsNull()) Out.Add(L); }
		C.Result = Forms(Out, TEXT("Location"));
	});
	// Scenes (SCEN PNAM) and topics (DIAL QNAM) by quest, indexed once.
	struct FIndex { bool bBuilt = false; TMap<FFormKey, TArray<FFormKey>> Scenes, Topics; };
	TSharedRef<FIndex> Index = MakeShared<FIndex>();
	auto Indexed = [this, Index]() -> FIndex&
	{
		if (Index->bBuilt) return *Index;
		Index->bBuilt = true;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return *Index;
		const double Start = FPlatformTime::Seconds();
		for (const FFormKey& F : Data->GetDatabase().GetFormsOfType(Tag("SCEN")))
		{
			FRecordData R;
			FSceneRecord S;
			if (ReadRecord(F, R) && CEData::DecodeScene(R, S) && !S.Quest.IsNull()) Index->Scenes.FindOrAdd(S.Quest).Add(F);
		}
		for (const FFormKey& F : Data->GetDatabase().GetFormsOfType(Tag("DIAL")))
		{
			FRecordData R;
			FString Error;
			if (!Data->GetDatabase().Read(F, R, Error)) continue;
			const FFormKey Q = R.GetFormKey(Tag("QNAM"));
			if (!Q.IsNull()) Index->Topics.FindOrAdd(Q).Add(F);
		}
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: GoE quest scene/topic index built: %d quests with scenes, %d with topics (%.0f ms)"), Index->Scenes.Num(), Index->Topics.Num(), (FPlatformTime::Seconds() - Start) * 1000.0);
		return *Index;
	};
	Reg(TEXT("GetQuestScenes"), [this, Indexed, Forms](FNativeCall& C) { const TArray<FFormKey>* S = Indexed().Scenes.Find(ArgForm(C, 0)); C.Result = Forms(S ? *S : TArray<FFormKey>(), TEXT("Scene")); });
	Reg(TEXT("GetAllQuestTopics"), [this, Indexed, Forms](FNativeCall& C) { const TArray<FFormKey>* T = Indexed().Topics.Find(ArgForm(C, 0)); C.Result = Forms(T ? *T : TArray<FFormKey>(), TEXT("Topic")); });
	Reg(TEXT("GetQuestTopicsBySubtype"), [this, Indexed, Forms, Int](FNativeCall& C)
	{
		// DIAL DATA: flags (u8), category (u8), subtype (u16).
		const TArray<FFormKey>* T = Indexed().Topics.Find(ArgForm(C, 0));
		const int32 Want = Int(C, 1);
		TArray<FFormKey> Out;
		if (T) for (const FFormKey& D : *T) { FRecordData R; uint16 Sub = 0; if (ReadRecord(D, R) && R.Read(Tag("DATA"), 2, Sub) && Sub == Want) Out.Add(D); }
		C.Result = Forms(Out, TEXT("Topic"));
	});
	Reg(TEXT("LogQuestDialogueTopicData"), [this, Indexed](FNativeCall& C)
	{
		const TArray<FFormKey>* T = Indexed().Topics.Find(ArgForm(C, 0));
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: GoE quest %s has %d topics"), *ArgForm(C, 0).ToString(), T ? T->Num() : 0);
	});
	TSharedRef<TMap<FFormKey, FString>> Swf = MakeShared<TMap<FFormKey, FString>>();
	TSharedRef<TMap<FFormKey, FFormKey>> XpGlobal = MakeShared<TMap<FFormKey, FFormKey>>();
	Reg(TEXT("GetQuestSWFFile"), [this, Swf](FNativeCall& C) { C.Result = SV::MakeString(Swf->FindRef(ArgForm(C, 0))); });
	Reg(TEXT("SetQuestSWFFile"), [this, Swf, Str](FNativeCall& C) { if (!ArgForm(C, 0).IsNull()) Swf->Add(ArgForm(C, 0), Str(C, 1)); });
	Reg(TEXT("GetQuestCompleteXPGlobal"), [this, XpGlobal](FNativeCall& C) { C.Result = FormValue(XpGlobal->FindRef(ArgForm(C, 0)), TEXT("GlobalVariable")); });
	Reg(TEXT("SetQuestCompleteXPGlobal"), [this, XpGlobal](FNativeCall& C) { if (!ArgForm(C, 0).IsNull()) XpGlobal->Add(ArgForm(C, 0), ArgForm(C, 1)); });

	// ---------------------------------------------------------------- Quest alias flags
	auto Alias = [this, Record, Int](const FNativeCall& C) -> FQuestRecord::FAlias*
	{
		FQuestRecord* R = Record(ArgForm(C, 0));
		const int32 Id = Int(C, 1, -1);
		return R ? R->Aliases.FindByPredicate([Id](const FQuestRecord::FAlias& A) { return A.Id == Id; }) : nullptr;
	};
	const TPair<const TCHAR*, uint32> AliasFlags[] = {
		{ TEXT("ReservesRef"), 0x1 }, { TEXT("Optional"), 0x2 }, { TEXT("QuestObject"), 0x4 }, { TEXT("AllowReuse"), 0x8 }, { TEXT("AllowDead"), 0x10 },
		{ TEXT("FindLoadedOnly"), 0x20 }, { TEXT("Essential"), 0x40 }, { TEXT("AllowDisabled"), 0x80 }, { TEXT("StoresName"), 0x100 },
		{ TEXT("AllowsReserved"), 0x200 }, { TEXT("Protected"), 0x400 }, { TEXT("ForcedFromAlias"), 0x800 }, { TEXT("AllowsDestroyed"), 0x1000 },
		{ TEXT("FindPlayerClosest"), 0x2000 }, { TEXT("UsesStoredName"), 0x4000 }, { TEXT("InitiallyDisabled"), 0x8000 }, { TEXT("AllowsCleared"), 0x10000 },
		{ TEXT("ClearsNameOnRemove"), 0x20000 }, { TEXT("FindActorsOnly"), 0x40000 }, { TEXT("IsTransient"), 0x80000 }, { TEXT("UsesExternalLink"), 0x100000 },
		{ TEXT("NoPickpocket"), 0x200000 }, { TEXT("IsDataAlias"), 0x400000 }, { TEXT("SceneOptional"), 0x1000000 } };
	for (const TPair<const TCHAR*, uint32>& F : AliasFlags)
	{
		const uint32 Bit = F.Value;
		const FString Name = F.Key;
		Reg(*(TEXT("GetAlias") + Name), [Alias, Bit](FNativeCall& C) { const FQuestRecord::FAlias* A = Alias(C); C.Result = SV::MakeBool(A && (A->Flags & Bit)); });
		Reg(*(TEXT("SetAlias") + Name), [Alias, Bit, Bool](FNativeCall& C)
		{
			FQuestRecord::FAlias* A = Alias(C);
			if (A) { if (Bool(C, 2)) A->Flags |= Bit; else A->Flags &= ~Bit; }
			C.Result = SV::MakeBool(A != nullptr);
		});
	}
	TSharedRef<TMap<FString, FString>> AliasNames = MakeShared<TMap<FString, FString>>();
	Reg(TEXT("GetAliasName"), [this, Alias, AliasNames, Int](FNativeCall& C)
	{
		const FQuestRecord::FAlias* A = Alias(C);
		const FString* N = AliasNames->Find(ArgForm(C, 0).ToString() + FString::Printf(TEXT("#%d"), Int(C, 1)));
		C.Result = SV::MakeString(N ? *N : A ? A->Name : FString());
	});
	Reg(TEXT("SetAliasName"), [this, Alias, AliasNames, Int, Str](FNativeCall& C)
	{
		const FQuestRecord::FAlias* A = Alias(C);
		const FString Key = ArgForm(C, 0).ToString() + FString::Printf(TEXT("#%d"), Int(C, 1));
		const FString Old = AliasNames->Contains(Key) ? AliasNames->FindRef(Key) : A ? A->Name : FString();
		if (A) AliasNames->Add(Key, Str(C, 2));
		C.Result = SV::MakeString(Old);
	});
	Reg(TEXT("GetAliasExternalQuestHexFormID"), [this, Alias](FNativeCall& C)
	{
		const FQuestRecord::FAlias* A = Alias(C);
		C.Result = SV::MakeString(A && !A->ExternalQuest.IsNull() ? FString::Printf(TEXT("%08X"), uint32(FullFormIdOf(FormValue(A->ExternalQuest, TEXT("Quest"))))) : FString());
	});
	Reg(TEXT("GetLinkedExternalAliasID"), [Alias](FNativeCall& C) { const FQuestRecord::FAlias* A = Alias(C); C.Result = SV::MakeInt(A ? A->ExternalAlias : -1); });

	// ---------------------------------------------------------------- The player
	Reg(TEXT("GetPlayerIsInCombat"), [this, Call, Player](FNativeCall& C) { C.Result = SV::MakeBool(Call(TEXT("Actor"), TEXT("IsInCombat"), Player()).AsBool()); });
	Reg(TEXT("GetPlayerBeenAttacked"), [this, Call, Player](FNativeCall& C) { C.Result = SV::MakeBool(Call(TEXT("Actor"), TEXT("IsInCombat"), Player()).AsBool()); });
	Reg(TEXT("GetPlayerSleeping"), [this, Call, Player](FNativeCall& C) { C.Result = SV::MakeBool(Call(TEXT("Actor"), TEXT("GetSleepState"), Player()).AsInt() >= 3); });
	Reg(TEXT("GetPlayerCurrentLocation"), [this, Call, Player](FNativeCall& C) { C.Result = Call(TEXT("ObjectReference"), TEXT("GetCurrentLocation"), Player()); });
	Reg(TEXT("GetPlayerEyeHeight"), [this](FNativeCall& C)
	{
		FVector3f Eye;
		FPlacement P;
		const FFormKey Me = PlayerReference();
		C.Result = SV::MakeFloat(ActorVector && ActorVector(Me, TEXT("Eye"), Eye) && LocateReference(Me, P) ? Eye.Z - P.Position.Z : 0.f);
	});
	Reg(TEXT("GetPlayerArmorRating"), [this](FNativeCall& C)
	{
		// What it wears, with each item's mods.
		const FFormKey Me = PlayerReference();
		const TSharedPtr<const FCEGameData> Data = GameData();
		float Total = 0.f;
		if (Data && ActorQuery)
		{
			for (const FFormKey& I : GoeItems(Me))
			{
				FItemRecordInfo X;
				if (!ActorQuery(Me, TEXT("Equipped"), I) || !CEWorld::ReadItem(*Data, I, X) || X.Kind != EItemKind::Apparel) continue;
				CEWorld::ApplyArmorMods(*Data, X, GetItemMods(Me, I));
				Total += float(X.ArmorRating);
			}
		}
		C.Result = SV::MakeFloat(Total);
	});
	Reg(TEXT("GetPlayerCharGenRace"), [this, Call, Player](FNativeCall& C) { C.Result = Call(TEXT("Actor"), TEXT("GetRace"), Player()); });
	Reg(TEXT("IsPipboyFlashlightOn"), [this](FNativeCall& C) { C.Result = CallNativeOn(TEXT("Game"), TEXT("IsPipboyLightOn"), SV(), {}); if (C.Result.Type == EType::None) C.Result = SV::MakeBool(false); });
	Reg(TEXT("GetIsLooksMenuOpen"), [this](FNativeCall& C) { C.Result = SV::MakeBool(CallNativeOn(TEXT("UI"), TEXT("IsMenuOpen"), SV(), { SV::MakeString(TEXT("LooksMenu")) }).AsBool()); });
	Reg(TEXT("Is3rdPersonVisible"), [this](FNativeCall& C) { C.Result = SV::MakeBool(!(IsFirstPerson && IsFirstPerson())); });
	Reg(TEXT("UsingGamepad"), [this](FNativeCall& C) { C.Result = SV::MakeBool(UsingGamepad && UsingGamepad()); });
	Reg(TEXT("AreHostileActorsNear"), [this](FNativeCall& C)
	{
		FPlacement P;
		const FFormKey Me = PlayerReference();
		bool bAny = false;
		if (FindActorsNear && ActorQuery && LocateReference(Me, P)) for (const FFormKey& A : FindActorsNear(P.Position, 4096.f, false)) if (A != Me && ActorQuery(A, TEXT("Hostile"), Me)) { bAny = true; break; }
		C.Result = SV::MakeBool(bAny);
	});
	Reg(TEXT("GetRenderedActors"), [this, Forms](FNativeCall& C)
	{
		FPlacement P;
		TArray<FFormKey> Out;
		if (FindActorsNear && LocateReference(PlayerReference(), P)) Out = FindActorsNear(P.Position, 1.0e9f, true);
		C.Result = Forms(Out, TEXT("Actor"));
	});
	for (const TCHAR* Off : { TEXT("GetPlayerAIControlledToPos"), TEXT("GetPlayerAIControlledFromPos"), TEXT("GetIsPlayerAIControlled"), TEXT("GetGreetingPlayer"),
		TEXT("GetPlayerSayingHello"), TEXT("IsPlayerGunBlocked"), TEXT("GetPlayerOverAutoAimTarget"), TEXT("GetIsInsideMemoryHUDMode"), TEXT("IsPreNGUpdate"),
		TEXT("GetIsCrosshairModeCrime"), TEXT("GetInActivateMode"), TEXT("CompleteBarterMenuTrade"), TEXT("ClearBarterMenuTradingData") })
	{
		Reg(Off, [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	}
	Reg(TEXT("GetPlayerEverModded"), [this](FNativeCall& C) { C.Result = SV::MakeBool(State && State->ReferenceMods.Num() > 0); });
	Reg(TEXT("CanSaveGame"), [this, Call, Player](FNativeCall& C) { C.Result = SV::MakeBool(!Call(TEXT("Actor"), TEXT("IsInCombat"), Player()).AsBool()); });
	Reg(TEXT("RefreshPipBoyMenuData"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	Reg(TEXT("GetPlayerFacialComplexityTexture"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetPlayerLastPlayedHolotape"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetChargenHUDMode"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	Reg(TEXT("GetDetectionState"), [this](FNativeCall& C)
	{
		// 0 hidden, 1 detected (anyone near who has noticed the player).
		FPlacement P;
		const FFormKey Me = PlayerReference();
		int32 Out = 0;
		if (FindActorsNear && IsDetectedByOf && LocateReference(Me, P)) for (const FFormKey& A : FindActorsNear(P.Position, 4096.f, false)) if (A != Me && IsDetectedByOf(Me, A)) { Out = 1; break; }
		C.Result = SV::MakeInt(Out);
	});
	for (const TCHAR* NoRef : { TEXT("GetMenuTargetContainerRef"), TEXT("GetMenuTargetVendorChestRef"), TEXT("GetVertibirdTravelRef"), TEXT("GetDialogueCameraTarget") })
	{
		Reg(NoRef, [](FNativeCall& C) { C.Result = SV(); });
	}
	Reg(TEXT("GetMenuTargetVendorActor"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetCommandedActor"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetLastCommandLocation"), [this](FNativeCall& C) { SV S = VM->NewStruct(TEXT("GardenOfEden3#CommandLocation")); if (SV* M = FScriptVM::StructMember(S, TEXT("valid"))) *M = SV::MakeBool(false); C.Result = S; });
	Reg(TEXT("RemoveLastUsedPowerArmorFromMap"), [](FNativeCall&) {});
	Reg(TEXT("RemoveGrenadeTrajectory"), [](FNativeCall&) {});
	Reg(TEXT("CenterMenuCursor"), [](FNativeCall&) {});

	// ---------------------------------------------------------------- Camera (the player's eyes and facing)
	auto Eye = [this](FVector3f& Out) { return ActorVector && ActorVector(PlayerReference(), TEXT("Eye"), Out); };
	auto Facing = [this](FVector3f& Out) { return ActorVector && ActorVector(PlayerReference(), TEXT("Forward"), Out); };
	auto Floats = [](const FVector3f& V) { return GoeQuestArray(TEXT("Float"), { SV::MakeFloat(V.X), SV::MakeFloat(V.Y), SV::MakeFloat(V.Z) }); };
	Reg(TEXT("GetCameraPosition"), [Eye, Floats](FNativeCall& C) { FVector3f P; C.Result = Eye(P) ? Floats(P) : GoeQuestArray(TEXT("Float"), {}); });
	Reg(TEXT("GetCameraDirection"), [Facing, Floats](FNativeCall& C) { FVector3f F; C.Result = Facing(F) ? Floats(F) : GoeQuestArray(TEXT("Float"), {}); });
	Reg(TEXT("GetCameraHeading"), [Facing](FNativeCall& C)
	{
		// Degrees clockwise from north (+Y), as GetAngleZ.
		FVector3f F;
		float H = Facing(F) ? FMath::RadiansToDegrees(FMath::Atan2(F.X, F.Y)) : 0.f;
		if (H < 0.f) H += 360.f;
		C.Result = SV::MakeFloat(H);
	});
	auto Target = [this]() { return CrosshairReference ? CrosshairReference() : FFormKey(); };
	Reg(TEXT("GetCameraTargetReference"), [this, Target](FNativeCall& C) { C.Result = FormValue(Target(), TEXT("ObjectReference")); });
	Reg(TEXT("GetLastActivateTargetRef"), [this, Target](FNativeCall& C) { C.Result = FormValue(Target(), TEXT("ObjectReference")); });
	Reg(TEXT("GetCameraTargetPosition"), [this, Target, Floats](FNativeCall& C) { FPlacement P; C.Result = LocateReference(Target(), P) ? Floats(P.Position) : GoeQuestArray(TEXT("Float"), {}); });
	Reg(TEXT("GetCameraTargetModelName"), [this, Target](FNativeCall& C) { FRecordData B; C.Result = SV::MakeString(ReadRecord(ReferenceBase(Target()), B) ? B.GetString(Tag("MODL")) : FString()); });
	TSharedRef<float> Zoom = MakeShared<float>(0.f);
	Reg(TEXT("GetCameraCurrentZoomOffset"), [Zoom](FNativeCall& C) { C.Result = SV::MakeFloat(*Zoom); });
	Reg(TEXT("GetCameraTargetZoomOffset"), [Zoom](FNativeCall& C) { C.Result = SV::MakeFloat(*Zoom); });
	Reg(TEXT("SetCameraTargetZoomOffset"), [Zoom, Int](FNativeCall& C) { *Zoom = float(Int(C, 0)); C.Result = SV::MakeBool(true); });
	Reg(TEXT("GetCrosshairMode"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	Reg(TEXT("GetAspectRatio"), [](FNativeCall& C)
	{
		FVector2D Size(16, 9);
		if (GEngine && GEngine->GameViewport) GEngine->GameViewport->GetViewportSize(Size);
		const int32 W = FMath::RoundToInt(Size.X), H = FMath::RoundToInt(Size.Y);
		const int32 G = FMath::Max(1, int32(FMath::GreatestCommonDivisor(uint32(FMath::Max(W, 1)), uint32(FMath::Max(H, 1)))));
		C.Result = SV::MakeString(FString::Printf(TEXT("%d:%d"), W / G, H / G));
	});

	// ---------------------------------------------------------------- Time
	Reg(TEXT("GetCurrentTime"), [this](FNativeCall& C) { C.Result = SV::MakeFloat(WorldGameHour ? FMath::Fmod(WorldGameHour(), 24.f) : 0.f); });
	Reg(TEXT("GetDayOfWeek"), [this](FNativeCall& C)
	{
		// Days passed counted from the game's first day (a Saturday, 23 October 2287): 0 Sunday.
		const SV Days = CallNativeOn(TEXT("Utility"), TEXT("GetCurrentGameTime"), SV(), {});
		C.Result = SV::MakeInt((6 + int32(FMath::FloorToInt(Days.AsFloat()))) % 7);
	});
	Reg(TEXT("GetCurrentDateAndTimeAsString"), [](FNativeCall& C) { C.Result = SV::MakeString(FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M:%S"))); });

	// ---------------------------------------------------------------- Console, menus, HUD, script info
	TSharedRef<bool> HudSuppressed = MakeShared<bool>(false);
	Reg(TEXT("SuppressHUDMessages"), [HudSuppressed, Bool](FNativeCall& C) { *HudSuppressed = Bool(C, 0, true); });
	Reg(TEXT("IsHUDMessagingSuppressed"), [HudSuppressed](FNativeCall& C) { C.Result = SV::MakeBool(*HudSuppressed); });
	Reg(TEXT("GetConsoleHistory"), [](FNativeCall& C) { C.Result = SV::MakeString(FString()); });
	Reg(TEXT("ClearConsoleHistory"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	Reg(TEXT("SetConsoleHistory"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	Reg(TEXT("GetConsoleSelectableRefs"), [](FNativeCall& C) { C.Result = GoeQuestArray(TEXT("ObjectReference"), {}); });
	Reg(TEXT("GetCurrentConsoleRefIndex"), [](FNativeCall& C) { C.Result = SV::MakeInt(-1); });
	Reg(TEXT("GetScriptObjectTypes"), [](FNativeCall& C) { C.Result = GoeQuestArray(TEXT("String"), {}); });
	Reg(TEXT("LogScriptObjects"), [](FNativeCall&) {});
	Reg(TEXT("RefreshMenu"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	TSharedRef<TMap<FString, int32>> Depths = MakeShared<TMap<FString, int32>>();
	Reg(TEXT("SetMenuPriorityDepth"), [Depths, Str, Int, Bool](FNativeCall& C) { const FString M = Str(C, 0); const int32 Old = Depths->FindRef(M); if (Bool(C, 2, true)) Depths->Add(M, Int(C, 1)); else Depths->Remove(M); C.Result = SV::MakeInt(Old); });
	Reg(TEXT("GetMenuPriorityDepth"), [Depths, Str](FNativeCall& C) { const int32* D = Depths->Find(Str(C, 0)); C.Result = GoeQuestArray(TEXT("Int"), D ? TArray<SV>{ SV::MakeInt(*D) } : TArray<SV>{}); });
	Reg(TEXT("SetBarterMenuSuppressed"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	Reg(TEXT("OpenPipBoyMenu"), [this](FNativeCall& C) { C.Result = SV::MakeBool(OpenMenu && OpenMenu(TEXT("PipboyMenu"))); });
	Reg(TEXT("SetPlayerSneaking"), [this, Call, Player, Bool](FNativeCall& C)
	{
		const bool bWant = Bool(C, 0, true);
		if (bWant != Call(TEXT("Actor"), TEXT("IsSneaking"), Player()).AsBool()) Call(TEXT("Actor"), TEXT("StartSneaking"), Player());
	});
	TSharedRef<TMap<FFormKey, FString>> LoadScreens = MakeShared<TMap<FFormKey, FString>>();
	Reg(TEXT("GetLoadScreenText"), [this, LoadScreens](FNativeCall& C)
	{
		const FFormKey L = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		FRecordData R;
		C.Result = SV::MakeString(LoadScreens->Contains(L) ? LoadScreens->FindRef(L) : Data && ReadRecord(L, R) ? Data->GetText(R, Tag("DESC")) : FString());
	});
	Reg(TEXT("SetLoadScreenText"), [this, LoadScreens, Str](FNativeCall& C) { const FFormKey L = ArgForm(C, 0); if (!L.IsNull()) LoadScreens->Add(L, Str(C, 1)); C.Result = SV::MakeBool(!L.IsNull()); });
	Reg(TEXT("RenderPlayerBody"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	Reg(TEXT("ShowFirstPersonBody"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	Reg(TEXT("IsObstacle"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("SetObstacle"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("IsIgnoredBySandbox"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("GetIsLockPickable"), [this, Int](FNativeCall& C)
	{
		// Lock levels 0 novice, 25 advanced, 50 expert, 75 master, 100 requires terminal / key; perks needed past novice.
		const int32 Level = Int(C, 0);
		C.Result = SV::MakeInt(Level <= 0 ? 1 : Level >= 100 ? 0 : 1);
	});

	// ---------------------------------------------------------------- VATS (closed)
	for (const TCHAR* F : { TEXT("GetVATSMagicTimeSlowdown"), TEXT("GetVATSPlayerMagicTimeSlowdown"), TEXT("GetVATSCriticalCharge"), TEXT("GetVATSCastingAfterKillDelay"),
		TEXT("GetVATSCommandTime"), TEXT("GetVATSPlaybackTime"), TEXT("GetVATSTargetHealthPercent"), TEXT("GetVATSTargetPrecalculatedRemainingHealthPercent") })
	{
		Reg(F, [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });
	}
	for (const TCHAR* F : { TEXT("GetVATSCriticalCount"), TEXT("GetVATSMaxCriticalCount"), TEXT("GetVATSMode") }) Reg(F, [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	for (const TCHAR* F : { TEXT("GetVATSIsFirstAttackExecuted"), TEXT("GetVATSIsFirstAttackFired"), TEXT("GetVATSIsReadyForShutdown"), TEXT("GetVATSWantsStranger") }) Reg(F, [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	for (const TCHAR* F : { TEXT("GetVATSTarget"), TEXT("GetVATSAttacker"), TEXT("GetVATSMysteriousStranger") }) Reg(F, [](FNativeCall& C) { C.Result = SV(); });
	for (const TCHAR* F : { TEXT("SetVATSCriticalCount"), TEXT("SetVATSMaxCriticalCount") }) Reg(F, [Int](FNativeCall& C) { C.Result = SV::MakeInt(Int(C, 0)); });
	Reg(TEXT("SetVATSCriticalCharge"), [](FNativeCall& C) { C.Result = SV::MakeFloat(C.Args.Num() ? C.Args[0].AsFloat() : 0.f); });
}
