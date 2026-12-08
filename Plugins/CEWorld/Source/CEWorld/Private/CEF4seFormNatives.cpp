// SPDX-License-Identifier: MIT
// More of F4SE's own additions to the game's script classes, and SUP F4SE's string and clock helpers, done by the
// engine from their declarations and their callers' use of them (F4SE and its plugins are never loaded):
// - Form: GetKeywords, Get/SetWorldModelPath (a set path is remembered and answered; models already drawn stay).
// - DefaultObject get/set (DFOB; a set one is answered from then on).
// - ActorBase: GetHeadParts, Get/SetBodyWeight (MWGT; set is answered, the body isn't reshaped), GetLevelExact,
//   GetTemplate, IsInvulnerable.
// - MiscObject, Component, ConstructibleObject: components, scrap items and recipe data from their records.
// - ObjectMod.GetPropertyModifiers (OMOD DATA properties).
// - Game: GetInstalledPlugins / GetInstalledLightPlugins, warning / error (logged), IsFastTravelEnabled,
//   GetRealHoursPassed, and the visual / precache switches the prologue uses (nothing to do here).
// - FavoritesManager: the player's favourites; tagged forms remembered.
// - SUP_F4SE: SplitStringEx, StringFindSubString (end inclusive, -1 to the end), StringContains, StringReplace
//   (iRequest 0: the first, else all), GetUserTime (year, month, day, hour, minute, second), GetUserTimeStamp (Unix
//   seconds as text), FormListToArray.
// - InstanceData (an Owner: a reference and an equip slot): an actor's equipped weapon as it is (record, fitted mods,
//   script edits), or a weapon reference's base. Keywords, magazine size and speed can be set: the edits sit in the
//   script state per (holder, weapon) and the holder's character applies them wherever it reads its weapon.

#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/ItemRecords.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"
#include "HAL/PlatformTime.h"
#include "Misc/DateTime.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;

	SV Array(const TCHAR* Type, TArray<SV> Items)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = Type;
		Out->Items = MoveTemp(Items);
		return SV::MakeArray(Out);
	}

	/** Form ids packed in a field (KWDA, PNAM). */
	TArray<FFormKey> FormIds(const FRecordData& R, uint32 Field)
	{
		TArray<FFormKey> Out;
		for (int32 i = 0; i < R.Count(Field); ++i)
		{
			const TConstArrayView<uint8> B = R.Get(Field, i);
			for (int32 o = 0; o + 4 <= B.Num(); o += 4)
			{
				uint32 Id;
				FMemory::Memcpy(&Id, B.GetData() + o, 4);
				if (const FFormKey K = R.ResolveFormId(Id); !K.IsNull()) Out.Add(K);
			}
		}
		return Out;
	}

	/** (form, count) pairs of 8 bytes (CVPA, FVPA). */
	TArray<TPair<FFormKey, int32>> FormCounts(const FRecordData& R, uint32 Field)
	{
		TArray<TPair<FFormKey, int32>> Out;
		const TConstArrayView<uint8> B = R.Get(Field);
		for (int32 o = 0; o + 8 <= B.Num(); o += 8)
		{
			uint32 Id;
			int32 Count;
			FMemory::Memcpy(&Id, B.GetData() + o, 4);
			FMemory::Memcpy(&Count, B.GetData() + o + 4, 4);
			Out.Emplace(R.ResolveFormId(Id), Count);
		}
		return Out;
	}
}

void UCEScriptSubsystem::RegisterF4seFormNatives()
{
	FScriptVM& V = *VM;
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Int = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : 0; };
	auto Bool = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) && C.Args[i].AsBool(); };
	auto Forms = [this](const TCHAR* Type, const TArray<FFormKey>& Keys)
	{
		TArray<SV> Items;
		for (const FFormKey& K : Keys) Items.Add(FormValue(K, Type));
		return Array(Type, MoveTemp(Items));
	};
	auto Struct = [this](const TCHAR* Type, TFunctionRef<void(TFunctionRef<void(const TCHAR*, SV)>)> Fill)
	{
		SV Out = VM->NewStruct(Type);
		Fill([&](const TCHAR* Name, SV Value) { if (SV* M = FScriptVM::StructMember(Out, FName(Name))) *M = MoveTemp(Value); });
		return Out;
	};

	// ---------------------------------------------------------------- Form
	const FName Form(TEXT("Form"));
	V.RegisterNative(Form, TEXT("GetKeywords"), [this, Self, Forms](FNativeCall& C)
	{
		const FFormKey F = Self(C);
		FRecordData R;
		TArray<FFormKey> Keywords = ReadRecord(F, R) ? FormIds(R, Tag("KWDA")) : TArray<FFormKey>();
		if (const TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(F)) Keywords.RemoveAll([Removed](const FFormKey& K) { return Removed->Contains(K); });
		if (const TSet<FFormKey>* Added = State->KeywordsAdded.Find(F)) for (const FFormKey& K : *Added) Keywords.AddUnique(K);
		C.Result = Forms(TEXT("Keyword"), Keywords);
	});
	V.RegisterNative(Form, TEXT("GetWorldModelPath"), [this, Self](FNativeCall& C)
	{
		const FFormKey F = Self(C);
		if (const FString* Set = State->WorldModelPaths.Find(F)) { C.Result = SV::MakeString(*Set); return; }
		FRecordData R;
		C.Result = SV::MakeString(ReadRecord(F, R) ? R.GetString(Tag("MODL")) : FString());
	});
	V.RegisterNative(Form, TEXT("SetWorldModelPath"), [this, Self, Str](FNativeCall& C)
	{
		State->WorldModelPaths.Add(Self(C), Str(C, 0));
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s's world model set to %s (answered; what's drawn stays)"), *Self(C).ToString(), *Str(C, 0));
	});

	// ---------------------------------------------------------------- DefaultObject
	const FName Dfob(TEXT("DefaultObject"));
	V.RegisterNative(Dfob, TEXT("get"), [this, Self](FNativeCall& C)
	{
		const FFormKey D = Self(C);
		if (const FFormKey* Set = State->DefaultObjects.Find(D)) { C.Result = FormValue(*Set, TEXT("Form")); return; }
		FRecordData R;
		C.Result = FormValue(ReadRecord(D, R) ? R.GetFormKey(Tag("DATA")) : FFormKey(), TEXT("Form"));
	});
	V.RegisterNative(Dfob, TEXT("set"), [this, Self](FNativeCall& C) { State->DefaultObjects.Add(Self(C), ArgForm(C, 0)); });

	// ---------------------------------------------------------------- ActorBase
	const FName Npc(TEXT("ActorBase"));
	V.RegisterNative(Npc, TEXT("GetHeadParts"), [this, Self, Forms](FNativeCall& C)
	{
		FRecordData R;
		C.Result = Forms(TEXT("HeadPart"), ReadRecord(Self(C), R) ? FormIds(R, Tag("PNAM")) : TArray<FFormKey>());
	});
	V.RegisterNative(Npc, TEXT("GetBodyWeight"), [this, Self, Struct](FNativeCall& C)
	{
		FVector3f W(0.f);
		if (const FVector3f* Set = State->BodyWeights.Find(Self(C))) W = *Set;
		else if (FRecordData R; ReadRecord(Self(C), R)) { R.Read(Tag("MWGT"), 0, W.X); R.Read(Tag("MWGT"), 4, W.Y); R.Read(Tag("MWGT"), 8, W.Z); }
		C.Result = Struct(TEXT("ActorBase#BodyWeight"), [&](auto Set) { Set(TEXT("thin"), SV::MakeFloat(W.X)); Set(TEXT("muscular"), SV::MakeFloat(W.Y)); Set(TEXT("large"), SV::MakeFloat(W.Z)); });
	});
	V.RegisterNative(Npc, TEXT("SetBodyWeight"), [this, Self](FNativeCall& C)
	{
		if (!C.Args.Num()) return;
		auto F = [&](const TCHAR* N) { const SV* M = FScriptVM::StructMember(C.Args[0], FName(N)); return M ? M->AsFloat() : 0.f; };
		State->BodyWeights.Add(Self(C), FVector3f(F(TEXT("thin")), F(TEXT("muscular")), F(TEXT("large"))));
	});
	// ACBS: flags (0x80000000 invulnerable), XP offset, level (or its PC level multiplier x 1000), ...
	V.RegisterNative(Npc, TEXT("GetLevelExact"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		int16 Level = 0;
		if (ReadRecord(Self(C), R)) R.Read(Tag("ACBS"), 6, Level);
		C.Result = SV::MakeInt(Level);
	});
	V.RegisterNative(Npc, TEXT("IsInvulnerable"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		uint32 Flags = 0;
		if (ReadRecord(Self(C), R)) R.Read(Tag("ACBS"), 0, Flags);
		C.Result = SV::MakeBool((Flags & 0x80000000u) != 0);
	});
	// GetTemplate(bTopMost): its template (TPLT), or the last in the chain.
	V.RegisterNative(Npc, TEXT("GetTemplate"), [this, Self, Bool](FNativeCall& C)
	{
		FFormKey At = Self(C), Found;
		for (int32 Depth = 0; Depth < 16; ++Depth)
		{
			FRecordData R;
			const FFormKey Next = ReadRecord(At, R) ? R.GetFormKey(Tag("TPLT")) : FFormKey();
			if (Next.IsNull()) break;
			Found = At = Next;
			if (!Bool(C, 0)) break;
		}
		C.Result = FormValue(Found, TEXT("ActorBase"));
	});

	// ---------------------------------------------------------------- Components and recipes
	V.RegisterNative(TEXT("MiscObject"), TEXT("GetMiscComponents"), [this, Self, Struct](FNativeCall& C)
	{
		FRecordData R;
		TArray<SV> Out;
		if (ReadRecord(Self(C), R))
		{
			for (const TPair<FFormKey, int32>& P : FormCounts(R, Tag("CVPA")))
			{
				Out.Add(Struct(TEXT("MiscObject#MiscComponent"), [&](auto Set) { Set(TEXT("object"), FormValue(P.Key, TEXT("Component"))); Set(TEXT("count"), SV::MakeInt(P.Value)); }));
			}
		}
		C.Result = Array(TEXT("MiscObject#MiscComponent"), MoveTemp(Out));
	});
	V.RegisterNative(TEXT("MiscObject"), TEXT("GetObjectComponentCount"), [this, Self](FNativeCall& C)
	{
		const FFormKey Component = ArgForm(C, 0);
		FRecordData R;
		int32 Count = 0;
		if (ReadRecord(Self(C), R)) for (const TPair<FFormKey, int32>& P : FormCounts(R, Tag("CVPA"))) if (P.Key == Component) Count += P.Value;
		C.Result = SV::MakeInt(Count);
	});
	// CMPO: its scrap item (MNAM) and the global scaling what scrapping gives (GNAM).
	V.RegisterNative(TEXT("Component"), TEXT("GetScrapItem"), [this, Self](FNativeCall& C) { FRecordData R; C.Result = FormValue(ReadRecord(Self(C), R) ? R.GetFormKey(Tag("MNAM")) : FFormKey(), TEXT("MiscObject")); });
	V.RegisterNative(TEXT("Component"), TEXT("GetScrapScalar"), [this, Self](FNativeCall& C) { FRecordData R; C.Result = FormValue(ReadRecord(Self(C), R) ? R.GetFormKey(Tag("GNAM")) : FFormKey(), TEXT("GlobalVariable")); });
	// COBJ: workbench (BNAM), components (FVPA), created count (INTV's first half).
	V.RegisterNative(TEXT("ConstructibleObject"), TEXT("GetWorkbenchKeyword"), [this, Self](FNativeCall& C) { FRecordData R; C.Result = FormValue(ReadRecord(Self(C), R) ? R.GetFormKey(Tag("BNAM")) : FFormKey(), TEXT("Keyword")); });
	V.RegisterNative(TEXT("ConstructibleObject"), TEXT("GetConstructibleComponents"), [this, Self, Struct](FNativeCall& C)
	{
		FRecordData R;
		TArray<SV> Out;
		if (ReadRecord(Self(C), R))
		{
			for (const TPair<FFormKey, int32>& P : FormCounts(R, Tag("FVPA")))
			{
				Out.Add(Struct(TEXT("ConstructibleObject#ConstructibleComponent"), [&](auto Set) { Set(TEXT("object"), FormValue(P.Key, TEXT("Form"))); Set(TEXT("count"), SV::MakeInt(P.Value)); }));
			}
		}
		C.Result = Array(TEXT("ConstructibleObject#ConstructibleComponent"), MoveTemp(Out));
	});
	V.RegisterNative(TEXT("ConstructibleObject"), TEXT("GetCreatedCount"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		uint16 Count = 1;
		if (ReadRecord(Self(C), R)) R.Read(Tag("INTV"), 0, Count);
		C.Result = SV::MakeInt(FMath::Max<int32>(Count, 1));
	});

	// ---------------------------------------------------------------- ObjectMod / MatSwap
	V.RegisterNative(TEXT("ObjectMod"), TEXT("GetPropertyModifiers"), [this, Self, Struct](FNativeCall& C)
	{
		FRecordData R;
		FObjectModInfo Mod;
		TArray<SV> Out;
		if (ReadRecord(Self(C), R) && CEData::DecodeObjectMod(R, Mod))
		{
			for (const FObjectModInfo::FProperty& P : Mod.Properties)
			{
				auto AsFloat = [&](uint32 Bits) { if (P.ValueType == 1 || P.ValueType == 6) { float F; FMemory::Memcpy(&F, &Bits, 4); return F; } return float(int32(Bits)); };
				Out.Add(Struct(TEXT("ObjectMod#PropertyModifier"), [&](auto Set)
				{
					Set(TEXT("target"), SV::MakeInt(P.Property));
					Set(TEXT("operator"), SV::MakeInt(P.Function));
					Set(TEXT("object"), FormValue(P.Form, TEXT("Form")));
					Set(TEXT("value1"), SV::MakeFloat(P.ValueType == 4 || P.ValueType == 6 ? 0.f : AsFloat(P.Value1)));
					Set(TEXT("value2"), SV::MakeFloat(P.ValueType == 4 ? float(int32(P.Value2)) : P.ValueType == 6 ? AsFloat(P.Value2) : 0.f));
				}));
			}
		}
		C.Result = Array(TEXT("ObjectMod#PropertyModifier"), MoveTemp(Out));
	});
	V.RegisterNative(TEXT("MatSwap"), TEXT("SetRemapData"), [Self](FNativeCall& C) { UE_LOG(LogCEWorld, Log, TEXT("Scripts: material swap %s remapped (not redrawn)"), *Self(C).ToString()); });

	// ---------------------------------------------------------------- Game
	const FName Game(TEXT("Game"));
	auto Plugins = [this, Struct](bool bLight)
	{
		TArray<SV> Out;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (Data)
		{
			for (const FLoadOrder::FEntry& E : Data->GetLoadOrder().GetEntries())
			{
				if (E.IsLight() != bLight) continue;
				Out.Add(Struct(TEXT("Game#PluginInfo"), [&](auto Set)
				{
					Set(TEXT("index"), SV::MakeInt(bLight ? E.LightIndex : E.FullIndex));
					Set(TEXT("name"), SV::MakeString(E.Name.ToString()));
					Set(TEXT("author"), SV::MakeString(E.Header.Author));
					Set(TEXT("description"), SV::MakeString(E.Header.Description));
				}));
			}
		}
		return Array(TEXT("Game#PluginInfo"), MoveTemp(Out));
	};
	V.RegisterNative(Game, TEXT("GetInstalledPlugins"), [Plugins](FNativeCall& C) { C.Result = Plugins(false); });
	V.RegisterNative(Game, TEXT("GetInstalledLightPlugins"), [Plugins](FNativeCall& C) { C.Result = Plugins(true); });
	V.RegisterNative(Game, TEXT("warning"), [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Warning, TEXT("Script warning: %s"), *Str(C, 0)); });
	V.RegisterNative(Game, TEXT("error"), [Str](FNativeCall& C) { UE_LOG(LogCEWorld, Error, TEXT("Script error: %s"), *Str(C, 0)); });
	V.RegisterNative(Game, TEXT("IsFastTravelEnabled"), [this](FNativeCall& C) { C.Result = SV::MakeBool(!InputDisabled.Has(FCEInputDisabled::FastTravel)); });
	V.RegisterNative(Game, TEXT("GetRealHoursPassed"), [](FNativeCall& C) { C.Result = SV::MakeFloat(float((FPlatformTime::Seconds() - GStartTime) / 3600.0)); });
	V.RegisterNative(Game, TEXT("IsPlayerInRadioRange"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	// The console's picked reference (the console here picks none).
	V.RegisterNative(Game, TEXT("GetCurrentConsoleRef"), [](FNativeCall& C) { C.Result = SV(); });
	for (const TCHAR* Name : { TEXT("ForceDisableSSRGodraysDirLight"), TEXT("EnablePipboyHDRMask"), TEXT("PrecacheCharGen"), TEXT("PrecacheCharGenClear"),
		TEXT("ShowFatigueWarningOnHUD"), TEXT("PlayEventCamera") })
	{
		V.RegisterNative(Game, Name, [](FNativeCall&) {});
	}
	V.RegisterNative(TEXT("Weather"), TEXT("EnableAmbientParticles"), [](FNativeCall&) {});
	V.RegisterNative(TEXT("Debug"), TEXT("EnableDetection"), [](FNativeCall&) {});

	// ---------------------------------------------------------------- FavoritesManager
	const FName Fav(TEXT("FavoritesManager"));
	V.RegisterNative(Fav, TEXT("GetFavorites"), [this, Forms](FNativeCall& C) { C.Result = Forms(TEXT("Form"), PlayerFavorites ? PlayerFavorites() : TArray<FFormKey>()); });
	V.RegisterNative(Fav, TEXT("GetTaggedForms"), [this, Forms](FNativeCall& C) { C.Result = Forms(TEXT("Form"), State->TaggedForms.Array()); });
	for (const bool bAdd : { true, false })
	{
		V.RegisterNative(Fav, bAdd ? TEXT("AddTaggedForms") : TEXT("RemoveTaggedForms"), [this, bAdd](FNativeCall& C)
		{
			if (!C.Args.Num() || !C.Args[0].Array) return;
			for (const SV& Item : C.Args[0].Array->Items)
			{
				const FFormKey K = Item.Object ? FormOf(Item.Object) : FFormKey();
				if (K.IsNull()) continue;
				if (bAdd) State->TaggedForms.Add(K);
				else State->TaggedForms.Remove(K);
			}
		});
	}

	// ---------------------------------------------------------------- SUP F4SE
	const FName Sup(TEXT("SUP_F4SE"));
	V.RegisterNative(Sup, TEXT("SplitStringEx"), [Str, Int](FNativeCall& C)
	{
		const FString S = Str(C, 0).Mid(FMath::Max(Int(C, 2), 0)), Delimiter = Str(C, 1);
		TArray<FString> Parts;
		if (Delimiter.IsEmpty()) Parts.Add(S);
		else S.ParseIntoArray(Parts, *Delimiter, false);
		TArray<SV> Out;
		for (const FString& P : Parts) Out.Add(SV::MakeString(P));
		C.Result = Array(TEXT("String"), MoveTemp(Out));
	});
	V.RegisterNative(Sup, TEXT("StringFindSubString"), [Str, Int](FNativeCall& C)
	{
		const FString S = Str(C, 0);
		const int32 Start = FMath::Max(Int(C, 1), 0);
		const int32 End = Int(C, 2) < 0 ? S.Len() - 1 : FMath::Min(Int(C, 2), S.Len() - 1);
		C.Result = SV::MakeString(Start < S.Len() && End >= Start ? S.Mid(Start, End - Start + 1) : FString());
	});
	V.RegisterNative(Sup, TEXT("StringContains"), [Str](FNativeCall& C) { C.Result = SV::MakeBool(Str(C, 0).Contains(Str(C, 1))); });
	V.RegisterNative(Sup, TEXT("StringReplace"), [Str, Int](FNativeCall& C)
	{
		FString S = Str(C, 0);
		const FString From = Str(C, 1), To = Str(C, 2);
		if (!From.IsEmpty())
		{
			if (Int(C, 3) == 0)
			{
				const int32 At = S.Find(From);
				if (At != INDEX_NONE) S = S.Left(At) + To + S.Mid(At + From.Len());
			}
			else S.ReplaceInline(*From, *To);
		}
		C.Result = SV::MakeString(S);
	});
	V.RegisterNative(Sup, TEXT("GetUserTime"), [](FNativeCall& C)
	{
		const FDateTime Now = FDateTime::Now();
		TArray<SV> Out;
		for (const int32 Part : { Now.GetYear(), Now.GetMonth(), Now.GetDay(), Now.GetHour(), Now.GetMinute(), Now.GetSecond(), Now.GetMillisecond() }) Out.Add(SV::MakeInt(Part));
		C.Result = Array(TEXT("Int"), MoveTemp(Out));
	});
	V.RegisterNative(Sup, TEXT("GetUserTimeStamp"), [](FNativeCall& C) { C.Result = SV::MakeString(FString::Printf(TEXT("%lld"), FDateTime::UtcNow().ToUnixTimestamp())); });
	V.RegisterNative(Sup, TEXT("FormListToArray"), [this, Forms](FNativeCall& C) { C.Result = Forms(TEXT("Form"), GetListContents(ArgForm(C, 0))); });

	// ---------------------------------------------------------------- InstanceData
	struct FHeld { FFormKey Holder, Weapon; FItemRecordInfo Info; bool bOk = false; };
	auto Held = [this](const FNativeCall& C)
	{
		FHeld H;
		const SV* Owner = C.Args.Num() ? FScriptVM::StructMember(C.Args[0], TEXT("owner")) : nullptr;
		H.Holder = Owner && Owner->Object ? FormOf(Owner->Object) : FFormKey();
		if (H.Holder.IsNull()) return H;
		if (HeldWeaponInfo && HeldWeaponInfo(H.Holder, H.Weapon, H.Info)) { H.bOk = true; return H; }
		// A weapon lying about: its base as it is.
		H.Weapon = ReferenceBase(H.Holder);
		FRecordData R;
		H.bOk = ReadRecord(H.Weapon, R) && CEData::DecodeItem(R, H.Info) && H.Info.Kind == EItemKind::Weapon;
		if (H.bOk) if (const FCEWeaponEdit* E = FindWeaponEdit(H.Holder, H.Weapon)) E->ApplyTo(H.Info);
		return H;
	};
	auto Edit = [this](const FHeld& H, TFunctionRef<void(FCEWeaponEdit&)> Change)
	{
		if (!H.bOk) return;
		Change(State->WeaponEdits.FindOrAdd({ H.Holder, H.Weapon }));
		++State->WeaponEditRevision;
	};
	const FName Inst(TEXT("InstanceData"));
	V.RegisterNative(Inst, TEXT("GetKeywords"), [Held, Forms](FNativeCall& C) { const FHeld H = Held(C); C.Result = Forms(TEXT("Keyword"), H.Info.Keywords); });
	V.RegisterNative(Inst, TEXT("SetKeywords"), [this, Held, Edit](FNativeCall& C)
	{
		const FHeld H = Held(C);
		TArray<FFormKey> Keywords;
		if (C.Args.Num() > 1 && C.Args[1].Array) for (const SV& K : C.Args[1].Array->Items) if (K.Object) Keywords.AddUnique(FormOf(K.Object));
		Edit(H, [&](FCEWeaponEdit& E) { E.bKeywords = true; E.Keywords = MoveTemp(Keywords); });
	});
	V.RegisterNative(Inst, TEXT("GetAmmoCapacity"), [Held](FNativeCall& C) { C.Result = SV::MakeInt(Held(C).Info.Capacity); });
	V.RegisterNative(Inst, TEXT("SetAmmoCapacity"), [Held, Edit, Int](FNativeCall& C) { const int32 N = FMath::Max(Int(C, 1), 0); Edit(Held(C), [N](FCEWeaponEdit& E) { E.Capacity = N; }); });
	V.RegisterNative(Inst, TEXT("GetSpeed"), [Held](FNativeCall& C) { const FHeld H = Held(C); C.Result = SV::MakeFloat(H.bOk ? H.Info.Speed : 0.f); });
	V.RegisterNative(Inst, TEXT("SetSpeed"), [Held, Edit](FNativeCall& C)
	{
		const float Speed = C.Args.Num() > 1 ? FMath::Max(C.Args[1].AsFloat(), 0.01f) : 1.f;
		Edit(Held(C), [Speed](FCEWeaponEdit& E) { E.Speed = Speed; });
	});
	V.RegisterNative(Inst, TEXT("GetAmmo"), [this, Held](FNativeCall& C) { C.Result = FormValue(Held(C).Info.Ammo, TEXT("Ammo")); });
	V.RegisterNative(Inst, TEXT("GetFlag"), [Held, Int](FNativeCall& C) { C.Result = SV::MakeBool((Held(C).Info.WeaponFlags & uint32(Int(C, 1))) != 0); });
	// The record's: DNAM's action point cost, CRDT's critical charge bonus.
	auto WeaponFloat = [this, Held](const FNativeCall& C, uint32 Field, int32 Offset)
	{
		const FHeld H = Held(C);
		FRecordData R;
		float X = 0.f;
		if (H.bOk && ReadRecord(H.Weapon, R)) R.Read(Field, Offset, X);
		return X;
	};
	V.RegisterNative(Inst, TEXT("GetActionPointCost"), [WeaponFloat](FNativeCall& C) { C.Result = SV::MakeFloat(WeaponFloat(C, Tag("DNAM"), 112)); });
	V.RegisterNative(Inst, TEXT("GetCritChargeBonus"), [WeaponFloat](FNativeCall& C) { C.Result = SV::MakeFloat(WeaponFloat(C, Tag("CRDT"), 4)); });
}

void FCEWeaponEdit::ApplyTo(FItemRecordInfo& Info) const
{
	if (bKeywords) Info.Keywords = Keywords;
	if (Capacity >= 0) Info.Capacity = Capacity;
	if (Speed >= 0.f) Info.Speed = Speed;
}

const FCEWeaponEdit* UCEScriptSubsystem::FindWeaponEdit(const FFormKey& Holder, const FFormKey& Weapon) const
{
	return State ? State->WeaponEdits.Find({ Holder, Weapon }) : nullptr;
}

int32 UCEScriptSubsystem::GetWeaponEditRevision() const { return State ? State->WeaponEditRevision : 0; }
