// SPDX-License-Identifier: MIT
// More of F4SE's own additions to the game's script classes, and SUP F4SE's string and clock helpers, done by the
// engine from their declarations and their callers' use of them (F4SE and its plugins are never loaded):
// - Form: GetKeywords, Get/SetWorldModelPath (a set path is remembered and answered; models already drawn stay).
// - DefaultObject get/set (DFOB; a set one is answered from then on).
// - ActorBase: GetHeadParts, Get/SetBodyWeight (MWGT; set is answered, the body isn't reshaped), GetLevelExact,
//   GetTemplate, IsInvulnerable.
// - MiscObject, Component, ConstructibleObject, ObjectMod (priority, max rank), Weapon (embedded mod), Location.SetParent:
//   getters and setters of record data. A set value is a record edit (FCERecordEdits in the script state, saved): laid
//   over the record where it's one field, and read by the crafting and workshop catalogs (CEWorld::PushRecordEdits).
// - ObjectMod.GetPropertyModifiers (OMOD DATA properties).
// - Game: GetInstalledPlugins / GetInstalledLightPlugins, warning / error (logged), IsFastTravelEnabled,
//   GetRealHoursPassed, and the visual / precache switches the prologue uses (nothing to do here).
// - FavoritesManager: the player's favourites (SetFavorites through the game module's SetPlayerFavorites); tagged
//   forms remembered.
// - SUP_F4SE: SplitStringEx, StringFindSubString (end inclusive, -1 to the end), StringContains, StringReplace
//   (iRequest 0: the first, else all), GetUserTime (year, month, day, hour, minute, second), GetUserTimeStamp (Unix
//   seconds as text), FormListToArray.
// - InstanceData (an Owner: a reference and an equip slot): an actor's equipped weapon as it is (record, fitted mods,
//   script edits), what it wears in a biped slot, a weapon or apparel reference's base, or a base form. Every getter and
//   setter: the edits (FCEItemEdit) sit in the script state per (holder, item), or per base form for every copy (read
//   by CEWorld::ReadItem); the holder's character applies its weapon's and apparel's wherever it reads them.

#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/ItemRecords.h"
#include "CEData/LoadOrder.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"
#include "HAL/PlatformTime.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEWeaponModel.h"
#include "Misc/DateTime.h"
#include "Misc/ScopeLock.h"
#include <atomic>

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
	// Getters answer a script's edit, else the record. Setters keep the edit in the script state (saved) and push it:
	// laid over the record where it's one field, read by the crafting and workshop catalogs (CEWorld::PushRecordEdits).
	auto EditRecords = [this](TFunctionRef<void(FCERecordEdits&)> Change)
	{
		Change(State->RecordEdits);
		for (const FFormKey& F : CEWorld::PushRecordEdits(GameData(), State->RecordEdits)) RecordCache.Remove(F);
		// (What was read from such records once.)
		State->LocationParents.Reset();
		State->RecipesByCreated.Reset();
		State->bRecipesByCreated = false;
	};
	// An array of (object, count) structs (ConstructibleComponent, MiscComponent); None is none.
	auto CountsArg = [this](const FNativeCall& C, int32 i)
	{
		FCERecordEdits::FCounts Out;
		if (!C.Args.IsValidIndex(i) || !C.Args[i].Array) return Out;
		for (const SV& Item : C.Args[i].Array->Items)
		{
			const SV* Object = FScriptVM::StructMember(Item, TEXT("object"));
			const SV* Count = FScriptVM::StructMember(Item, TEXT("count"));
			const FFormKey K = Object && Object->Object ? FormOf(Object->Object) : FFormKey();
			if (!K.IsNull() && Out.Num() < FCERecordEdits::MaxCounts) Out.Emplace(K, Count ? Count->AsInt() : 0);
		}
		return Out;
	};
	auto CountsValue = [this, Struct](const TCHAR* Type, const TCHAR* ObjectType, const FCERecordEdits::FCounts& Counts)
	{
		TArray<SV> Out;
		for (const TPair<FFormKey, int32>& P : Counts)
		{
			Out.Add(Struct(Type, [&](auto Set) { Set(TEXT("object"), FormValue(P.Key, ObjectType)); Set(TEXT("count"), SV::MakeInt(P.Value)); }));
		}
		return Array(Type, MoveTemp(Out));
	};
	auto MiscComponents = [this](const FFormKey& Item)
	{
		if (const FCERecordEdits::FCounts* Set = State->RecordEdits.ItemComponents(Item)) return *Set;
		FRecordData R;
		return ReadRecord(Item, R) ? FormCounts(R, Tag("CVPA")) : FCERecordEdits::FCounts();
	};
	auto RecipeComponents = [this](const FFormKey& Of)
	{
		if (const FCERecordEdits::FCounts* Set = State->RecordEdits.RecipeComponents(Of)) return *Set;
		FRecordData R;
		return ReadRecord(Of, R) ? FormCounts(R, Tag("FVPA")) : FCERecordEdits::FCounts();
	};
	// A form field: the edit in Map, else the record's.
	auto EditedForm = [this](const TMap<FFormKey, FFormKey>& Map, const FFormKey& Of, uint32 Field)
	{
		if (const FFormKey* Set = Map.Find(Of)) return *Set;
		FRecordData R;
		return ReadRecord(Of, R) ? R.GetFormKey(Field) : FFormKey();
	};
	auto Recipe = [this](const FFormKey& Of) -> const FCERecordEdits::FRecipe* { return State->RecordEdits.Recipes.Find(Of); };

	const FName Misc(TEXT("MiscObject"));
	V.RegisterNative(Misc, TEXT("GetMiscComponents"), [Self, CountsValue, MiscComponents](FNativeCall& C)
	{
		C.Result = CountsValue(TEXT("MiscObject#MiscComponent"), TEXT("Component"), MiscComponents(Self(C)));
	});
	V.RegisterNative(Misc, TEXT("GetObjectComponentCount"), [this, Self, MiscComponents](FNativeCall& C)
	{
		const FFormKey Component = ArgForm(C, 0);
		int32 Count = 0;
		for (const TPair<FFormKey, int32>& P : MiscComponents(Self(C))) if (P.Key == Component) Count += P.Value;
		C.Result = SV::MakeInt(Count);
	});
	V.RegisterNative(Misc, TEXT("SetMiscComponents"), [Self, CountsArg, EditRecords](FNativeCall& C)
	{
		const FFormKey Item = Self(C);
		if (Item.IsNull()) return;
		FCERecordEdits::FCounts Counts = CountsArg(C, 0);
		EditRecords([&](FCERecordEdits& E) { E.MiscComponents.Add(Item, MoveTemp(Counts)); });
	});
	// CMPO: its scrap item (MNAM) and the global scaling what scrapping gives (GNAM).
	const FName Cmpo(TEXT("Component"));
	V.RegisterNative(Cmpo, TEXT("GetScrapItem"), [this, Self, EditedForm](FNativeCall& C) { C.Result = FormValue(EditedForm(State->RecordEdits.ScrapItems, Self(C), Tag("MNAM")), TEXT("MiscObject")); });
	V.RegisterNative(Cmpo, TEXT("GetScrapScalar"), [this, Self, EditedForm](FNativeCall& C) { C.Result = FormValue(EditedForm(State->RecordEdits.ScrapScalars, Self(C), Tag("GNAM")), TEXT("GlobalVariable")); });
	V.RegisterNative(Cmpo, TEXT("SetScrapItem"), [this, Self, EditRecords](FNativeCall& C)
	{
		const FFormKey Component = Self(C), Item = ArgForm(C, 0);
		if (!Component.IsNull()) EditRecords([&](FCERecordEdits& E) { E.ScrapItems.Add(Component, Item); });
	});
	V.RegisterNative(Cmpo, TEXT("SetScrapScalar"), [this, Self, EditRecords](FNativeCall& C)
	{
		const FFormKey Component = Self(C), Global = ArgForm(C, 0);
		if (!Component.IsNull()) EditRecords([&](FCERecordEdits& E) { E.ScrapScalars.Add(Component, Global); });
	});
	// COBJ: components (FVPA), what it makes (CNAM), workbench (BNAM), INTV: created count, priority (uint16 each).
	const FName Cobj(TEXT("ConstructibleObject"));
	auto EditRecipe = [Self, EditRecords](const FNativeCall& C, TFunctionRef<void(FCERecordEdits::FRecipe&)> Change)
	{
		const FFormKey Of = Self(C);
		if (!Of.IsNull()) EditRecords([&](FCERecordEdits& E) { Change(E.Recipes.FindOrAdd(Of)); });
	};
	auto RecipeInt = [this](const FFormKey& Of, int32 Offset, int32 Default)
	{
		FRecordData R;
		uint16 Value = uint16(Default);
		if (ReadRecord(Of, R) && R.Get(Tag("INTV")).Num() >= Offset + 2) R.Read(Tag("INTV"), Offset, Value);
		return int32(Value);
	};
	V.RegisterNative(Cobj, TEXT("GetConstructibleComponents"), [Self, CountsValue, RecipeComponents](FNativeCall& C)
	{
		C.Result = CountsValue(TEXT("ConstructibleObject#ConstructibleComponent"), TEXT("Form"), RecipeComponents(Self(C)));
	});
	V.RegisterNative(Cobj, TEXT("SetConstructibleComponents"), [CountsArg, EditRecipe](FNativeCall& C)
	{
		FCERecordEdits::FCounts Counts = CountsArg(C, 0);
		EditRecipe(C, [&](FCERecordEdits::FRecipe& R) { R.Components = MoveTemp(Counts); });
	});
	V.RegisterNative(Cobj, TEXT("GetCreatedObject"), [this, Self, Recipe](FNativeCall& C)
	{
		const FCERecordEdits::FRecipe* E = Recipe(Self(C));
		FRecordData R;
		C.Result = FormValue(E && E->Created.IsSet() ? E->Created.GetValue() : ReadRecord(Self(C), R) ? R.GetFormKey(Tag("CNAM")) : FFormKey(), TEXT("Form"));
	});
	V.RegisterNative(Cobj, TEXT("SetCreatedObject"), [this, EditRecipe](FNativeCall& C)
	{
		const FFormKey Created = ArgForm(C, 0);
		EditRecipe(C, [&](FCERecordEdits::FRecipe& R) { R.Created = Created; });
	});
	V.RegisterNative(Cobj, TEXT("GetWorkbenchKeyword"), [this, Self, Recipe](FNativeCall& C)
	{
		const FCERecordEdits::FRecipe* E = Recipe(Self(C));
		FRecordData R;
		C.Result = FormValue(E && E->Workbench.IsSet() ? E->Workbench.GetValue() : ReadRecord(Self(C), R) ? R.GetFormKey(Tag("BNAM")) : FFormKey(), TEXT("Keyword"));
	});
	V.RegisterNative(Cobj, TEXT("SetWorkbenchKeyword"), [this, EditRecipe](FNativeCall& C)
	{
		const FFormKey Bench = ArgForm(C, 0);
		EditRecipe(C, [&](FCERecordEdits::FRecipe& R) { R.Workbench = Bench; });
	});
	V.RegisterNative(Cobj, TEXT("GetCreatedCount"), [Self, Recipe, RecipeInt](FNativeCall& C)
	{
		const FCERecordEdits::FRecipe* E = Recipe(Self(C));
		C.Result = SV::MakeInt(FMath::Max(E && E->Count.IsSet() ? E->Count.GetValue() : RecipeInt(Self(C), 0, 1), 1));
	});
	V.RegisterNative(Cobj, TEXT("SetCreatedCount"), [Int, EditRecipe](FNativeCall& C)
	{
		const int32 Count = FMath::Clamp(Int(C, 0), 1, 65535);
		EditRecipe(C, [&](FCERecordEdits::FRecipe& R) { R.Count = Count; });
	});
	V.RegisterNative(Cobj, TEXT("GetPriority"), [Self, Recipe, RecipeInt](FNativeCall& C)
	{
		const FCERecordEdits::FRecipe* E = Recipe(Self(C));
		C.Result = SV::MakeInt(E && E->Priority.IsSet() ? E->Priority.GetValue() : RecipeInt(Self(C), 2, 0));
	});
	V.RegisterNative(Cobj, TEXT("SetPriority"), [Int, EditRecipe](FNativeCall& C)
	{
		const int32 Priority = FMath::Clamp(Int(C, 0), 0, 65535);
		EditRecipe(C, [&](FCERecordEdits::FRecipe& R) { R.Priority = Priority; });
	});
	// OMOD: priority (answered from the edit only) and max rank (DATA +14).
	const FName Omod(TEXT("ObjectMod"));
	V.RegisterNative(Omod, TEXT("GetPriority"), [this, Self](FNativeCall& C) { C.Result = SV::MakeInt(State->RecordEdits.ModPriorities.FindRef(Self(C))); });
	V.RegisterNative(Omod, TEXT("SetPriority"), [Self, Int, EditRecords](FNativeCall& C)
	{
		const FFormKey Mod = Self(C);
		const int32 Priority = FMath::Clamp(Int(C, 0), 0, 255);
		if (!Mod.IsNull()) EditRecords([&](FCERecordEdits& E) { E.ModPriorities.Add(Mod, Priority); });
	});
	V.RegisterNative(Omod, TEXT("GetMaxRank"), [this, Self](FNativeCall& C)
	{
		if (const int32* Set = State->RecordEdits.ModMaxRanks.Find(Self(C))) { C.Result = SV::MakeInt(*Set); return; }
		FRecordData R;
		uint8 Rank = 0;
		if (ReadRecord(Self(C), R)) R.Read(Tag("DATA"), 14, Rank);
		C.Result = SV::MakeInt(Rank);
	});
	V.RegisterNative(Omod, TEXT("SetMaxRank"), [Self, Int, EditRecords](FNativeCall& C)
	{
		const FFormKey Mod = Self(C);
		const int32 Rank = FMath::Clamp(Int(C, 0), 0, 255);
		if (!Mod.IsNull()) EditRecords([&](FCERecordEdits& E) { E.ModMaxRanks.Add(Mod, Rank); });
	});
	// WEAP: its embedded mod (NNAM: a robot's or turret's built-in part).
	V.RegisterNative(TEXT("Weapon"), TEXT("GetEmbeddedMod"), [this, Self, EditedForm](FNativeCall& C) { C.Result = FormValue(EditedForm(State->RecordEdits.EmbeddedMods, Self(C), Tag("NNAM")), TEXT("ObjectMod")); });
	V.RegisterNative(TEXT("Weapon"), TEXT("SetEmbeddedMod"), [this, Self, EditRecords](FNativeCall& C)
	{
		const FFormKey Weapon = Self(C), Mod = ArgForm(C, 0);
		if (!Weapon.IsNull()) EditRecords([&](FCERecordEdits& E) { E.EmbeddedMods.Add(Weapon, Mod); });
	});
	// LCTN: its parent (PNAM, laid over the record: everything asking where a location is inside reads it).
	V.RegisterNative(TEXT("Location"), TEXT("SetParent"), [this, Self, EditRecords](FNativeCall& C)
	{
		const FFormKey Location = Self(C), Parent = ArgForm(C, 0);
		if (Location.IsNull() || Location == Parent) return;
		EditRecords([&](FCERecordEdits& E) { E.LocationParents.Add(Location, Parent); });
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
	// SetFavorites(forms): the favourites slot by slot (None leaves a slot empty), as the quick keys show them.
	V.RegisterNative(Fav, TEXT("SetFavorites"), [this](FNativeCall& C)
	{
		TArray<FFormKey> Items;
		if (C.Args.Num() && C.Args[0].Array) for (const SV& Item : C.Args[0].Array->Items) Items.Add(Item.Object ? FormOf(Item.Object) : FFormKey());
		if (SetPlayerFavorites) { SetPlayerFavorites(Items); return; }
		static bool bSaid = false;
		if (!bSaid) { bSaid = true; UE_LOG(LogCEWorld, Log, TEXT("Scripts: FavoritesManager.SetFavorites called, but the game sets no favourites from scripts")); }
	});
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
	// Owner: a reference and its equip slot (0-31 a biped slot: what it wears there; else its weapon), a weapon or
	// apparel reference lying about, or a base form (WEAP / ARMO: the edits go to every copy).
	struct FHeld
	{
		FFormKey Holder, Item;
		FItemRecordInfo Info;
		bool bOk = false, bBase = false;
	};
	auto Held = [this](const FNativeCall& C)
	{
		FHeld H;
		const SV* OwnerValue = C.Args.Num() ? FScriptVM::StructMember(C.Args[0], TEXT("owner")) : nullptr;
		const SV* SlotValue = C.Args.Num() ? FScriptVM::StructMember(C.Args[0], TEXT("slotIndex")) : nullptr;
		const FFormKey Owner = OwnerValue && OwnerValue->Object ? FormOf(OwnerValue->Object) : FFormKey();
		const int32 Slot = SlotValue ? SlotValue->AsInt() : 41;
		if (Owner.IsNull()) return H;
		const uint32 Type = FormType(Owner);
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return H;
		if (Type == Tag("WEAP") || Type == Tag("ARMO"))
		{
			H.bBase = true;
			H.Item = Owner;
			H.bOk = CEWorld::ReadItem(*Data, Owner, H.Info) && H.Info.IsEquippable();
			return H;
		}
		H.Holder = Owner;
		FCEAppearance Look;
		const bool bActor = ReadAppearance && ReadAppearance(Owner, Look);
		if (bActor && Slot >= 0 && Slot <= 31)
		{
			for (const FCEFormRef& Worn : Look.Worn)
			{
				FItemRecordInfo Info;
				if (CEWorld::ReadItem(*Data, Worn.ToKey(), Info) && Info.Kind == EItemKind::Apparel && (Info.Slots & (1u << Slot)))
				{
					H.Item = Worn.ToKey();
					H.Info = MoveTemp(Info);
					CEWorld::ApplyArmorMods(*Data, H.Info, GetItemMods(Owner, H.Item));
					H.bOk = true;
					break;
				}
			}
		}
		else if (bActor)
		{
			H.bOk = HeldWeaponInfo && HeldWeaponInfo(Owner, H.Item, H.Info);
			return H; // (its edits are in what the character gives)
		}
		else
		{
			// A weapon or apparel lying about: its base as it is.
			H.Item = ReferenceBase(Owner);
			H.bOk = CEWorld::ReadItem(*Data, H.Item, H.Info) && H.Info.IsEquippable();
		}
		if (H.bOk) if (const FCEItemEdit* E = FindWeaponEdit(H.Holder, H.Item)) E->ApplyTo(H.Info);
		return H;
	};
	auto Edit = [this](const FHeld& H, TFunctionRef<void(FCEItemEdit&)> Change)
	{
		if (!H.bOk || H.Item.IsNull()) return;
		if (H.bBase)
		{
			Change(State->BaseItemEdits.FindOrAdd(H.Item));
			CEWorld::SetBaseItemEdits(State->BaseItemEdits);
		}
		else Change(State->WeaponEdits.FindOrAdd({ H.Holder, H.Item }));
		++State->WeaponEditRevision;
	};
	// What isn't in the decoded item: the holder's edit, else the base's, else the record's.
	auto Extra = [this](const FHeld& H, FCEItemEdit::EStat Stat, uint32 Field, int32 Offset, int32 Bytes, bool bFloat)
	{
		if (const FCEItemEdit* E = H.bBase ? nullptr : FindWeaponEdit(H.Holder, H.Item)) if (const float* V = E->Stat(Stat)) return *V;
		if (const FCEItemEdit* E = State->BaseItemEdits.Find(H.Item)) if (const float* V = E->Stat(Stat)) return *V;
		FRecordData R;
		if (!H.bOk || !ReadRecord(H.Item, R)) return 0.f;
		const TConstArrayView<uint8> B = R.Get(Field);
		if (Offset + Bytes > B.Num()) return 0.f;
		if (bFloat) { float F = 0.f; FMemory::Memcpy(&F, B.GetData() + Offset, 4); return F; }
		uint32 U = 0;
		FMemory::Memcpy(&U, B.GetData() + Offset, Bytes);
		return float(U);
	};
	auto ExtraForm = [this](const FHeld& H, FCEItemEdit::EForm Form, uint32 Field, int32 Offset)
	{
		if (const FCEItemEdit* E = H.bBase ? nullptr : FindWeaponEdit(H.Holder, H.Item)) if (const FFormKey* F = E->Form(Form)) return *F;
		if (const FCEItemEdit* E = State->BaseItemEdits.Find(H.Item)) if (const FFormKey* F = E->Form(Form)) return *F;
		FRecordData R;
		return H.bOk && ReadRecord(H.Item, R) ? R.GetFormKey(Field, Offset) : FFormKey();
	};
	auto Float = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : 0.f; };
	auto SetStat = [Held, Edit](FCEItemEdit::EStat Stat, float Value, const FNativeCall& C) { Edit(Held(C), [Stat, Value](FCEItemEdit& E) { E.Stats.Add(uint8(Stat), Value); }); };
	auto SetForm = [this, Held, Edit](FCEItemEdit::EForm Form, const FNativeCall& C) { const FFormKey F = ArgForm(C, 1); Edit(Held(C), [Form, F](FCEItemEdit& E) { E.Forms.Add(uint8(Form), F); }); };

	const FName Inst(TEXT("InstanceData"));
	using ES = FCEItemEdit;
	V.RegisterNative(Inst, TEXT("GetKeywords"), [Held, Forms](FNativeCall& C) { const FHeld H = Held(C); C.Result = Forms(TEXT("Keyword"), H.Info.Keywords); });
	V.RegisterNative(Inst, TEXT("SetKeywords"), [this, Held, Edit](FNativeCall& C)
	{
		TArray<FFormKey> Keywords;
		if (C.Args.Num() > 1 && C.Args[1].Array) for (const SV& K : C.Args[1].Array->Items) if (K.Object) Keywords.AddUnique(FormOf(K.Object));
		Edit(Held(C), [&](FCEItemEdit& E) { E.bKeywords = true; E.Keywords = MoveTemp(Keywords); });
	});
	// Read from the item as it is (record, mods, edits).
	V.RegisterNative(Inst, TEXT("GetAmmoCapacity"), [Held](FNativeCall& C) { C.Result = SV::MakeInt(Held(C).Info.Capacity); });
	V.RegisterNative(Inst, TEXT("GetSpeed"), [Held](FNativeCall& C) { const FHeld H = Held(C); C.Result = SV::MakeFloat(H.bOk ? H.Info.Speed : 0.f); });
	V.RegisterNative(Inst, TEXT("GetReach"), [Held](FNativeCall& C) { const FHeld H = Held(C); C.Result = SV::MakeFloat(H.bOk ? H.Info.Reach : 0.f); });
	V.RegisterNative(Inst, TEXT("GetMinRange"), [Held](FNativeCall& C) { C.Result = SV::MakeFloat(Held(C).Info.MinRange); });
	V.RegisterNative(Inst, TEXT("GetMaxRange"), [Held](FNativeCall& C) { C.Result = SV::MakeFloat(Held(C).Info.MaxRange); });
	V.RegisterNative(Inst, TEXT("GetAttackDelay"), [Held](FNativeCall& C) { C.Result = SV::MakeFloat(Held(C).Info.AttackDelay); });
	V.RegisterNative(Inst, TEXT("GetAttackDamage"), [Held](FNativeCall& C) { C.Result = SV::MakeInt(Held(C).Info.Damage); });
	V.RegisterNative(Inst, TEXT("GetCritMultiplier"), [Held](FNativeCall& C) { const FHeld H = Held(C); C.Result = SV::MakeFloat(H.bOk ? H.Info.CritDamageMult : 0.f); });
	V.RegisterNative(Inst, TEXT("GetSightedTransition"), [Held](FNativeCall& C) { const FHeld H = Held(C); C.Result = SV::MakeFloat(H.bOk ? H.Info.SightedTransitionSeconds : 0.f); });
	V.RegisterNative(Inst, TEXT("GetWeight"), [Held](FNativeCall& C) { C.Result = SV::MakeFloat(Held(C).Info.Weight); });
	V.RegisterNative(Inst, TEXT("GetGoldValue"), [Held](FNativeCall& C) { C.Result = SV::MakeInt(Held(C).Info.Value); });
	V.RegisterNative(Inst, TEXT("GetArmorRating"), [Held](FNativeCall& C) { C.Result = SV::MakeInt(Held(C).Info.ArmorRating); });
	V.RegisterNative(Inst, TEXT("GetAmmo"), [this, Held](FNativeCall& C) { C.Result = FormValue(Held(C).Info.Ammo, TEXT("Ammo")); });
	V.RegisterNative(Inst, TEXT("GetProjectileOverride"), [this, Held](FNativeCall& C)
	{
		// The weapon's own (FNAM), not its ammo's.
		const FHeld H = Held(C);
		FRecordData R;
		FFormKey Own = H.bOk && ReadRecord(H.Item, R) ? R.GetFormKey(Tag("FNAM"), 29) : FFormKey();
		if (const FCEItemEdit* E = H.bBase ? nullptr : FindWeaponEdit(H.Holder, H.Item)) if (const FFormKey* F = E->Form(ES::Projectile)) Own = *F;
		C.Result = FormValue(Own, TEXT("Projectile"));
	});
	V.RegisterNative(Inst, TEXT("GetFlag"), [Held, Int](FNativeCall& C) { C.Result = SV::MakeBool((Held(C).Info.WeaponFlags & uint32(Int(C, 1))) != 0); });
	V.RegisterNative(Inst, TEXT("GetDamageTypes"), [this, Held](FNativeCall& C)
	{
		TArray<SV> Items;
		for (const TPair<FFormKey, int32>& T : Held(C).Info.DamageTypes)
		{
			SV Info = VM->NewStruct(TEXT("InstanceData#DamageTypeInfo"));
			if (SV* M = FScriptVM::StructMember(Info, TEXT("type"))) *M = FormValue(T.Key, TEXT("Form"));
			if (SV* M = FScriptVM::StructMember(Info, TEXT("damage"))) *M = SV::MakeInt(T.Value);
			Items.Add(MoveTemp(Info));
		}
		C.Result = Array(TEXT("InstanceData#DamageTypeInfo"), MoveTemp(Items));
	});
	// Read from the record (WEAP DNAM / CRDT / FNAM, ARMO DATA) unless edited.
	V.RegisterNative(Inst, TEXT("GetReloadSpeed"), [Held, Extra](FNativeCall& C) { C.Result = SV::MakeFloat(Extra(Held(C), ES::ReloadSpeed, Tag("DNAM"), 8, 4, true)); });
	V.RegisterNative(Inst, TEXT("GetOutOfRangeMultiplier"), [Held, Extra](FNativeCall& C) { C.Result = SV::MakeFloat(Extra(Held(C), ES::OutOfRangeMult, Tag("DNAM"), 32, 4, true)); });
	V.RegisterNative(Inst, TEXT("GetAccuracyBonus"), [Held, Extra](FNativeCall& C) { C.Result = SV::MakeInt(int32(Extra(Held(C), ES::Accuracy, Tag("DNAM"), 105, 1, false))); });
	V.RegisterNative(Inst, TEXT("GetActionPointCost"), [Held, Extra](FNativeCall& C) { C.Result = SV::MakeFloat(Extra(Held(C), ES::ActionPointCost, Tag("DNAM"), 112, 4, true)); });
	V.RegisterNative(Inst, TEXT("GetStagger"), [Held, Extra](FNativeCall& C) { C.Result = SV::MakeInt(int32(Extra(Held(C), ES::Stagger, Tag("DNAM"), 124, 4, false))); });
	V.RegisterNative(Inst, TEXT("GetCritChargeBonus"), [Held, Extra](FNativeCall& C) { C.Result = SV::MakeFloat(Extra(Held(C), ES::CritChargeBonus, Tag("CRDT"), 4, 4, true)); });
	V.RegisterNative(Inst, TEXT("GetNumProjectiles"), [Held, Extra](FNativeCall& C) { C.Result = SV::MakeInt(int32(Extra(Held(C), ES::NumProjectiles, Tag("FNAM"), 28, 1, false))); });
	V.RegisterNative(Inst, TEXT("GetArmorHealth"), [Held, Extra](FNativeCall& C) { C.Result = SV::MakeInt(int32(Extra(Held(C), ES::ArmorHealth, Tag("DATA"), 8, 4, false))); });
	V.RegisterNative(Inst, TEXT("GetSkill"), [this, Held, ExtraForm](FNativeCall& C) { C.Result = FormValue(ExtraForm(Held(C), ES::Skill, Tag("DNAM"), 40), TEXT("ActorValue")); });
	V.RegisterNative(Inst, TEXT("GetResist"), [this, Held, ExtraForm](FNativeCall& C) { C.Result = FormValue(ExtraForm(Held(C), ES::Resist, Tag("DNAM"), 44), TEXT("ActorValue")); });
	V.RegisterNative(Inst, TEXT("GetAddAmmoList"), [this, Held, ExtraForm](FNativeCall& C) { C.Result = FormValue(ExtraForm(Held(C), ES::AddAmmoList, Tag("LNAM"), 0), TEXT("LeveledItem")); });

	// Setters.
	V.RegisterNative(Inst, TEXT("SetAmmoCapacity"), [SetStat, Int](FNativeCall& C) { SetStat(ES::Capacity, float(FMath::Max(Int(C, 1), 0)), C); });
	V.RegisterNative(Inst, TEXT("SetSpeed"), [SetStat, Float](FNativeCall& C) { SetStat(ES::Speed, FMath::Max(Float(C, 1), 0.01f), C); });
	V.RegisterNative(Inst, TEXT("SetReach"), [SetStat, Float](FNativeCall& C) { SetStat(ES::Reach, FMath::Max(Float(C, 1), 0.f), C); });
	V.RegisterNative(Inst, TEXT("SetMinRange"), [SetStat, Float](FNativeCall& C) { SetStat(ES::MinRange, FMath::Max(Float(C, 1), 0.f), C); });
	V.RegisterNative(Inst, TEXT("SetMaxRange"), [SetStat, Float](FNativeCall& C) { SetStat(ES::MaxRange, FMath::Max(Float(C, 1), 0.f), C); });
	V.RegisterNative(Inst, TEXT("SetAttackDelay"), [SetStat, Float](FNativeCall& C) { SetStat(ES::AttackDelay, FMath::Max(Float(C, 1), 0.f), C); });
	V.RegisterNative(Inst, TEXT("SetAttackDamage"), [SetStat, Int](FNativeCall& C) { SetStat(ES::Damage, float(FMath::Max(Int(C, 1), 0)), C); });
	V.RegisterNative(Inst, TEXT("SetCritMultiplier"), [SetStat, Float](FNativeCall& C) { SetStat(ES::CritMult, Float(C, 1), C); });
	V.RegisterNative(Inst, TEXT("SetCritChargeBonus"), [SetStat, Float](FNativeCall& C) { SetStat(ES::CritChargeBonus, Float(C, 1), C); });
	V.RegisterNative(Inst, TEXT("SetSightedTransition"), [SetStat, Float](FNativeCall& C) { SetStat(ES::SightedTransition, FMath::Max(Float(C, 1), 0.f), C); });
	V.RegisterNative(Inst, TEXT("SetWeight"), [SetStat, Float](FNativeCall& C) { SetStat(ES::Weight, FMath::Max(Float(C, 1), 0.f), C); });
	V.RegisterNative(Inst, TEXT("SetGoldValue"), [SetStat, Int](FNativeCall& C) { SetStat(ES::Value, float(FMath::Max(Int(C, 1), 0)), C); });
	V.RegisterNative(Inst, TEXT("SetArmorRating"), [SetStat, Int](FNativeCall& C) { SetStat(ES::ArmorRating, float(FMath::Max(Int(C, 1), 0)), C); });
	V.RegisterNative(Inst, TEXT("SetArmorHealth"), [SetStat, Int](FNativeCall& C) { SetStat(ES::ArmorHealth, float(FMath::Max(Int(C, 1), 0)), C); });
	V.RegisterNative(Inst, TEXT("SetNumProjectiles"), [SetStat, Int](FNativeCall& C) { SetStat(ES::NumProjectiles, float(FMath::Clamp(Int(C, 1), 0, 255)), C); });
	V.RegisterNative(Inst, TEXT("SetOutOfRangeMultiplier"), [SetStat, Float](FNativeCall& C) { SetStat(ES::OutOfRangeMult, Float(C, 1), C); });
	V.RegisterNative(Inst, TEXT("SetReloadSpeed"), [SetStat, Float](FNativeCall& C) { SetStat(ES::ReloadSpeed, FMath::Max(Float(C, 1), 0.01f), C); });
	V.RegisterNative(Inst, TEXT("SetStagger"), [SetStat, Int](FNativeCall& C) { SetStat(ES::Stagger, float(FMath::Max(Int(C, 1), 0)), C); });
	V.RegisterNative(Inst, TEXT("SetAccuracyBonus"), [SetStat, Int](FNativeCall& C) { SetStat(ES::Accuracy, float(FMath::Clamp(Int(C, 1), 0, 255)), C); });
	V.RegisterNative(Inst, TEXT("SetActionPointCost"), [SetStat, Float](FNativeCall& C) { SetStat(ES::ActionPointCost, FMath::Max(Float(C, 1), 0.f), C); });
	V.RegisterNative(Inst, TEXT("SetAmmo"), [SetForm](FNativeCall& C) { SetForm(ES::Ammo, C); });
	V.RegisterNative(Inst, TEXT("SetProjectileOverride"), [SetForm](FNativeCall& C) { SetForm(ES::Projectile, C); });
	V.RegisterNative(Inst, TEXT("SetAddAmmoList"), [SetForm](FNativeCall& C) { SetForm(ES::AddAmmoList, C); });
	V.RegisterNative(Inst, TEXT("SetSkill"), [SetForm](FNativeCall& C) { SetForm(ES::Skill, C); });
	V.RegisterNative(Inst, TEXT("SetResist"), [SetForm](FNativeCall& C) { SetForm(ES::Resist, C); });
	V.RegisterNative(Inst, TEXT("SetFlag"), [Held, Edit, Int](FNativeCall& C)
	{
		const uint32 Flag = uint32(Int(C, 1));
		const bool bSet = C.Args.IsValidIndex(2) && C.Args[2].AsBool();
		Edit(Held(C), [Flag, bSet](FCEItemEdit& E)
		{
			if (bSet) { E.FlagsOn |= Flag; E.FlagsOff &= ~Flag; }
			else { E.FlagsOff |= Flag; E.FlagsOn &= ~Flag; }
		});
	});
	V.RegisterNative(Inst, TEXT("SetDamageTypes"), [this, Held, Edit](FNativeCall& C)
	{
		TArray<TPair<FFormKey, int32>> Types;
		if (C.Args.Num() > 1 && C.Args[1].Array)
		{
			for (SV& Info : C.Args[1].Array->Items)
			{
				const SV* Type = FScriptVM::StructMember(Info, TEXT("type"));
				const SV* Damage = FScriptVM::StructMember(Info, TEXT("damage"));
				if (Type && Type->Object) Types.Emplace(FormOf(Type->Object), Damage ? FMath::Max(Damage->AsInt(), 0) : 0);
			}
		}
		Edit(Held(C), [&](FCEItemEdit& E) { E.bDamageTypes = true; E.DamageTypes = MoveTemp(Types); });
	});
}

void FCEItemEdit::ApplyTo(FItemRecordInfo& Info) const
{
	if (bKeywords) Info.Keywords = Keywords;
	auto Set = [this](EStat S, auto& Into) { if (const float* V = Stat(S)) Into = std::remove_reference_t<decltype(Into)>(*V); };
	Set(Damage, Info.Damage);
	Set(Speed, Info.Speed);
	Set(Reach, Info.Reach);
	Set(Capacity, Info.Capacity);
	Set(MinRange, Info.MinRange);
	Set(MaxRange, Info.MaxRange);
	Set(AttackDelay, Info.AttackDelay);
	Set(CritMult, Info.CritDamageMult);
	Set(SightedTransition, Info.SightedTransitionSeconds);
	Set(Weight, Info.Weight);
	Set(Value, Info.Value);
	Set(ArmorRating, Info.ArmorRating);
	if (const FFormKey* F = Form(Ammo)) Info.Ammo = *F;
	if (const FFormKey* F = Form(Projectile); F && !F->IsNull()) Info.Projectile = *F;
	if (const FFormKey* F = Form(Enchantment))
	{
		Info.Enchantments.Reset();
		if (!F->IsNull()) Info.Enchantments.Add(*F);
	}
	if (const FFormKey* F = Form(EquipType)) Info.EquipType = *F;
	Info.WeaponFlags = (Info.WeaponFlags | FlagsOn) & ~FlagsOff;
	if (bDamageTypes)
	{
		Info.DamageTypes = DamageTypes;
		Info.TypedDamage = 0;
		for (const TPair<FFormKey, int32>& T : DamageTypes) Info.TypedDamage += T.Value;
	}
}

uint32 FCEItemEdit::Hash() const
{
	uint32 H = HashCombine(GetTypeHash(bKeywords), GetTypeHash(FlagsOn * 31u + FlagsOff));
	for (const FFormKey& K : Keywords) H = HashCombine(H, GetTypeHash(K));
	for (const TPair<uint8, float>& S : Stats) H = HashCombine(H, HashCombine(S.Key, GetTypeHash(S.Value)));
	for (const TPair<uint8, FFormKey>& F : Forms) H = HashCombine(H, HashCombine(F.Key, GetTypeHash(F.Value)));
	for (const TPair<FFormKey, int32>& T : DamageTypes) H = HashCombine(H, HashCombine(GetTypeHash(T.Key), T.Value));
	return HashCombine(H, bDamageTypes);
}

FArchive& operator<<(FArchive& Ar, FCEItemEdit& Edit)
{
	uint8 Version = 1;
	Ar << Version << Edit.bKeywords << Edit.Keywords << Edit.Stats << Edit.Forms << Edit.FlagsOn << Edit.FlagsOff << Edit.bDamageTypes;
	int32 Num = Edit.DamageTypes.Num();
	Ar << Num;
	if (Ar.IsLoading()) Edit.DamageTypes.SetNum(FMath::Clamp(Num, 0, 1024));
	for (TPair<FFormKey, int32>& T : Edit.DamageTypes) Ar << T.Key << T.Value;
	return Ar;
}

TArray<uint8> FCEItemEdit::ToBytes() const
{
	TArray<uint8> Out;
	FMemoryWriter W(Out);
	W << const_cast<FCEItemEdit&>(*this);
	return Out;
}

FCEItemEdit FCEItemEdit::FromBytes(const TArray<uint8>& Bytes)
{
	FCEItemEdit Out;
	if (Bytes.IsEmpty()) return Out;
	FMemoryReader R(Bytes);
	R << Out;
	if (R.IsError()) Out = FCEItemEdit();
	return Out;
}

// ---------------------------------------------------------------- Record edits (FCERecordEdits)

bool FCERecordEdits::IsEmpty() const
{
	return Recipes.IsEmpty() && ScrapItems.IsEmpty() && ScrapScalars.IsEmpty() && MiscComponents.IsEmpty() && ModPriorities.IsEmpty() && ModMaxRanks.IsEmpty()
		&& EmbeddedMods.IsEmpty() && LocationParents.IsEmpty();
}

const FCERecordEdits::FCounts* FCERecordEdits::RecipeComponents(const FFormKey& Recipe) const
{
	const FRecipe* R = Recipes.Find(Recipe);
	return R && R->Components.IsSet() ? &R->Components.GetValue() : nullptr;
}

TArray<FCERecordEdits::FField> FCERecordEdits::RecordFields() const
{
	TArray<FField> Out;
	auto FormField = [&Out](const FFormKey& Form, uint32 Field, const FFormKey& Value)
	{
		FField& F = Out.AddDefaulted_GetRef();
		F.Form = Form;
		F.Field = Field;
		F.bForm = true;
		F.Value = Value;
	};
	auto Bytes = [&Out](const FFormKey& Form, uint32 Field, int32 Offset, const void* Data, int32 Size)
	{
		FField& F = Out.AddDefaulted_GetRef();
		F.Form = Form;
		F.Field = Field;
		F.Offset = Offset;
		F.Bytes = TArray<uint8>(static_cast<const uint8*>(Data), Size);
	};
	for (const TPair<FFormKey, FRecipe>& R : Recipes)
	{
		if (R.Value.Created.IsSet()) FormField(R.Key, CEData::MakeTag("CNAM"), R.Value.Created.GetValue());
		if (R.Value.Workbench.IsSet()) FormField(R.Key, CEData::MakeTag("BNAM"), R.Value.Workbench.GetValue());
		// INTV: created count, priority (uint16 each).
		if (R.Value.Count.IsSet()) { const uint16 V = uint16(FMath::Clamp(R.Value.Count.GetValue(), 0, 65535)); Bytes(R.Key, CEData::MakeTag("INTV"), 0, &V, 2); }
		if (R.Value.Priority.IsSet()) { const uint16 V = uint16(FMath::Clamp(R.Value.Priority.GetValue(), 0, 65535)); Bytes(R.Key, CEData::MakeTag("INTV"), 2, &V, 2); }
	}
	for (const TPair<FFormKey, FFormKey>& P : ScrapItems) FormField(P.Key, CEData::MakeTag("MNAM"), P.Value);
	for (const TPair<FFormKey, FFormKey>& P : ScrapScalars) FormField(P.Key, CEData::MakeTag("GNAM"), P.Value);
	// OMOD DATA: include count, property count (u32), two bools, form type (u32), then max rank (u8).
	for (const TPair<FFormKey, int32>& P : ModMaxRanks) { const uint8 V = uint8(FMath::Clamp(P.Value, 0, 255)); Bytes(P.Key, CEData::MakeTag("DATA"), 14, &V, 1); }
	for (const TPair<FFormKey, FFormKey>& P : EmbeddedMods) FormField(P.Key, CEData::MakeTag("NNAM"), P.Value);
	for (const TPair<FFormKey, FFormKey>& P : LocationParents) FormField(P.Key, CEData::MakeTag("PNAM"), P.Value);
	return Out;
}

namespace
{
	void SerializeCounts(FArchive& Ar, FCERecordEdits::FCounts& Counts)
	{
		// (Written and read to the same limit: a longer list keeps its first MaxCounts.)
		int32 Num = FMath::Min(Counts.Num(), FCERecordEdits::MaxCounts);
		Ar << Num;
		if (Ar.IsLoading())
		{
			if (Num < 0 || Num > FCERecordEdits::MaxCounts)
			{
				Ar.SetError();
				Counts.Reset();
				return;
			}
			Counts.SetNum(Num);
		}
		for (int32 i = 0; i < Num && !Ar.IsError(); ++i) Ar << Counts[i].Key << Counts[i].Value;
	}

	void SerializeRecipe(FArchive& Ar, FCERecordEdits::FRecipe& R)
	{
		bool bComponents = R.Components.IsSet();
		Ar << bComponents;
		if (Ar.IsLoading())
		{
			R.Components.Reset();
			if (bComponents) R.Components.Emplace();
		}
		if (bComponents) SerializeCounts(Ar, R.Components.GetValue());
		Ar << R.Created << R.Workbench << R.Count << R.Priority;
	}

	/** Keyed maps written as count + entries (loading replaces what's there). */
	template <typename TValue, typename TFn>
	void SerializeMap(FArchive& Ar, TMap<FFormKey, TValue>& Map, TFn&& Value)
	{
		int32 Num = Map.Num();
		Ar << Num;
		if (Ar.IsLoading())
		{
			Map.Reset();
			for (int32 i = 0; i < Num && !Ar.IsError(); ++i)
			{
				FFormKey Key;
				TValue V{};
				Ar << Key;
				Value(V);
				Map.Add(Key, MoveTemp(V));
			}
			return;
		}
		for (TPair<FFormKey, TValue>& P : Map)
		{
			Ar << P.Key;
			Value(P.Value);
		}
	}
}

FArchive& operator<<(FArchive& Ar, FCERecordEdits& Edits)
{
	uint8 Version = 1;
	Ar << Version;
	if (Version != 1)
	{
		Ar.SetError();
		return Ar;
	}
	SerializeMap(Ar, Edits.Recipes, [&Ar](FCERecordEdits::FRecipe& R) { SerializeRecipe(Ar, R); });
	SerializeMap(Ar, Edits.MiscComponents, [&Ar](FCERecordEdits::FCounts& C) { SerializeCounts(Ar, C); });
	Ar << Edits.ScrapItems << Edits.ScrapScalars << Edits.ModPriorities << Edits.ModMaxRanks << Edits.EmbeddedMods << Edits.LocationParents;
	return Ar;
}

TArray<uint8> FCERecordEdits::ToBytes() const
{
	TArray<uint8> Out;
	FMemoryWriter W(Out);
	W << const_cast<FCERecordEdits&>(*this);
	return Out;
}

FCERecordEdits FCERecordEdits::FromBytes(const TArray<uint8>& Bytes)
{
	FCERecordEdits Out;
	if (Bytes.IsEmpty()) return Out;
	FMemoryReader R(Bytes);
	R << Out;
	if (R.IsError()) Out = FCERecordEdits();
	return Out;
}

namespace
{
	// What's laid on each game data (plain data and weak pointers only: no UObjects). Fields: each as laid now and as
	// its record had it before (put back when the edit goes); Edits: what the catalogs read (any thread, under the
	// lock). One per game data, so pushing to another (a test loading its own) leaves this one's as they are.
	using FLaidKey = TTuple<FFormKey, uint32, int32>;
	struct FLaidField { FCERecordEdits::FField Now, Was; };
	struct FLaidOn
	{
		TWeakPtr<const FCEGameData> Data;
		TMap<FLaidKey, FLaidField> Fields;
		TSharedPtr<const FCERecordEdits> Edits;
		TArray<uint8> Bytes;
	};
	FCriticalSection RecordEditsLock;
	TArray<FLaidOn> LaidOn;
	std::atomic<int32> RecordEditsRevision{ 0 };
	/** A client: the host's edits are in use while what set them (its game state) is; its own scripts' pushes wait. */
	TWeakObjectPtr<const UObject> HostEditsOwner;

	void LayField(FCEFieldEdits& Edits, const FCERecordEdits::FField& F)
	{
		if (F.bForm)
		{
			TArray<FFormKey> Forms;
			if (!F.Value.IsNull()) Forms.Add(F.Value);
			Edits.SetForms(F.Form, F.Field, Forms);
		}
		else Edits.Set(F.Form, F.Field, F.Offset, F.Bytes);
	}

	/** Data's entry (made if new); those of game data that's gone are dropped. Under the lock. */
	FLaidOn& LaidFor(const TSharedPtr<const FCEGameData>& Data)
	{
		LaidOn.RemoveAll([](const FLaidOn& L) { return !L.Data.IsValid(); });
		for (FLaidOn& L : LaidOn) if (L.Data.Pin() == Data) return L;
		FLaidOn& L = LaidOn.AddDefaulted_GetRef();
		L.Data = Data;
		return L;
	}

	TArray<FFormKey> PushEdits(const TSharedPtr<const FCEGameData>& Data, const FCERecordEdits& Edits)
	{
		TArray<FFormKey> Touched;
		if (!Data) return Touched;
		FScopeLock Guard(&RecordEditsLock);
		FLaidOn& On = LaidFor(Data);
		FCEFieldEdits& FieldEdits = Data->GetFieldEdits();
		TSet<FLaidKey> Wanted;
		for (const FCERecordEdits::FField& F : Edits.RecordFields())
		{
			const FLaidKey Key(F.Form, F.Field, F.Offset);
			Wanted.Add(Key);
			FLaidField* At = On.Fields.Find(Key);
			if (At && At->Now.SameValue(F)) continue;
			if (!At)
			{
				// What the record has before anything is laid there. A form of a mod no longer installed is kept in the
				// edits (saved again) and laid once it's back; a number in a field the record lacks has nothing to lie on.
				FRecordData R;
				FString Error;
				if (!Data->GetDatabase().Read(F.Form, R, Error)) continue;
				FCERecordEdits::FField Was = F;
				if (F.bForm) Was.Value = R.GetFormKey(F.Field);
				else
				{
					const TConstArrayView<uint8> B = R.Get(F.Field);
					if (F.Offset < 0 || F.Offset + F.Bytes.Num() > B.Num()) continue;
					Was.Bytes = TArray<uint8>(B.GetData() + F.Offset, F.Bytes.Num());
				}
				At = &On.Fields.Add(Key, FLaidField{ Was, Was });
			}
			LayField(FieldEdits, F);
			At->Now = F;
			Touched.AddUnique(F.Form);
		}
		for (auto It = On.Fields.CreateIterator(); It; ++It)
		{
			if (Wanted.Contains(It.Key())) continue;
			LayField(FieldEdits, It.Value().Was);
			Touched.AddUnique(It.Value().Was.Form);
			It.RemoveCurrent();
		}
		// The lists (and everything else) for the catalogs; the revision moves only when something changed.
		TArray<uint8> Bytes = Edits.ToBytes();
		if (Bytes != On.Bytes || !Touched.IsEmpty())
		{
			On.Bytes = MoveTemp(Bytes);
			On.Edits = MakeShared<const FCERecordEdits>(Edits);
			++RecordEditsRevision;
		}
		return Touched;
	}
}

TArray<FFormKey> CEWorld::PushRecordEdits(const TSharedPtr<const FCEGameData>& Data, const FCERecordEdits& Edits)
{
	// (A client's own scripts - which don't run - would only push nothing over the host's.)
	if (HostEditsOwner.IsValid()) return {};
	return PushEdits(Data, Edits);
}

TArray<FFormKey> CEWorld::PushHostRecordEdits(const TSharedPtr<const FCEGameData>& Data, const TArray<uint8>& Bytes, const UObject* Owner)
{
	HostEditsOwner = Owner;
	return PushEdits(Data, FCERecordEdits::FromBytes(Bytes));
}

TSharedRef<const FCERecordEdits> CEWorld::GetRecordEdits(const FCEGameData& Data)
{
	FScopeLock Guard(&RecordEditsLock);
	for (const FLaidOn& L : LaidOn)
	{
		const TSharedPtr<const FCEGameData> D = L.Data.Pin();
		if (D.Get() == &Data && L.Edits) return L.Edits.ToSharedRef();
	}
	static const TSharedRef<const FCERecordEdits> None = MakeShared<const FCERecordEdits>();
	return None;
}

int32 CEWorld::GetRecordEditRevision() { return RecordEditsRevision.load(); }

const FCEItemEdit* UCEScriptSubsystem::FindWeaponEdit(const FFormKey& Holder, const FFormKey& Weapon) const
{
	return State ? State->WeaponEdits.Find({ Holder, Weapon }) : nullptr;
}

int32 UCEScriptSubsystem::GetWeaponEditRevision() const { return State ? State->WeaponEditRevision : 0; }
