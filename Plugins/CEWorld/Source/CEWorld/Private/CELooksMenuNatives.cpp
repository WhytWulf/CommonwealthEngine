// SPDX-License-Identifier: MIT
// LooksMenu's Papyrus API (its Overlays and BodyGen scripts, which mods call to put tattoos on actors and shape their
// bodies), done on the engine's own appearance data: an actor's overlays and body sliders replicate with it like any
// other part of how it looks. Written from the scripts' declarations (Overlays.psc, BodyGen.psc) only.
#include "CEWorld/CEScriptSubsystem.h"
#include "CEScriptState.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/FormDatabase.h"
#include "CEData/LooksMenuBody.h"
#include "CEData/LooksMenuOverlays.h"
#include "CEData/LooksMenuPresets.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;

void UCEScriptSubsystem::RegisterLooksMenuNatives()
{
	FScriptVM& V = *VM;
	using SV = FScriptValue;
	const FName Overlays(TEXT("Overlays")), BodyGen(TEXT("BodyGen"));
	static const FName EntryType(TEXT("Overlays#Entry"));

	auto GameData = [this]() -> TSharedPtr<const FCEGameData>
	{
		UCEWorldSubsystem* World = GetWorld() && GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	};
	// Reads the actor's (argument 0) appearance, lets Change edit it and writes it back if Change says it changed it.
	// LooksMenu keeps each sex's settings apart; here an actor has only its own sex's, so calls for the other sex find
	// nothing and change nothing.
	// An actor never loaded has no look yet: only its BodyGen morphs are kept (State->UnloadedMorphs), as LooksMenu
	// keeps them per actor; its sex from its base.
	auto Unloaded = [this](const FFormKey& Actor, FCEAppearance& Look) -> bool
	{
		if (!State || Actor.IsNull() || FormType(Actor) == 0) return false;
		Look = FCEAppearance();
		Look.bFemale = SexOf(ReferenceBase(Actor)) == 1;
		if (const TMap<FString, float>* Morphs = State->UnloadedMorphs.Find(Actor))
		{
			for (const TPair<FString, float>& M : *Morphs)
			{
				FString Name, Keyword;
				if (!M.Key.Split(TEXT("\n"), &Name, &Keyword)) Name = M.Key;
				Look.SetBodyMorph(Name, M.Value, Keyword.IsEmpty() ? FCEFormRef() : FCEFormRef(CEData::ParseFormKey(Keyword)));
			}
		}
		return true;
	};
	auto Edit = [this, Unloaded](FNativeCall& C, int32 FemaleArg, TFunctionRef<bool(FCEAppearance&)> Change) -> bool
	{
		const FFormKey Actor = C.Args.Num() ? FormOf(C.Args[0].Object) : FFormKey();
		FCEAppearance Look;
		if (Actor.IsNull()) return false;
		if (!ReadAppearance || !ReadAppearance(Actor, Look))
		{
			if (!Unloaded(Actor, Look)) return false;
			if (FemaleArg >= 0 && (!C.Args.IsValidIndex(FemaleArg) || C.Args[FemaleArg].AsBool() != Look.bFemale)) return false;
			if (!Change(Look)) return false;
			TMap<FString, float>& Morphs = State->UnloadedMorphs.FindOrAdd(Actor);
			Morphs.Reset();
			for (const FCEBodyMorph& M : Look.BodyMorphs)
			{
				const FFormKey Keyword = M.Keyword.ToKey();
				Morphs.Add(Keyword.IsNull() ? M.Name : M.Name + TEXT("\n") + Keyword.ToString(), M.Value);
			}
			if (Morphs.IsEmpty()) State->UnloadedMorphs.Remove(Actor);
			return true;
		}
		if (FemaleArg >= 0 && (!C.Args.IsValidIndex(FemaleArg) || C.Args[FemaleArg].AsBool() != Look.bFemale)) return false;
		if (!Change(Look)) return false;
		return WriteAppearance && WriteAppearance(Actor, Look);
	};
	// Reads only.
	auto Read = [this, Unloaded](FNativeCall& C, int32 FemaleArg, FCEAppearance& Look) -> bool
	{
		const FFormKey Actor = C.Args.Num() ? FormOf(C.Args[0].Object) : FFormKey();
		if (Actor.IsNull() || ((!ReadAppearance || !ReadAppearance(Actor, Look)) && !Unloaded(Actor, Look))) return false;
		return FemaleArg < 0 || (C.Args.IsValidIndex(FemaleArg) && C.Args[FemaleArg].AsBool() == Look.bFemale);
	};
	auto Member = [](const SV& Struct, const TCHAR* Name) -> SV
	{
		const SV* M = FScriptVM::StructMember(Struct, FName(Name));
		return M ? *M : SV();
	};
	// An Entry's settings onto a worn overlay (the template resolved to an overlay mod's entry for the sex).
	auto FromEntry = [GameData, Member](const SV& Entry, bool bFemale, FCEOverlay& Out) -> bool
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return false;
		const FString Template = Member(Entry, TEXT("template")).AsString();
		const FLooksOverlay* Found = Data->FindLooksOverlay(Template);
		if (!Found) Found = Data->GetLooksOverlays().FindByPredicate([&](const FLooksOverlay& O) { return O.Id.Equals(Template, ESearchCase::IgnoreCase) && O.Fits(bFemale); });
		if (!Found) return false;
		Out.Key = Found->Key();
		Out.Priority = Member(Entry, TEXT("priority")).AsInt();
		Out.Tint = FLinearColor(Member(Entry, TEXT("red")).AsFloat(), Member(Entry, TEXT("green")).AsFloat(), Member(Entry, TEXT("blue")).AsFloat(), Member(Entry, TEXT("alpha")).AsFloat());
		Out.Offset = FVector2f(Member(Entry, TEXT("offset_u")).AsFloat(), Member(Entry, TEXT("offset_v")).AsFloat());
		Out.Scale = FVector2f(Member(Entry, TEXT("scale_u")).AsFloat(), Member(Entry, TEXT("scale_v")).AsFloat());
		// Unset (zero) scale: as made.
		if (Out.Scale.X == 0.f) Out.Scale.X = 1.f;
		if (Out.Scale.Y == 0.f) Out.Scale.Y = 1.f;
		return true;
	};
	auto ToEntry = [this](const FCEOverlay& O) -> SV
	{
		SV Entry = VM->NewStruct(EntryType);
		auto Set = [&](const TCHAR* Name, SV Value) { if (SV* M = FScriptVM::StructMember(Entry, FName(Name))) *M = MoveTemp(Value); };
		FString Plugin, Id;
		if (!O.Key.Split(TEXT("|"), &Plugin, &Id)) Id = O.Key;
		Set(TEXT("uid"), SV::MakeInt(O.Uid));
		Set(TEXT("priority"), SV::MakeInt(O.Priority));
		Set(TEXT("template"), SV::MakeString(Id));
		Set(TEXT("red"), SV::MakeFloat(O.Tint.R));
		Set(TEXT("green"), SV::MakeFloat(O.Tint.G));
		Set(TEXT("blue"), SV::MakeFloat(O.Tint.B));
		Set(TEXT("alpha"), SV::MakeFloat(O.Tint.A));
		Set(TEXT("offset_u"), SV::MakeFloat(O.Offset.X));
		Set(TEXT("offset_v"), SV::MakeFloat(O.Offset.Y));
		Set(TEXT("scale_u"), SV::MakeFloat(O.Scale.X));
		Set(TEXT("scale_v"), SV::MakeFloat(O.Scale.Y));
		return Entry;
	};

	// Overlays: Add(akActor, isFemale, Entry) -> uid (0 if it couldn't), also written into the entry.
	V.RegisterNative(Overlays, TEXT("Add"), [this, Edit, FromEntry](FNativeCall& C)
	{
		int32 Uid = 0;
		Edit(C, 1, [&](FCEAppearance& Look)
		{
			FCEOverlay O;
			if (C.Args.Num() < 3 || !FromEntry(C.Args[2], Look.bFemale, O)) return false;
			const FString Key = O.Key;
			Uid = Look.AddOverlay(MoveTemp(O));
			UE_LOG(LogCEWorld, Verbose, TEXT("Overlays.Add %s: %s -> uid %d (%d worn)"), *FormOf(C.Args[0].Object).ToString(), *Key, Uid, Look.Overlays.Num());
			return true;
		});
		if (C.Args.Num() >= 3)
		{
			if (SV* M = FScriptVM::StructMember(C.Args[2], TEXT("uid"))) *M = SV::MakeInt(Uid);
		}
		C.Result = SV::MakeInt(Uid);
	});
	V.RegisterNative(Overlays, TEXT("Remove"), [Edit](FNativeCall& C)
	{
		C.Result = SV::MakeBool(Edit(C, 1, [&](FCEAppearance& Look)
		{
			const int32 Uid = C.Args.IsValidIndex(2) ? C.Args[2].AsInt() : 0;
			return Look.Overlays.RemoveAll([Uid](const FCEOverlay& O) { return O.Uid == Uid; }) > 0;
		}));
	});
	V.RegisterNative(Overlays, TEXT("Set"), [Edit, FromEntry](FNativeCall& C)
	{
		C.Result = SV::MakeBool(Edit(C, 1, [&](FCEAppearance& Look)
		{
			FCEOverlay* Worn = C.Args.Num() >= 4 ? Look.FindOverlayByUid(C.Args[2].AsInt()) : nullptr;
			FCEOverlay O;
			if (!Worn || !FromEntry(C.Args[3], Look.bFemale, O)) return false;
			O.Uid = Worn->Uid;
			*Worn = MoveTemp(O);
			return true;
		}));
	});
	V.RegisterNative(Overlays, TEXT("Get"), [Read, ToEntry](FNativeCall& C)
	{
		FCEAppearance Look;
		const FCEOverlay* O = Read(C, 1, Look) && C.Args.IsValidIndex(2) ? Look.FindOverlayByUid(C.Args[2].AsInt()) : nullptr;
		C.Result = O ? ToEntry(*O) : SV();
	});
	V.RegisterNative(Overlays, TEXT("RemoveAll"), [Edit](FNativeCall& C)
	{
		C.Result = SV::MakeBool(Edit(C, 1, [](FCEAppearance& Look) { const bool bAny = Look.Overlays.Num() > 0; Look.Overlays.Reset(); return bAny; }));
	});
	V.RegisterNative(Overlays, TEXT("GetAll"), [Read, ToEntry](FNativeCall& C)
	{
		FCEAppearance Look;
		TSharedPtr<CEScript::FScriptArray> All = MakeShared<CEScript::FScriptArray>();
		All->ElementType = EntryType;
		if (Read(C, 1, Look)) for (const FCEOverlay& O : Look.Overlays) All->Items.Add(ToEntry(O));
		C.Result = SV::MakeArray(All);
	});
	// Changes show as they're made (the appearance replicates and redraws): nothing to update.
	V.RegisterNative(Overlays, TEXT("Update"), [](FNativeCall&) {});
	V.RegisterNative(Overlays, TEXT("ClearAll"), [this](FNativeCall&) { UE_LOG(LogCEWorld, Log, TEXT("Scripts: Overlays.ClearAll isn't supported (overlays live on each actor)")); });

	// BodyGen: body sliders per (morph, keyword); a morph's values under different keywords add up.
	auto KeywordArg = [this](const FNativeCall& C, int32 Index) { return C.Args.IsValidIndex(Index) ? FCEFormRef(FormOf(C.Args[Index].Object)) : FCEFormRef(); };
	V.RegisterNative(BodyGen, TEXT("SetMorph"), [Edit, KeywordArg](FNativeCall& C)
	{
		Edit(C, 1, [&](FCEAppearance& Look)
		{
			if (C.Args.Num() < 5) return false;
			Look.SetBodyMorph(C.Args[2].AsString(), C.Args[4].AsFloat(), KeywordArg(C, 3));
			return true;
		});
	});
	V.RegisterNative(BodyGen, TEXT("GetMorph"), [Read, KeywordArg](FNativeCall& C)
	{
		FCEAppearance Look;
		C.Result = SV::MakeFloat(Read(C, 1, Look) && C.Args.Num() >= 4 ? Look.GetBodyMorph(C.Args[2].AsString(), KeywordArg(C, 3)) : 0.f);
	});
	V.RegisterNative(BodyGen, TEXT("RemoveMorphsByName"), [Edit](FNativeCall& C)
	{
		Edit(C, 1, [&](FCEAppearance& Look)
		{
			const FString Name = C.Args.IsValidIndex(2) ? C.Args[2].AsString() : FString();
			return Look.BodyMorphs.RemoveAll([&](const FCEBodyMorph& M) { return M.Name.Equals(Name, ESearchCase::IgnoreCase); }) > 0;
		});
	});
	V.RegisterNative(BodyGen, TEXT("RemoveMorphsByKeyword"), [Edit, KeywordArg](FNativeCall& C)
	{
		Edit(C, 1, [&](FCEAppearance& Look)
		{
			const FCEFormRef Keyword = KeywordArg(C, 2);
			return Look.BodyMorphs.RemoveAll([&](const FCEBodyMorph& M) { return M.Keyword == Keyword; }) > 0;
		});
	});
	V.RegisterNative(BodyGen, TEXT("RemoveAllMorphs"), [Edit](FNativeCall& C)
	{
		Edit(C, 1, [](FCEAppearance& Look) { const bool bAny = Look.BodyMorphs.Num() > 0; Look.BodyMorphs.Reset(); return bAny; });
	});
	V.RegisterNative(BodyGen, TEXT("GetKeywords"), [this, Read](FNativeCall& C)
	{
		FCEAppearance Look;
		TSharedPtr<CEScript::FScriptArray> Keywords = MakeShared<CEScript::FScriptArray>();
		Keywords->ElementType = TEXT("Keyword");
		if (Read(C, 1, Look) && C.Args.IsValidIndex(2))
		{
			const FString Name = C.Args[2].AsString();
			for (const FCEBodyMorph& M : Look.BodyMorphs)
			{
				if (!M.Name.Equals(Name, ESearchCase::IgnoreCase)) continue;
				// LooksMenu's own (None keyword) shows as None.
				Keywords->Items.Add(M.Keyword.IsNull() ? SV() : SV::MakeObject(VM->InstanceAs(GetObject(M.Keyword.ToKey()), TEXT("Keyword"))));
			}
		}
		C.Result = SV::MakeArray(Keywords);
	});
	V.RegisterNative(BodyGen, TEXT("GetMorphs"), [Read](FNativeCall& C)
	{
		FCEAppearance Look;
		TSharedPtr<CEScript::FScriptArray> Names = MakeShared<CEScript::FScriptArray>();
		Names->ElementType = TEXT("String");
		if (Read(C, 1, Look))
		{
			TArray<FString> Seen;
			for (const FCEBodyMorph& M : Look.BodyMorphs)
			{
				if (Seen.ContainsByPredicate([&](const FString& S) { return S.Equals(M.Name, ESearchCase::IgnoreCase); })) continue;
				Seen.Add(M.Name);
				Names->Items.Add(SV::MakeString(M.Name));
			}
		}
		C.Result = SV::MakeArray(Names);
	});
	// A new BodyGen body: the actor's sliders cleared and a template picked again (with a new seed).
	V.RegisterNative(BodyGen, TEXT("RegenerateMorphs"), [this, Edit, GameData](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Actor = C.Args.Num() ? FormOf(C.Args[0].Object) : FFormKey();
		const FFormKey Base = ActorBaseOf && !Actor.IsNull() ? ActorBaseOf(Actor) : FFormKey();
		if (!Data) return;
		Edit(C, -1, [&](FCEAppearance& Look)
		{
			FRecordData Race;
			FString Error;
			const FString RaceId = Data->GetDatabase().Read(Look.Race.ToKey(), Race, Error) ? Race.GetString(CEData::MakeTag("EDID")) : FString();
			Look.BodyMorphs.Reset();
			for (const TPair<FString, float>& M : Data->GetBodyGen().Pick(Base.IsNull() ? FString() : Base.Plugin.ToString(), Base.LocalId, Look.bFemale, RaceId, FMath::Rand()))
			{
				Look.SetBodyMorph(M.Key, M.Value);
			}
			return true;
		});
	});
	// Morphs set show at once: the body is built again on the next frame however many were set (LooksMenu shows
	// them on UpdateMorphs or the next load). Nothing else to do.
	V.RegisterNative(BodyGen, TEXT("UpdateMorphs"), [](FNativeCall&) {});
	V.RegisterNative(BodyGen, TEXT("ClearAll"), [this](FNativeCall&) { UE_LOG(LogCEWorld, Log, TEXT("Scripts: BodyGen.ClearAll isn't supported (morphs live on each actor)")); });
	V.RegisterNative(BodyGen, TEXT("SetSkinOverride"), [Edit, GameData](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		C.Result = SV::MakeBool(Data && Edit(C, -1, [&](FCEAppearance& Look)
		{
			const FLooksSkin* Skin = C.Args.IsValidIndex(1) ? Data->FindLooksSkin(C.Args[1].AsString()) : nullptr;
			if (!Skin || !Skin->Fits(Look.bFemale)) return false;
			Look.Skin = Skin->Key();
			return true;
		}));
	});
	V.RegisterNative(BodyGen, TEXT("RemoveSkinOverride"), [Edit](FNativeCall& C)
	{
		C.Result = SV::MakeBool(Edit(C, -1, [](FCEAppearance& Look) { const bool bHad = !Look.Skin.IsEmpty(); Look.Skin.Reset(); return bHad; }));
	});
}

bool UCEScriptSubsystem::CallGlobalFromConsole(const FString& Function, const TArray<FString>& Args)
{
	FString ClassName, FunctionName;
	if (!EnsureVM() || !Function.Split(TEXT("."), &ClassName, &FunctionName)) return false;
	const FScriptClass* Class = VM->GetClass(FName(*ClassName));
	const FScriptFunction* F = Class ? Class->FindFunction(FName(*FunctionName), NAME_None) : nullptr;
	if (!F || !F->IsGlobal()) return false;
	TArray<FScriptValue> Values;
	for (int32 i = 0; i < F->Pex->Params.Num(); ++i)
	{
		const FName Type = F->Pex->Params[i].Type;
		const FString Text = Args.IsValidIndex(i) ? Args[i] : FString();
		const FString T = Type.ToString();
		if (Text.IsEmpty() || Text.Equals(TEXT("none"), ESearchCase::IgnoreCase)) Values.Add(FScriptValue());
		else if (T.Equals(TEXT("Int"), ESearchCase::IgnoreCase)) Values.Add(FScriptValue::MakeInt(FCString::Atoi(*Text)));
		else if (T.Equals(TEXT("Float"), ESearchCase::IgnoreCase)) Values.Add(FScriptValue::MakeFloat(FCString::Atof(*Text)));
		else if (T.Equals(TEXT("Bool"), ESearchCase::IgnoreCase)) Values.Add(FScriptValue::MakeBool(Text.ToBool()));
		else if (T.Equals(TEXT("String"), ESearchCase::IgnoreCase)) Values.Add(FScriptValue::MakeString(Text));
		else if (T.Equals(TEXT("Var"), ESearchCase::IgnoreCase))
		{
			// A Var: a number, true/false, else the text.
			if (Text.IsNumeric()) Values.Add(Text.Contains(TEXT(".")) ? FScriptValue::MakeFloat(FCString::Atof(*Text)) : FScriptValue::MakeInt(int32(FCString::Atoi64(*Text))));
			else if (Text.Equals(TEXT("true"), ESearchCase::IgnoreCase) || Text.Equals(TEXT("false"), ESearchCase::IgnoreCase)) Values.Add(FScriptValue::MakeBool(Text.ToBool()));
			else Values.Add(FScriptValue::MakeString(Text));
		}
		else
		{
			FFormKey Form = UCEScriptSubsystem::PlayerReference();
			if (!Text.Equals(TEXT("player"), ESearchCase::IgnoreCase))
			{
				FString Plugin, Id;
				// ("Plugin.esp|id", or the console's own "Plugin.esp:id".)
				Form = Text.Split(TEXT("|"), &Plugin, &Id) || Text.Split(TEXT(":"), &Plugin, &Id, ESearchCase::IgnoreCase, ESearchDir::FromEnd) ? FFormKey(FName(*Plugin), FParse::HexNumber(*Id)) : FFormKey();
			}
			Values.Add(Form.IsNull() ? FScriptValue() : FScriptValue::MakeObject(VM->InstanceAs(GetObject(Form), Type)));
		}
	}
	FScriptVM* Raw = VM.Get();
	VM->Call(nullptr, FName(*FunctionName), MoveTemp(Values), FName(*ClassName), [Raw, Function](const FScriptValue& Result)
	{
		UE_LOG(LogCEWorld, Log, TEXT("cgf %s: %s"), *Function, *Raw->Describe(Result));
	});
	Flush();
	return true;
}
