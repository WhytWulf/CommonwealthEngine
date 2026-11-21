// SPDX-License-Identifier: MIT
// High Heels System's Papyrus API (HHS.psc: an F4SE plugin's natives), on the engine's own high heels (CEHighHeels.h):
// scripts give an actor a height of its own, take it away, or stop and restart its height (scenes where the feet must
// be on the ground). The characters read these changes each tick and replicate them. Written from the script's
// declarations only: what the natives return beyond their declared types (SetFloatHeight's code) is our choice.
// Its in-game height editor (hotkeys writing new height files) and its per-bone fixes aren't done: those natives answer
// as if nothing changed.
#include "CEWorld/CEScriptSubsystem.h"
#include "CEScriptState.h"
#include "CEWorld/CEHighHeels.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;

const FCEHeelOverride* UCEScriptSubsystem::FindHeelOverride(const FFormKey& Reference) const
{
	return State ? State->HeelOverrides.Find(Reference) : nullptr;
}

void UCEScriptSubsystem::RegisterHighHeelsNatives()
{
	FScriptVM& V = *VM;
	using SV = FScriptValue;
	const FName HHS(TEXT("HHS"));
	auto Actor = [this](const FNativeCall& C) { return C.Args.Num() ? FormOf(C.Args[0].Object) : FFormKey(); };
	// The height it has now (game units): its own from scripts, else its shoes'.
	auto Height = [this](const FFormKey& Reference) -> float
	{
		const FCEHeelOverride* O = State->HeelOverrides.Find(Reference);
		if (O && O->Height >= 0.f) return O->Height;
		return WornHeelHeight ? WornHeelHeight(Reference) : 0.f;
	};
	auto SetStopped = [this](const FFormKey& Reference, bool bStop) -> bool
	{
		if (Reference.IsNull()) return false;
		FCEHeelOverride& O = State->HeelOverrides.FindOrAdd(Reference);
		const bool bChanged = O.bStopped != bStop;
		O.bStopped = bStop;
		return bChanged;
	};

	V.RegisterNative(HHS, TEXT("IsValidF4SE_HHS"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	// The version its script reports (GetCurrentVersion_HHS).
	V.RegisterNative(HHS, TEXT("GetVersion_HHS"), [](FNativeCall& C) { C.Result = SV::MakeFloat(1.8f); });
	V.RegisterNative(HHS, TEXT("GetFloatHeight_HHS"), [Actor, Height](FNativeCall& C)
	{
		const FFormKey A = Actor(C);
		C.Result = SV::MakeFloat(A.IsNull() ? 0.f : Height(A));
	});
	V.RegisterNative(HHS, TEXT("SetFloatHeight_HHS"), [this, Actor](FNativeCall& C)
	{
		const FFormKey A = Actor(C);
		if (A.IsNull() || C.Args.Num() < 2) { C.Result = SV::MakeInt(0); return; }
		State->HeelOverrides.FindOrAdd(A).Height = C.Args[1].AsFloat();
		UE_LOG(LogCEWorld, Log, TEXT("High heels: %s set to %.1f by a script"), *A.ToString(), C.Args[1].AsFloat());
		C.Result = SV::MakeInt(1);
	});
	V.RegisterNative(HHS, TEXT("RemoveHeight_HHS"), [this, Actor](FNativeCall& C)
	{
		FCEHeelOverride* O = State->HeelOverrides.Find(Actor(C));
		const bool bHad = O && O->Height >= 0.f;
		if (O) O->Height = -1.f;
		C.Result = SV::MakeBool(bHad);
	});
	V.RegisterNative(HHS, TEXT("HasHeight_HHS"), [Actor, Height](FNativeCall& C)
	{
		const FFormKey A = Actor(C);
		C.Result = SV::MakeBool(!A.IsNull() && Height(A) != 0.f);
	});
	V.RegisterNative(HHS, TEXT("HasOverride_HHS"), [this, Actor](FNativeCall& C)
	{
		const FCEHeelOverride* O = State->HeelOverrides.Find(Actor(C));
		C.Result = SV::MakeBool(O && O->Height >= 0.f);
	});
	V.RegisterNative(HHS, TEXT("IsStop_HHS"), [this, Actor](FNativeCall& C)
	{
		const FCEHeelOverride* O = State->HeelOverrides.Find(Actor(C));
		C.Result = SV::MakeBool(O && O->bStopped);
	});
	// Stopping and restarting: the plain pair and the pair animation frameworks' patches use (AAF, NAF) do the same.
	for (const TCHAR* Name : { TEXT("StopHeight_HHS"), TEXT("StopHeightAAF_HHS") })
	{
		V.RegisterNative(HHS, Name, [Actor, SetStopped](FNativeCall& C) { C.Result = SV::MakeBool(SetStopped(Actor(C), true)); });
	}
	for (const TCHAR* Name : { TEXT("StartHeight_HHS"), TEXT("StartHeightAAF_HHS") })
	{
		V.RegisterNative(HHS, Name, [Actor, SetStopped](FNativeCall& C) { C.Result = SV::MakeBool(SetStopped(Actor(C), false)); });
	}
	V.RegisterNative(HHS, TEXT("StartStopPlayer_HHS"), [this](FNativeCall&)
	{
		FCEHeelOverride& O = State->HeelOverrides.FindOrAdd(PlayerReference());
		O.bStopped = !O.bStopped;
	});
	V.RegisterNative(HHS, TEXT("IsSwimming_HHS"), [this, Actor](FNativeCall& C)
	{
		C.Result = SV::MakeBool(IsSwimming && IsSwimming(Actor(C)));
	});
	// Whether a piece of furniture drops the height of who sits in it (the settings' furniture keywords).
	V.RegisterNative(HHS, TEXT("HasKeywordException_HHS"), [this, Actor](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Reference = Actor(C);
		if (!Data || Reference.IsNull()) { C.Result = SV::MakeBool(false); return; }
		const FCEHeelSettings Settings = CEWorld::ReadHeelSettings(*Data);
		TArray<FString> Keywords;
		FRecordData R;
		for (FFormKey Form = Reference, Next; !Form.IsNull(); Form = Next)
		{
			Next = FFormKey();
			if (!ReadRecord(Form, R)) break;
			const TConstArrayView<uint8> K = R.Get(CEData::MakeTag("KWDA"));
			for (int32 o = 0; o + 4 <= K.Num(); o += 4)
			{
				uint32 Id;
				FMemory::Memcpy(&Id, K.GetData() + o, 4);
				FRecordData Keyword;
				if (ReadRecord(R.ResolveFormId(Id), Keyword)) Keywords.Add(Keyword.GetString(CEData::MakeTag("EDID")));
			}
			if (Form == Reference) Next = R.GetFormKey(CEData::MakeTag("NAME")); // then its base
		}
		C.Result = SV::MakeBool(Settings.FurnitureMode != 0 && (Settings.FurnitureMode == 2 || Settings.DropsIn(true, Keywords)));
	});
	V.RegisterNative(HHS, TEXT("HasTagAAF_HHS"), [this](FNativeCall& C)
	{
		// Scenes tagged to keep heights on (the settings' AAF tag list).
		TMap<FString, FString>& Settings = McmSettings(TEXT("FO4HHS"));
		const FString* Tags = Settings.Find(TEXT("stagaaf:main"));
		TArray<FString> List;
		if (Tags) Tags->ParseIntoArray(List, TEXT(","));
		const FString Tag = C.Args.Num() ? C.Args[0].AsString().TrimStartAndEnd() : FString();
		C.Result = SV::MakeBool(List.ContainsByPredicate([&](const FString& T) { return T.TrimStartAndEnd().Equals(Tag, ESearchCase::IgnoreCase); }));
	});
	// Not done: the in-game height editor and per-bone fixes (no game files are written; the bone fixes need the
	// skeleton adjustments it ships). They change nothing and say so.
	for (const TCHAR* Name : { TEXT("StartStopAllActorsInCell_HHS"), TEXT("ActivateEdit_HHS"), TEXT("ChangeRefr_HHS"), TEXT("CreateHeight_HHS"),
		TEXT("DeleteHeight_HHS"), TEXT("IncrementHeight_HHS"), TEXT("DecrementHeight_HHS") })
	{
		V.RegisterNative(HHS, Name, [](FNativeCall&) {});
	}
	V.RegisterNative(HHS, TEXT("EnableFix"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(HHS, TEXT("DisableFix"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(HHS, TEXT("GetSAFVersion_HHS"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(HHS, TEXT("GetTransform_HHS"), [](FNativeCall& C) { C.Result = SV::MakeFloat(0.f); });
	V.RegisterNative(HHS, TEXT("SetTransform_HHS"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(HHS, TEXT("ResetTransform_HHS"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
}
