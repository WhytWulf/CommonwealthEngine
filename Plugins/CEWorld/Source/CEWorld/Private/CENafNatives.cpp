// SPDX-License-Identifier: MIT
// Native Animation Framework's Papyrus API (NAF.psc), NAF Bridge's (NAFBridge.psc: NAF with what AAF's scripts need)
// and its utilities (NAF_Utils.psc), on the engine's own NAF scenes (CENafScenes.h). Written from those scripts'
// declarations and documentation comments only (NAF and NAF Bridge are GPL: their code isn't read). NAF's menus,
// face animations, IK, its own .nanim animations and HUD drawing aren't done: those natives answer as if nothing
// happened.
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CENafData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEScript/ScriptVM.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"

using namespace CEScript;

static TAutoConsoleVariable<bool> CVarNafDryRun(TEXT("ce.Naf.DryRun"), false,
	TEXT("Scenes scripts start are logged (who, which settings) and refused instead of played: for checking what starts them."));
static TAutoConsoleVariable<int32> CVarNafLog(TEXT("ce.Naf.Log"), 0, TEXT("1: log the first call of each NAF native (what NAF's scripts ask)."));

namespace
{
	enum ENafEvent : int32 { NafStart, NafFail, NafEnd, NafEndData, NafPosition, NafTreePosition, NafEventCount };
	const TCHAR* NafEventFunctions[NafEventCount] = { TEXT("SceneStartEvent"), TEXT("SceneFailEvent"), TEXT("SceneEndEvent"),
		TEXT("SceneEndDataEvent"), TEXT("ScenePositionChangeEvent"), TEXT("TreePositionChangeEvent") };
	/** Scene ids' second half: told apart from ids of another session (a scene id kept in a save). */
	const int32 SceneSalt = 0x4E414600 | int32(FPlatformTime::Cycles() & 0xFF);
}

void UCEScriptSubsystem::SendNafEvent(int32 Kind, TFunction<TArray<FScriptValue>()> Args)
{
	NafPendingEvents.Emplace(Kind, MoveTemp(Args));
}

void UCEScriptSubsystem::TickNaf()
{
	UWorld* World = GetWorld();
	if (!World || !VM) return;
	if (!NafScenes.GetData())
	{
		if (const TSharedPtr<const FCEGameData> Data = GameData()) NafScenes.SetData(CENaf::LoadData(*Data));
	}
	NafScenes.Tick(World->GetTimeSeconds(), NafRandom);
	// The event names, from NAF's own script (SceneStartEvent() and the rest): asked once, events wait for them.
	if (!bNafEventNamesAsked && VM->GetClass(TEXT("NAF")))
	{
		bNafEventNamesAsked = true;
		NafEventNames.SetNum(NafEventCount);
		for (int32 k = 0; k < NafEventCount; ++k)
		{
			TWeakObjectPtr<UCEScriptSubsystem> Weak(this);
			VM->Call(nullptr, NafEventFunctions[k], {}, TEXT("NAF"), [Weak, k](const FScriptValue& Name)
			{
				if (Weak.IsValid() && Weak->NafEventNames.IsValidIndex(k)) Weak->NafEventNames[k] = Name.AsString();
			});
		}
	}
	if (NafPendingEvents.Num() && NafEventNames.Num() == NafEventCount && !NafEventNames.ContainsByPredicate([](const FString& S) { return S.IsEmpty(); }))
	{
		TArray<TPair<int32, TFunction<TArray<FScriptValue>()>>> Pending = MoveTemp(NafPendingEvents);
		for (TPair<int32, TFunction<TArray<FScriptValue>()>>& E : Pending) SendExternalEvent(NafEventNames[E.Key], E.Value());
	}
	else if (NafPendingEvents.Num() > 64)
	{
		NafPendingEvents.RemoveAt(0, NafPendingEvents.Num() - 64); // NAF's script isn't there: nobody can be listening
	}
}

void UCEScriptSubsystem::RegisterNafNatives()
{
	// Every NAF native through this: with ce.Naf.Log, each one's first call is logged (scripts that check for NAF).
	struct FLogged
	{
		FScriptVM& VM;
		void RegisterNative(FName Class, FName Function, FNativeFunction Native)
		{
			VM.RegisterNative(Class, Function, [Class, Function, Native = MoveTemp(Native)](FNativeCall& C)
			{
				Native(C);
				static TSet<FName> Seen;
				if (CVarNafLog.GetValueOnGameThread() && !Seen.Contains(Function))
				{
					Seen.Add(Function);
					UE_LOG(LogCEWorld, Log, TEXT("NAF: first call of %s.%s (%d args) -> %s"), *Class.ToString(), *Function.ToString(), C.Args.Num(),
						C.Result.IsNone() ? TEXT("None") : *C.Result.AsString());
				}
			});
		}
	} V{ *VM };
	using SV = FScriptValue;
	const FName NAF(TEXT("NAF")), Bridge(TEXT("NAFBridge")), Utils(TEXT("NAF_Utils"));
	auto Now = [this]() { return GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0; };
	auto Data = [this]() -> const CENaf::FData*
	{
		if (!NafScenes.GetData())
		{
			if (const TSharedPtr<const FCEGameData> Game = GameData()) NafScenes.SetData(CENaf::LoadData(*Game));
		}
		return NafScenes.GetData();
	};

	// ---------------------------------------------------------------- values in and out
	auto SceneIdValue = [this](uint32 Scene)
	{
		SV Id = VM->NewStruct(TEXT("NAF#SceneId"));
		if (SV* M = FScriptVM::StructMember(Id, TEXT("id1"))) *M = SV::MakeInt(int32(Scene));
		if (SV* M = FScriptVM::StructMember(Id, TEXT("id2"))) *M = SV::MakeInt(Scene ? SceneSalt : 0);
		return Id;
	};
	auto SceneOfValue = [](const SV& Id) -> uint32
	{
		const SV* Id1 = FScriptVM::StructMember(Id, TEXT("id1"));
		const SV* Id2 = FScriptVM::StructMember(Id, TEXT("id2"));
		return Id1 && Id2 && Id2->AsInt() == SceneSalt ? uint32(Id1->AsInt()) : 0u;
	};
	auto Actors = [this](const SV& Value)
	{
		TArray<FFormKey> Out;
		if (Value.Array) for (const SV& Item : Value.Array->Items) Out.Add(Item.Object ? FormOf(Item.Object) : FFormKey());
		return Out;
	};
	auto ActorArray = [this](TConstArrayView<FFormKey> Forms)
	{
		TSharedPtr<CEScript::FScriptArray> Array = MakeShared<CEScript::FScriptArray>();
		Array->ElementType = TEXT("Actor");
		for (const FFormKey& F : Forms) Array->Items.Add(FormValue(F, TEXT("Actor")));
		return SV::MakeArray(Array);
	};
	auto StringArray = [](TConstArrayView<FString> Strings)
	{
		TSharedPtr<CEScript::FScriptArray> Array = MakeShared<CEScript::FScriptArray>();
		Array->ElementType = TEXT("String");
		for (const FString& S : Strings) Array->Items.Add(SV::MakeString(S));
		return SV::MakeArray(Array);
	};
	auto Settings = [this](const FNativeCall& C, int32 Index)
	{
		FCENafScenes::FSettings S;
		if (C.Args.Num() <= Index) return S;
		const SV& Value = C.Args[Index];
		auto Member = [&](const TCHAR* Name) -> const SV* { return FScriptVM::StructMember(Value, Name); };
		if (const SV* M = Member(TEXT("position"))) S.Query.Position = M->AsString();
		if (const SV* M = Member(TEXT("duration"))) S.Duration = M->AsFloat();
		if (const SV* M = Member(TEXT("positionRef")); M && M->Object) S.PositionReference = FormOf(M->Object);
		if (const SV* M = Member(TEXT("includeTags"))) S.Query.IncludeTags = M->AsString();
		if (const SV* M = Member(TEXT("excludeTags"))) S.Query.ExcludeTags = M->AsString();
		if (const SV* M = Member(TEXT("requireTags"))) S.Query.RequireTags = M->AsString();
		if (const SV* M = Member(TEXT("ignoreCombat"))) S.bIgnoreCombat = M->AsBool();
		return S;
	};
	auto FullFormId = [this](const FFormKey& Form) -> int32
	{
		const TSharedPtr<const FCEGameData> Game = GameData();
		const FLoadOrder::FEntry* Entry = Game ? Game->GetLoadOrder().Find(Form.Plugin) : nullptr;
		if (!Entry) return int32(Form.LocalId);
		if (Entry->LightIndex != INDEX_NONE) return int32(0xFE000000u | (uint32(Entry->LightIndex) << 12) | (Form.LocalId & 0xFFF));
		return int32((uint32(FMath::Max(Entry->FullIndex, 0)) << 24) | (Form.LocalId & 0xFFFFFF));
	};
	auto FromFullId = [this](uint32 Id) -> FFormKey
	{
		const TSharedPtr<const FCEGameData> Game = GameData();
		if (!Game) return FFormKey();
		const uint32 Index = Id >> 24;
		for (const FLoadOrder::FEntry& Entry : Game->GetLoadOrder().GetEntries())
		{
			const bool bMatch = Index == 0xFE ? Entry.LightIndex == int32((Id >> 12) & 0xFFF) : Entry.FullIndex == int32(Index);
			if (bMatch) return FFormKey(Entry.Name, Index == 0xFE ? (Id & 0xFFF) : (Id & 0xFFFFFF));
		}
		return FFormKey();
	};
	auto IsFemale = [this](const FFormKey& Actor)
	{
		FCENafScenes::FActor Info;
		return NafScenes.Host.Describe && NafScenes.Host.Describe(Actor, Info) && Info.bFemale;
	};

	// A reference's place (game space), heading and base: furniture or a marker a scene is played at.
	NafScenes.Host.ApplyFace = [this](const FFormKey& Actor, const CENaf::FMfgSet* Set)
	{
		TArray<uint8> Values;
		if (Set)
		{
			Values.SetNumZeroed(CEWorld::NumMfgMorphs);
			for (const TPair<int32, uint8>& S : Set->Settings) if (Values.IsValidIndex(S.Key)) Values[S.Key] = S.Value;
		}
		SetFaceExpression(Actor, MoveTemp(Values));
		UE_LOG(LogCEWorld, Log, TEXT("NAF: %s face %s"), *Actor.ToString(), Set ? *Set->Id : TEXT("neutral"));
	};
	NafScenes.Host.Placement = [this](const FFormKey& Reference, FVector3f& Position, float& Heading, FFormKey& Base)
	{
		FPlacement P;
		if (!FindReference(Reference, P)) return false;
		Position = P.Position;
		Heading = P.Rotation.Z;
		FRecordData R;
		Base = ReadRecord(Reference, R) ? R.GetFormKey(CEData::MakeTag("NAME")) : FFormKey();
		return true;
	};

	// Scene events, to the scripts that registered for them (NAF.SceneStartEvent() and the rest name them).
	NafScenes.OnEvent = [this, SceneIdValue, ActorArray, StringArray](FCENafScenes::EEvent Event, uint32 Scene, const TArray<FFormKey>& SceneActors,
		const FString& Position, const FString& TreePosition)
	{
		switch (Event)
		{
		case FCENafScenes::EEvent::Start: SendNafEvent(NafStart, [=]() { return TArray<SV>{ SceneIdValue(Scene) }; }); break;
		case FCENafScenes::EEvent::StartFailed: SendNafEvent(NafFail, [=]() { return TArray<SV>{ SceneIdValue(Scene) }; }); break;
		case FCENafScenes::EEvent::End:
			SendNafEvent(NafEnd, [=]() { return TArray<SV>{ SceneIdValue(Scene) }; });
			SendNafEvent(NafEndData, [=]() { return TArray<SV>{ SceneIdValue(Scene), ActorArray(SceneActors) }; });
			break;
		case FCENafScenes::EEvent::PositionChange:
			SendNafEvent(NafPosition, [=]() { return TArray<SV>{ SceneIdValue(Scene), SV::MakeString(Position) }; });
			break;
		case FCENafScenes::EEvent::TreePositionChange:
			SendNafEvent(NafTreePosition, [=]() { return TArray<SV>{ SceneIdValue(Scene), SV::MakeString(TreePosition), SV::MakeString(Position) }; });
			break;
		}
	};

	// ---------------------------------------------------------------- scenes
	auto StartScene = [this, Now, Actors, Settings, SceneIdValue, Data](FNativeCall& C)
	{
		Data();
		if (CVarNafDryRun.GetValueOnGameThread())
		{
			const TArray<FFormKey> Who = C.Args.Num() ? Actors(C.Args[0]) : TArray<FFormKey>();
			FString Names;
			for (const FFormKey& A : Who) Names += (Names.IsEmpty() ? TEXT("") : TEXT(", ")) + A.ToString();
			// Whether a scene would start (actors loaded, not fighting, positions that fit them): only counted.
			TArray<CENaf::FData::FMatch> Matches;
			const FString Why = NafScenes.Validate(Who, Settings(C, 1), &Matches);
			UE_LOG(LogCEWorld, Log, TEXT("NAF: StartScene requested for %s (dry run: not started; %s)"), *Names,
				Why.IsEmpty() ? *FString::Printf(TEXT("%d positions fit"), Matches.Num()) : *Why);
			SV Result = VM->NewStruct(TEXT("NAF#StartSceneResult"));
			if (SV* M = FScriptVM::StructMember(Result, TEXT("successful"))) *M = SV::MakeBool(false);
			C.Result = Result;
			return;
		}
		const FCENafScenes::FResult R = NafScenes.Start(C.Args.Num() ? Actors(C.Args[0]) : TArray<FFormKey>(), Settings(C, 1), Now(), NafRandom);
		SV Result = VM->NewStruct(TEXT("NAF#StartSceneResult"));
		if (SV* M = FScriptVM::StructMember(Result, TEXT("successful"))) *M = SV::MakeBool(R.bOk);
		if (SV* M = FScriptVM::StructMember(Result, TEXT("id1"))) *M = SV::MakeInt(int32(R.Scene));
		if (SV* M = FScriptVM::StructMember(Result, TEXT("id2"))) *M = SV::MakeInt(R.bOk ? SceneSalt : 0);
		if (!R.bOk) UE_LOG(LogCEWorld, Log, TEXT("NAF: StartScene from a script failed: %s"), *R.Error);
		C.Result = Result;
	};
	V.RegisterNative(NAF, TEXT("StartScene"), StartScene);
	// The walk there isn't done: the actors are put in place at once.
	V.RegisterNative(NAF, TEXT("WalkToAndStartScene"), StartScene);
	V.RegisterNative(NAF, TEXT("StopScene"), [this, Now, SceneOfValue](FNativeCall& C) { if (C.Args.Num()) NafScenes.Stop(SceneOfValue(C.Args[0]), Now()); });
	V.RegisterNative(NAF, TEXT("SetScenePosition"), [this, Now, SceneOfValue](FNativeCall& C)
	{
		C.Result = SV::MakeBool(C.Args.Num() >= 2 && NafScenes.SetPosition(SceneOfValue(C.Args[0]), C.Args[1].AsString(), Now()));
	});
	auto Info = [this, SceneOfValue](const FNativeCall& C, FCENafScenes::FInfo& Out) { return C.Args.Num() && NafScenes.GetInfo(SceneOfValue(C.Args[0]), Out); };
	V.RegisterNative(NAF, TEXT("GetSceneActors"), [Info, ActorArray](FNativeCall& C)
	{
		FCENafScenes::FInfo I;
		Info(C, I);
		C.Result = ActorArray(I.Actors);
	});
	V.RegisterNative(NAF, TEXT("GetSceneHKXs"), [Info, StringArray](FNativeCall& C)
	{
		FCENafScenes::FInfo I;
		Info(C, I);
		C.Result = StringArray(I.Files);
	});
	V.RegisterNative(NAF, TEXT("GetSceneTags"), [Info, StringArray](FNativeCall& C)
	{
		FCENafScenes::FInfo I;
		Info(C, I);
		C.Result = StringArray(I.Tags);
	});
	V.RegisterNative(NAF, TEXT("SetSceneSpeed"), [this, Now, SceneOfValue](FNativeCall& C)
	{
		if (C.Args.Num() >= 2) NafScenes.SetSpeed(SceneOfValue(C.Args[0]), C.Args[1].AsFloat(), Now());
	});
	V.RegisterNative(NAF, TEXT("GetSceneSpeed"), [Info](FNativeCall& C)
	{
		FCENafScenes::FInfo I;
		C.Result = SV::MakeFloat(Info(C, I) ? I.Speed : 0.f);
	});
	V.RegisterNative(NAF, TEXT("GetSceneFromActor"), [this, SceneIdValue](FNativeCall& C)
	{
		C.Result = SceneIdValue(NafScenes.SceneOf(ArgForm(C, 0)));
	});
	V.RegisterNative(NAF, TEXT("IsSceneRunning"), [this, SceneOfValue](FNativeCall& C)
	{
		C.Result = SV::MakeBool(C.Args.Num() && NafScenes.IsRunning(SceneOfValue(C.Args[0])));
	});
	V.RegisterNative(NAF, TEXT("GetSceneProperty"), [this, Info, Now](FNativeCall& C)
	{
		FCENafScenes::FInfo I;
		if (C.Args.Num() < 2 || !Info(C, I)) return; // None
		const FString P = C.Args[1].AsString();
		const double T = Now();
		if (P.Equals(TEXT("HasStarted"), ESearchCase::IgnoreCase)) C.Result = SV::MakeBool(true);
		else if (P.Equals(TEXT("LocationRef"), ESearchCase::IgnoreCase)) C.Result = FormValue(I.LocationReference, TEXT("ObjectReference"));
		else if (P.Equals(TEXT("TotalDuration"), ESearchCase::IgnoreCase)) C.Result = SV::MakeFloat(I.Duration);
		else if (P.Equals(TEXT("RemainingDuration"), ESearchCase::IgnoreCase)) C.Result = SV::MakeFloat(I.EndsAt > 0.0 ? float(I.EndsAt - T) : -1.f);
		else if (P.Equals(TEXT("Status"), ESearchCase::IgnoreCase)) C.Result = SV::MakeInt(1);
		else if (P.Equals(TEXT("SyncStatus"), ESearchCase::IgnoreCase)) C.Result = SV::MakeInt(0);
		else if (P.Equals(TEXT("AnimationTime"), ESearchCase::IgnoreCase)) C.Result = SV::MakeFloat(float((T - I.AnimationStart) * I.Speed));
		else if (P.Equals(TEXT("Position"), ESearchCase::IgnoreCase) || P.Equals(TEXT("PositionID"), ESearchCase::IgnoreCase)) C.Result = SV::MakeString(I.Position);
		else if (P.Equals(TEXT("TreePosition"), ESearchCase::IgnoreCase)) C.Result = SV::MakeString(I.TreePosition);
		else if (P.Equals(TEXT("Animation"), ESearchCase::IgnoreCase)) C.Result = SV::MakeString(I.Animation);
	});
	V.RegisterNative(NAF, TEXT("ValidateSceneParams"), [this, Actors, Settings, Data](FNativeCall& C)
	{
		Data();
		C.Result = SV::MakeString(NafScenes.Validate(C.Args.Num() ? Actors(C.Args[0]) : TArray<FFormKey>(), Settings(C, 1)));
	});
	V.RegisterNative(NAF, TEXT("IsActorUsable"), [this](FNativeCall& C)
	{
		const FFormKey A = ArgForm(C, 0);
		C.Result = SV::MakeBool(!A.IsNull() && !NafUnusable.Contains(A) && !NafScenes.SceneOf(A));
	});
	V.RegisterNative(NAF, TEXT("SetActorUsable"), [this](FNativeCall& C)
	{
		const FFormKey A = ArgForm(C, 0);
		if (A.IsNull()) return;
		if (C.Args.Num() >= 2 && C.Args[1].AsBool()) NafUnusable.Remove(A);
		else NafUnusable.Add(A);
	});
	V.RegisterNative(NAF, TEXT("GetDisableRescaler"), [this](FNativeCall& C) { C.Result = SV::MakeBool(bNafRescalerDisabled); });
	V.RegisterNative(NAF, TEXT("SetDisableRescaler"), [this](FNativeCall& C) { bNafRescalerDisabled = C.Args.Num() && C.Args[0].AsBool(); });
	// A dynamic idle (a clip by file) on one actor where it stands: as a one-actor scene's part, without a scene.
	V.RegisterNative(NAF, TEXT("PlayDynamicIdle"), [this, Now](FNativeCall& C)
	{
		const FFormKey A = ArgForm(C, 0);
		FCENafScenes::FActor Who;
		if (A.IsNull() || C.Args.Num() < 2 || !NafScenes.Host.Describe || !NafScenes.Host.Describe(A, Who) || !NafScenes.Host.Play) return;
		FCENafPlay Play;
		Play.File = C.Args[1].AsString().Replace(TEXT("\\"), TEXT("/")).ToLower();
		if (!Play.File.StartsWith(TEXT("meshes/"))) Play.File = TEXT("meshes/") + Play.File;
		Play.Position = Who.Position;
		Play.Heading = Who.Heading;
		Play.StartEvent = C.Args.Num() >= 3 && !C.Args[2].AsString().IsEmpty() ? C.Args[2].AsString() : FString(TEXT("dyn_ActivationLoop"));
		Play.StopEvent = TEXT("IdleForceDefaultState");
		Play.StartTime = Now();
		NafScenes.Host.Play(A, &Play);
	});
	// Not done: the walk (WalkToAndStartScene doesn't walk), packages (NPCs are held by their scene), the menu, NAF's
	// own animations (.nanim), IK, eyes, face animations and HUD drawing.
	V.RegisterNative(NAF, TEXT("ToggleMenu"), [](FNativeCall&) { UE_LOG(LogCEWorld, Log, TEXT("NAF: the NAF menu isn't done (scenes start from scripts and the naf console command)")); });
	V.RegisterNative(NAF, TEXT("SetPackageOverride"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(NAF, TEXT("ClearPackageOverride"), [](FNativeCall&) {});
	V.RegisterNative(NAF, TEXT("ReEnablePlayerInput"), [](FNativeCall&) {});
	V.RegisterNative(NAF, TEXT("PlayNANIM"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(NAF, TEXT("StopNANIM"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(NAF, TEXT("PlayFaceAnimation"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(NAF, TEXT("SynchronizeAnimations"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	for (const TCHAR* Name : { TEXT("SetIKChainTarget"), TEXT("SetIKChainEnabled"), TEXT("SetEyeCoordOverride"), TEXT("ClearEyeCoordOverride"),
		TEXT("StopFaceAnimation"), TEXT("SetElementPosition"), TEXT("TranslateElementTo"), TEXT("StopElementTranslation"), TEXT("RemoveElement"),
		TEXT("MoveElementToFront"), TEXT("MoveElementToBack"), TEXT("SetElementMask"), TEXT("AttachElementTo") })
	{
		V.RegisterNative(NAF, Name, [](FNativeCall&) {});
	}
	for (const TCHAR* Name : { TEXT("DrawRectangle"), TEXT("DrawText"), TEXT("DrawLine") }) V.RegisterNative(NAF, Name, [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	for (const TCHAR* Name : { TEXT("GetElementWidth"), TEXT("GetElementHeight") }) V.RegisterNative(NAF, Name, [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });
	V.RegisterNative(NAF, TEXT("GetLocalTransform"), [](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Array = MakeShared<CEScript::FScriptArray>();
		Array->ElementType = TEXT("Float");
		for (int32 k = 0; k < 6; ++k) Array->Items.Add(SV::MakeFloat(0.f));
		C.Result = SV::MakeArray(Array);
	});

	// ---------------------------------------------------------------- NAF Bridge (AAF's API on NAF)
	V.RegisterNative(Bridge, TEXT("GetPositionInstalled"), [Data](FNativeCall& C)
	{
		const CENaf::FData* D = Data();
		C.Result = SV::MakeBool(D && C.Args.Num() && D->Positions.Contains(C.Args[0].AsString().ToLower()));
	});
	V.RegisterNative(Bridge, TEXT("ValidateSceneParamsIgnoreInScene"), [this, Actors, Settings, Data](FNativeCall& C)
	{
		Data();
		FString Error = NafScenes.Validate(C.Args.Num() ? Actors(C.Args[0]) : TArray<FFormKey>(), Settings(C, 1));
		if (Error.Contains(TEXT("already in a scene"))) Error.Reset();
		C.Result = SV::MakeString(Error);
	});
	V.RegisterNative(Bridge, TEXT("FindPositionBySceneSettings"), [this, Actors, Settings, Data](FNativeCall& C)
	{
		Data();
		TArray<CENaf::FData::FMatch> Matches;
		const FString Error = NafScenes.Validate(C.Args.Num() ? Actors(C.Args[0]) : TArray<FFormKey>(), Settings(C, 1), &Matches);
		C.Result = SV::MakeString(Error.IsEmpty() && Matches.Num() ? Matches[NafRandom.RandHelper(Matches.Num())].Position->Id : FString());
	});
	V.RegisterNative(Bridge, TEXT("ApplyEquipmentSet"), [this, Data](FNativeCall& C)
	{
		const CENaf::FData* D = Data();
		const CENaf::FEquipmentSet* Set = D && C.Args.Num() >= 2 ? D->EquipmentSets.Find(C.Args[1].AsString().ToLower()) : nullptr;
		const FFormKey A = ArgForm(C, 0);
		if (Set && !A.IsNull() && NafScenes.Host.ApplyEquipmentSet) NafScenes.Host.ApplyEquipmentSet(A, *Set);
		C.Result = SV::MakeBool(Set != nullptr);
	});
	// Morph sets (body sliders) aren't modelled: they "apply".
	V.RegisterNative(Bridge, TEXT("ApplyMorphSet"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(Bridge, TEXT("CompleteWalkForActor"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(Bridge, TEXT("CompleteWalkForScene"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(Bridge, TEXT("GetFurnitureList"), [](FNativeCall& C) { if (C.Args.Num()) C.Result = C.Args[0]; });
	V.RegisterNative(Bridge, TEXT("CutFormList"), [](FNativeCall& C) { if (C.Args.Num()) C.Result = C.Args[0]; });
	V.RegisterNative(Bridge, TEXT("GetOverlay"), [](FNativeCall&) {}); // None: overlays come from LooksMenu data
	V.RegisterNative(Bridge, TEXT("isPreCulled"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Bridge, TEXT("Is3rdPersonVisible"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(Bridge, TEXT("GetLoaded3dFlags"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	for (const TCHAR* Name : { TEXT("MovePlayerToPosition"), TEXT("Update3dFlags"), TEXT("UpdateReference3D"), TEXT("ClearAll3DUpdateFlags"),
		TEXT("Load3d"), TEXT("Update3DPosition") })
	{
		V.RegisterNative(Bridge, Name, [](FNativeCall&) {});
	}

	// ---------------------------------------------------------------- NAF_Utils
	auto Tags = [](const FString& S) { return CENaf::SplitList(S); };
	V.RegisterNative(Utils, TEXT("RemoveAllChar"), [](FNativeCall& C)
	{
		FString S = C.Args.Num() ? C.Args[0].AsString() : FString();
		const FString Ch = C.Args.Num() >= 2 ? C.Args[1].AsString() : FString();
		if (!Ch.IsEmpty()) S.ReplaceInline(*Ch, TEXT(""), ESearchCase::CaseSensitive);
		C.Result = SV::MakeString(S);
	});
	// Actor arrays packed as comma separated form IDs (hex, as the game numbers them).
	V.RegisterNative(Utils, TEXT("CacheActorsToString"), [Actors, FullFormId](FNativeCall& C)
	{
		TArray<FString> Ids;
		for (const FFormKey& A : C.Args.Num() ? Actors(C.Args[0]) : TArray<FFormKey>()) if (!A.IsNull()) Ids.Add(FString::Printf(TEXT("%08X"), uint32(FullFormId(A))));
		C.Result = SV::MakeString(FString::Join(Ids, TEXT(",")));
	});
	auto Unpack = [FromFullId](const FString& Packed)
	{
		TArray<FFormKey> Out;
		for (const FString& Id : CENaf::SplitList(Packed))
		{
			const FFormKey K = FromFullId(uint32(FCString::Strtoui64(*Id, nullptr, 16)));
			if (!K.IsNull()) Out.Add(K);
		}
		return Out;
	};
	V.RegisterNative(Utils, TEXT("GetActorsFromString"), [Unpack, ActorArray](FNativeCall& C) { C.Result = ActorArray(Unpack(C.Args.Num() ? C.Args[0].AsString() : FString())); });
	V.RegisterNative(Utils, TEXT("SwapActorsAtIndices"), [Actors, ActorArray](FNativeCall& C)
	{
		TArray<FFormKey> A = C.Args.Num() ? Actors(C.Args[0]) : TArray<FFormKey>();
		const int32 i = C.Args.Num() >= 2 ? C.Args[1].AsInt() : -1, j = C.Args.Num() >= 3 ? C.Args[2].AsInt() : -1;
		if (A.IsValidIndex(i) && A.IsValidIndex(j)) A.Swap(i, j);
		C.Result = ActorArray(A);
	});
	V.RegisterNative(Utils, TEXT("RotateFirstFemaleToNullIndexAtArray"), [Actors, ActorArray, IsFemale](FNativeCall& C)
	{
		TArray<FFormKey> A = C.Args.Num() ? Actors(C.Args[0]) : TArray<FFormKey>();
		const int32 First = A.IndexOfByPredicate([&](const FFormKey& K) { return IsFemale(K); });
		if (First > 0) A.Swap(0, First);
		C.Result = ActorArray(A);
	});
	V.RegisterNative(Utils, TEXT("GetActorsInRange"), [this, ActorArray](FNativeCall& C)
	{
		const FFormKey From = ArgForm(C, 0);
		FVector3f Where;
		float Heading;
		FFormKey Base;
		TArray<FFormKey> Found;
		if (!From.IsNull() && FindActorsNear && NafScenes.Host.Placement && NafScenes.Host.Placement(From, Where, Heading, Base))
		{
			Found = FindActorsNear(Where, C.Args.Num() >= 2 ? C.Args[1].AsFloat() : 0.f, C.Args.Num() >= 3 && C.Args[2].AsBool());
		}
		C.Result = ActorArray(Found);
	});
	V.RegisterNative(Utils, TEXT("CacheFormlistToString"), [this, FullFormId](FNativeCall& C)
	{
		TArray<FString> Ids;
		const FFormKey List = ArgForm(C, 0);
		if (const TArray<FFormKey>* Added = State->ListAdded.Find(List)) for (const FFormKey& F : *Added) Ids.Add(FString::Printf(TEXT("%08X"), uint32(FullFormId(F))));
		C.Result = SV::MakeString(FString::Join(Ids, TEXT(",")));
	});
	V.RegisterNative(Utils, TEXT("FillFormlistFromString"), [this, Unpack](FNativeCall& C)
	{
		const FFormKey List = ArgForm(C, 0);
		if (List.IsNull()) return;
		TArray<FFormKey>& Added = State->ListAdded.FindOrAdd(List);
		Added.Reset();
		for (const FFormKey& F : Unpack(C.Args.Num() >= 2 ? C.Args[1].AsString() : FString())) Added.AddUnique(F);
	});
	V.RegisterNative(Utils, TEXT("GetEquipmentFromString"), [this, Unpack](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Array = MakeShared<CEScript::FScriptArray>();
		Array->ElementType = TEXT("Form");
		for (const FFormKey& F : Unpack(C.Args.Num() ? C.Args[0].AsString() : FString()))
		{
			FRecordData R;
			if (ReadRecord(F, R) && (R.Type == CEData::MakeTag("ARMO") || R.Type == CEData::MakeTag("WEAP") || R.Type == CEData::MakeTag("ALCH"))) Array->Items.Add(FormValue(F, TEXT("Form")));
		}
		C.Result = SV::MakeArray(Array);
	});
	// INI writes go to the engine's own copy (Saved/NAF/<file>): the game's files are never written.
	V.RegisterNative(Utils, TEXT("SetINISettingToFile"), [](FNativeCall& C)
	{
		if (C.Args.Num() < 4) { C.Result = SV::MakeBool(false); return; }
		const FString File = FPaths::Combine(FCEGameData::SavedDir(), TEXT("NAF"), FPaths::GetCleanFilename(C.Args[0].AsString()));
		GConfig->SetString(*C.Args[1].AsString(), *C.Args[2].AsString(), *C.Args[3].AsString(), File);
		GConfig->Flush(false, File);
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(Utils, TEXT("JoinStringArray"), [](FNativeCall& C)
	{
		TArray<FString> Parts;
		if (C.Args.Num() && C.Args[0].Array) for (const SV& S : C.Args[0].Array->Items) Parts.Add(S.AsString());
		C.Result = SV::MakeString(FString::Join(Parts, C.Args.Num() >= 2 ? *C.Args[1].AsString() : TEXT(",")));
	});
	V.RegisterNative(Utils, TEXT("AddKeywordToActors"), [this, Actors](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 1);
		if (K.IsNull() || !C.Args.Num()) return;
		for (const FFormKey& A : Actors(C.Args[0]))
		{
			if (TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(A)) Removed->Remove(K);
			State->KeywordsAdded.FindOrAdd(A).Add(K);
		}
	});
	V.RegisterNative(Utils, TEXT("RemoveKeywordFromActors"), [this, Actors](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 1);
		if (K.IsNull() || !C.Args.Num()) return;
		for (const FFormKey& A : Actors(C.Args[0]))
		{
			if (TSet<FFormKey>* Added = State->KeywordsAdded.Find(A)) Added->Remove(K);
			State->KeywordsRemoved.FindOrAdd(A).Add(K);
		}
	});
	V.RegisterNative(Utils, TEXT("NormalizeTag"), [](FNativeCall& C)
	{
		const FString S = C.Args.Num() ? C.Args[0].AsString() : FString();
		C.Result = SV::MakeString(S.Equals(TEXT("None"), ESearchCase::IgnoreCase) ? FString() : S);
	});
	V.RegisterNative(Utils, TEXT("ContainsPlayer"), [Actors](FNativeCall& C)
	{
		C.Result = SV::MakeBool(C.Args.Num() && Actors(C.Args[0]).Contains(UCEScriptSubsystem::PlayerReference()));
	});
	// None and repeats out; actors with any of the blocked keywords out.
	V.RegisterNative(Utils, TEXT("FilterActorsByBlockedKeywords"), [this, Actors, ActorArray](FNativeCall& C)
	{
		TArray<FFormKey> Blocked;
		if (C.Args.Num() >= 2 && C.Args[1].Array) for (const SV& K : C.Args[1].Array->Items) if (K.Object) Blocked.Add(FormOf(K.Object));
		TArray<FFormKey> Out;
		for (const FFormKey& A : C.Args.Num() ? Actors(C.Args[0]) : TArray<FFormKey>())
		{
			if (A.IsNull() || Out.Contains(A)) continue;
			const TSet<FFormKey>* Added = State->KeywordsAdded.Find(A);
			if (Added && Blocked.ContainsByPredicate([&](const FFormKey& K) { return Added->Contains(K); })) continue;
			Out.Add(A);
		}
		C.Result = ActorArray(Out);
	});
	V.RegisterNative(Utils, TEXT("IsFemale"), [this, IsFemale](FNativeCall& C) { C.Result = SV::MakeBool(IsFemale(ArgForm(C, 0))); });
	V.RegisterNative(Utils, TEXT("AddTag"), [Tags](FNativeCall& C)
	{
		TArray<FString> T = Tags(C.Args.Num() ? C.Args[0].AsString() : FString());
		const FString New = C.Args.Num() >= 2 ? C.Args[1].AsString().TrimStartAndEnd() : FString();
		if (!New.IsEmpty() && !T.ContainsByPredicate([&](const FString& X) { return X.Equals(New, ESearchCase::IgnoreCase); })) T.Add(New);
		C.Result = SV::MakeString(FString::Join(T, TEXT(",")));
	});
	V.RegisterNative(Utils, TEXT("RemoveTag"), [Tags](FNativeCall& C)
	{
		TArray<FString> T = Tags(C.Args.Num() ? C.Args[0].AsString() : FString());
		const FString Gone = C.Args.Num() >= 2 ? C.Args[1].AsString().TrimStartAndEnd() : FString();
		const int32 Mode = C.Args.Num() >= 3 ? C.Args[2].AsInt() : 1;
		auto Is = [&](const FString& X) { return X.Equals(Gone, ESearchCase::IgnoreCase); };
		if (Mode == 1) T.RemoveAll(Is);
		else if (Mode == 0) { const int32 i = T.IndexOfByPredicate(Is); if (i != INDEX_NONE) T.RemoveAt(i); }
		else { for (int32 i = T.Num() - 1; i >= 0; --i) if (Is(T[i])) { T.RemoveAt(i); break; } }
		C.Result = SV::MakeString(FString::Join(T, TEXT(",")));
	});
	V.RegisterNative(Utils, TEXT("ContainsTag"), [Tags](FNativeCall& C)
	{
		const FString Want = C.Args.Num() >= 2 ? C.Args[1].AsString().TrimStartAndEnd() : FString();
		C.Result = SV::MakeBool(Tags(C.Args.Num() ? C.Args[0].AsString() : FString()).ContainsByPredicate([&](const FString& X) { return X.Equals(Want, ESearchCase::IgnoreCase); }));
	});
	V.RegisterNative(Utils, TEXT("ToHexString"), [](FNativeCall& C) { C.Result = SV::MakeString(FString::Printf(TEXT("%08X"), uint32(C.Args.Num() ? C.Args[0].AsInt() : 0))); });
	V.RegisterNative(Utils, TEXT("FromHexString"), [](FNativeCall& C)
	{
		FString S = C.Args.Num() ? C.Args[0].AsString().TrimStartAndEnd() : FString();
		if (S.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) S.RightChopInline(2);
		C.Result = SV::MakeInt(int32(uint32(FCString::Strtoui64(*S, nullptr, 16))));
	});
}
