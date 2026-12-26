// SPDX-License-Identifier: MIT
// References and actors: actor values, keywords, inventory, factions, perks, life and death, locks, links, placement,
// references created by scripts, sounds. Characters (the players, NPCs the game module runs) keep their own state
// through the subsystem's character callbacks; everything else is kept in the script state, filled from the records
// on first use.
#include "CEScriptState.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEData/ItemRecords.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	const FName RuntimePlugin(TEXT("<runtime>"));

	/** (form id, int32) pairs of a repeated 8-byte field (CNTO items, PRPS values, SNAM factions). */
	template <typename TValue>
	void Pairs(const FRecordData& R, uint32 Field, TFunctionRef<void(const FFormKey&, TValue)> Visit)
	{
		for (int32 i = 0; i < R.Count(Field); ++i)
		{
			const TConstArrayView<uint8> B = R.Get(Field, i);
			// (NPC_ SNAM is 5 bytes in Fallout 4: the faction and an int8 rank; CNTO and PRPS are 8.)
			constexpr int32 ValueSize = sizeof(TValue) <= 4 ? int32(sizeof(TValue)) : 4;
			if (B.Num() < 4 + ValueSize) continue;
			uint32 Id = 0;
			TValue Value{};
			FMemory::Memcpy(&Id, B.GetData(), 4);
			FMemory::Memcpy(&Value, B.GetData() + 4, ValueSize);
			if (Id) Visit(R.ResolveFormId(Id), Value);
		}
	}
}

void UCEScriptSubsystem::RegisterReferenceNatives()
{
	FScriptVM& V = *VM;
	const FName Ref(TEXT("ObjectReference")), Actor(TEXT("Actor"));
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	auto Int = [](const FNativeCall& C, int32 i, int32 Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Float = [](const FNativeCall& C, int32 i, float Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };

	// A reference's base object: created references keep theirs; the player's is the player actor base.
	auto BaseOf = [this](const FFormKey& Reference) -> FFormKey
	{
		if (const FFormKey* Created = State->Created.Find(Reference)) return *Created;
		if (IsPlayerReference(Reference)) return FFormKey(FName(TEXT("Fallout4.esm")), 0x7);
		FRecordData R;
		return ReadRecord(Reference, R) ? R.GetFormKey(Tag("NAME")) : FFormKey();
	};
	auto IsCharacter = [this](const FFormKey& Reference) { return IsPlayerReference(Reference) || FormType(Reference) == Tag("ACHR"); };
	V.RegisterNative(Ref, TEXT("GetBaseObject"), [this, Self, BaseOf](FNativeCall& C) { C.Result = FormValue(BaseOf(Self(C)), TEXT("Form")); });
	for (const TCHAR* Name : { TEXT("GetActorBase"), TEXT("GetLeveledActorBase") })
	{
		V.RegisterNative(Actor, Name, [this, Self, BaseOf](FNativeCall& C) { C.Result = FormValue(BaseOf(Self(C)), TEXT("ActorBase")); });
	}

	// ---------------------------------------------------------------- actor values: set base, else the base object's PRPS, else 0
	auto BaseValue = [this](const FFormKey& Reference, const FFormKey& Value) { return GetActorBaseValue(Reference, Value); };
	auto CurrentValue = [this](const FFormKey& Reference, const FFormKey& Value) { return GetActorValue(Reference, Value); };
	V.RegisterNative(Ref, TEXT("GetValue"), [this, Self, CurrentValue](FNativeCall& C) { C.Result = SV::MakeFloat(CurrentValue(Self(C), ArgForm(C, 0))); });
	V.RegisterNative(Ref, TEXT("GetBaseValue"), [this, Self, BaseValue](FNativeCall& C) { C.Result = SV::MakeFloat(BaseValue(Self(C), ArgForm(C, 0))); });
	V.RegisterNative(Ref, TEXT("GetValuePercentage"), [this, Self, BaseValue, CurrentValue](FNativeCall& C)
	{
		const float Base = BaseValue(Self(C), ArgForm(C, 0));
		C.Result = SV::MakeFloat(Base > 0.f ? CurrentValue(Self(C), ArgForm(C, 0)) / Base : 1.f);
	});
	V.RegisterNative(Ref, TEXT("SetValue"), [this, Self, Float](FNativeCall& C)
	{
		const FFormKey AV = ArgForm(C, 0);
		if (AV.IsNull()) return;
		State->BaseValues.FindOrAdd(Self(C)).Add(AV, Float(C, 1, 0.f));
		State->Values.FindOrAdd(Self(C)).Add(AV, Float(C, 1, 0.f));
	});
	const TPair<const TCHAR*, float> Mods[] = { { TEXT("ModValue"), 1.f }, { TEXT("DamageValue"), -1.f }, { TEXT("RestoreValue"), 1.f } };
	for (const TPair<const TCHAR*, float>& M : Mods)
	{
		const float Sign = M.Value;
		const bool bRestore = FCString::Strcmp(M.Key, TEXT("RestoreValue")) == 0;
		V.RegisterNative(Ref, M.Key, [this, Self, Float, CurrentValue, BaseValue, Sign, bRestore](FNativeCall& C)
		{
			const FFormKey Me = Self(C), AV = ArgForm(C, 0);
			if (AV.IsNull()) return;
			float Value = CurrentValue(Me, AV) + Sign * Float(C, 1, 0.f);
			if (bRestore) Value = FMath::Min(Value, BaseValue(Me, AV));
			// Rads: DamageValue adds radiation, RestoreValue takes it away (down to 0); ModValue as given, not below 0.
			if (IsInvertedValue(AV))
			{
				const float Now = CurrentValue(Me, AV), By = Float(C, 1, 0.f);
				Value = FMath::Max(0.f, Sign < 0.f ? Now + By : bRestore ? Now - By : Now + By);
			}
			State->Values.FindOrAdd(Me).Add(AV, Value);
		});
	}

	// ---------------------------------------------------------------- keywords: scripts' changes, the reference's, its base's
	auto HasKeyword = [this, BaseOf](const FFormKey& Reference, const FFormKey& Keyword) -> bool
	{
		if (Keyword.IsNull()) return false;
		if (const TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Reference); Removed && Removed->Contains(Keyword)) return false;
		if (const TSet<FFormKey>* Added = State->KeywordsAdded.Find(Reference); Added && Added->Contains(Keyword)) return true;
		// Its quest aliases' keywords (while their quests run).
		if (AliasGivesKeyword(Reference, Keyword)) return true;
		// Carried as itself: as its holder has it, mods and all.
		if (const FFormKey* Holder = State->InContainer.Find(Reference); Holder && CarriedItemKeywords && CarriedItemKeywords(*Holder, BaseOf(Reference)).Contains(Keyword)) return true;
		for (const FFormKey& Form : { Reference, BaseOf(Reference) })
		{
			// Keywords scripts put on (or took off) the base form itself (LL_FourPlay.AddKeywordToForm).
			if (Form != Reference)
			{
				if (const TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Form); Removed && Removed->Contains(Keyword)) return false;
				if (const TSet<FFormKey>* Added = State->KeywordsAdded.Find(Form); Added && Added->Contains(Keyword)) return true;
			}
			FRecordData R;
			if (!ReadRecord(Form, R)) continue;
			auto Listed = [&Keyword](const FRecordData& Record)
			{
				const TConstArrayView<uint8> K = Record.Get(Tag("KWDA"));
				for (int32 o = 0; o + 4 <= K.Num(); o += 4)
				{
					uint32 Id;
					FMemory::Memcpy(&Id, K.GetData() + o, 4);
					if (Record.ResolveFormId(Id) == Keyword) return true;
				}
				return false;
			};
			if (Listed(R)) return true;
			// An actor has its race's keywords too.
			if (Form != Reference && R.Type == Tag("NPC_"))
			{
				const FFormKey Race = R.GetFormKey(Tag("RNAM"));
				FRecordData RaceRecord;
				if (!Race.IsNull() && ReadRecord(Race, RaceRecord) && Listed(RaceRecord)) return true;
			}
		}
		// A placed weapon or apparel: its mods' keywords too (its default ones, and those scripts fitted: the legendary
		// quest's rules look at the weapon it placed for its kind, ma_HuntingRifle and the like).
		const FFormKey Base = BaseOf(Reference);
		const uint32 Type = Base.IsNull() ? 0 : FormType(Base);
		if (Type == Tag("WEAP") || Type == Tag("ARMO"))
		{
			FItemRecordInfo Info;
			if (const TSharedPtr<const FCEGameData> Data = GameData(); Data && CEWorld::ReadItem(*Data, Base, Info))
			{
				const TArray<FFormKey>* Mods = State->ReferenceMods.Find(Reference);
				const TConstArrayView<FFormKey> Attached = Mods ? TConstArrayView<FFormKey>(*Mods) : TConstArrayView<FFormKey>();
				if (Type == Tag("WEAP")) CEWorld::ApplyWeaponMods(*Data, Info, Attached);
				else CEWorld::ApplyArmorMods(*Data, Info, Attached);
				if (Info.Keywords.Contains(Keyword)) return true;
			}
		}
		return false;
	};
	ReferenceKeywordCheck = HasKeyword;
	V.RegisterNative(Ref, TEXT("HasKeyword"), [this, Self, HasKeyword](FNativeCall& C) { C.Result = SV::MakeBool(HasKeyword(Self(C), ArgForm(C, 0))); });
	V.RegisterNative(Ref, TEXT("AddKeyword"), [this, Self](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Self(C))) Removed->Remove(K);
		if (!K.IsNull()) State->KeywordsAdded.FindOrAdd(Self(C)).Add(K);
	});
	V.RegisterNative(Ref, TEXT("RemoveKeyword"), [this, Self](FNativeCall& C)
	{
		const FFormKey K = ArgForm(C, 0);
		if (TSet<FFormKey>* Added = State->KeywordsAdded.Find(Self(C))) Added->Remove(K);
		if (!K.IsNull()) State->KeywordsRemoved.FindOrAdd(Self(C)).Add(K);
	});

	// ---------------------------------------------------------------- inventory
	// Non-characters: their base's CNTO on first use, leveled lists rolled (ReferenceContents).
	auto Contents = [this](const FFormKey& Reference) -> TMap<FFormKey, int32>& { return ReferenceContents(Reference); };
	auto Change = [this](const FFormKey& Reference, const FFormKey& Item, int32 Count) -> int32
	{
		if (Reference.IsNull() || Item.IsNull() || Count == 0) return 0;
		if (ChangeCharacterInventory && ChangeCharacterInventory(Reference, Item, Count)) return Count;
		return ChangeReferenceItem(Reference, Item, Count);
	};
	auto Count = [this, Contents](const FFormKey& Reference, const FFormKey& Item) -> int32
	{
		if (CountCharacterItem)
		{
			const int32 N = CountCharacterItem(Reference, Item);
			if (N >= 0) return N;
		}
		const int32* N = Contents(Reference).Find(Item);
		return N ? *N : 0;
	};
	// References in containers (AddItem of a reference): the reference itself goes in, out of the world, and the holder
	// counts one of its base item.
	auto IsLooseReference = [this](const FFormKey& Key)
	{
		if (Key.IsNull() || IsPlayerReference(Key)) return false;
		if (const FFormKey* Base = State->Created.Find(Key))
		{
			const uint32 T = FormType(*Base);
			return T != Tag("NPC_") && T != Tag("LVLN");
		}
		return FormType(Key) == Tag("REFR");
	};
	auto TakeOut = [this, BaseOf, Change](const FFormKey& Reference) -> FFormKey
	{
		FFormKey Old;
		if (const FFormKey* In = State->InContainer.Find(Reference))
		{
			Old = *In;
			State->InContainer.Remove(Reference);
			Change(Old, BaseOf(Reference), -FMath::Max(1, State->DroppedCounts.FindRef(Reference)));
		}
		return Old;
	};
	auto PutIn = [this, BaseOf, Change, TakeOut](const FFormKey& Reference, const FFormKey& To) -> FFormKey
	{
		const FFormKey Old = TakeOut(Reference);
		if (Old.IsNull()) SetEnabled(Reference, false); // out of the world (IsDisabled still says no: see below)
		State->InContainer.Add(Reference, To);
		// (A stack - ten rounds a machine made - goes in whole.)
		Change(To, BaseOf(Reference), FMath::Max(1, State->DroppedCounts.FindRef(Reference)));
		// Its mods go with it (the legendary quest fits its mod to the item it placed, then gives it to the actor).
		if (const TArray<FFormKey>* Mods = State->ReferenceMods.Find(Reference); Mods && Mods->Num())
		{
			TArray<FFormKey>& Carried = State->ItemMods.FindOrAdd(To).FindOrAdd(BaseOf(Reference));
			for (const FFormKey& Mod : *Mods) Carried.AddUnique(Mod);
			++ItemModsRevision;
			UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s's %d mods go with it into %s"), *Reference.ToString(), Mods->Num(), *To.ToString());
		}
		SendRefEvent(Reference, TEXT("OnContainerChanged"), { FormValue(To, TEXT("ObjectReference")), FormValue(Old, TEXT("ObjectReference")) });
		return Old;
	};
	// The references of a base item a container holds (moved along when that item is).
	auto HeldOf = [this, BaseOf](const FFormKey& Holder, const FFormKey& Base)
	{
		TArray<FFormKey> Out;
		for (const TPair<FFormKey, FFormKey>& P : State->InContainer) if (P.Value == Holder && (Base.IsNull() || BaseOf(P.Key) == Base)) Out.Add(P.Key);
		return Out;
	};
	auto Discard = [this, TakeOut](const FFormKey& Reference)
	{
		TakeOut(Reference);
		State->Deleted.Add(Reference);
		SetEnabled(Reference, false);
	};
	V.RegisterNative(Ref, TEXT("GetContainer"), [this, Self, BaseOf, Count](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		const FFormKey* In = State->InContainer.Find(Me);
		// (Taken out some way scripts didn't see, a player's transfer: nobody holds it now.)
		if (In && Count(*In, BaseOf(Me)) <= 0) { State->InContainer.Remove(Me); In = nullptr; }
		C.Result = FormValue(In ? *In : FFormKey(), TEXT("ObjectReference"));
	});
	V.RegisterNative(Ref, TEXT("AddItem"), [this, Self, Int, Bool, Change, IsLooseReference, PutIn, BaseOf](FNativeCall& C)
	{
		const FFormKey Item = ArgForm(C, 0);
		if (IsLooseReference(Item))
		{
			const FFormKey Me = Self(C);
			if (const FFormKey* In = State->InContainer.Find(Item); In && *In == Me) return;
			const FFormKey From = PutIn(Item, Me);
			const FFormKey Base = BaseOf(Item);
			SendInventoryEvent(Me, TEXT("OnItemAdded"), Base, { FormValue(Base, TEXT("Form")), SV::MakeInt(FMath::Max(1, State->DroppedCounts.FindRef(Item))), FormValue(Item, TEXT("ObjectReference")), FormValue(From, TEXT("ObjectReference")) });
			if (!From.IsNull()) SendInventoryEvent(From, TEXT("OnItemRemoved"), Base, { FormValue(Base, TEXT("Form")), SV::MakeInt(1), FormValue(Item, TEXT("ObjectReference")), FormValue(Me, TEXT("ObjectReference")) });
			return;
		}
		// A leveled list is what it gives, rolled at the place's level (a character's: its own), as the game adds it: a
		// butcher's meat list is meat in its hopper, a trap's disarm reward the gears and springs, each said by name.
		if (FormType(Item) == Tag("LVLI"))
		{
			const FFormKey Me = Self(C);
			const TSharedPtr<const FCEGameData> Data = GameData();
			const bool bCharacter = CountCharacterItem && CountCharacterItem(Me, FFormKey()) >= 0;
			const int32 Level = bCharacter ? (GetActorLevel ? GetActorLevel(Me) : 1) : GetContentsLevel ? GetContentsLevel(Me, CurrentCellOf(Me)) : 0;
			const TArray<FCEInventoryItem> Rolled = Data ? CEWorld::RollInventoryEntry(*Data, Item, FMath::Max(1, Int(C, 1, 1)), FMath::Rand(), Level) : TArray<FCEInventoryItem>();
			UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: leveled list %s into %s gives %d kinds of item (level %d)"), *Item.ToString(), *Me.ToString(), Rolled.Num(), Level);
			for (const FCEInventoryItem& R : Rolled)
			{
				const FFormKey Got = R.Item.ToKey();
				if (FormType(Got) == Tag("LVLI")) continue;
				const int32 Added = Change(Me, Got, R.Count);
				if (Added > 0 && IsPlayerReference(Me) && !Bool(C, 2, false) && ShowNotification && Data)
				{
					const FString Name = Data->GetDisplayName(Got);
					if (!Name.IsEmpty()) ShowNotification(Added > 1 ? FString::Printf(TEXT("%s (%d) added"), *Name, Added) : FString::Printf(TEXT("%s added"), *Name));
				}
				if (Added > 0) SendInventoryEvent(Me, TEXT("OnItemAdded"), Got, { FormValue(Got, TEXT("Form")), SV::MakeInt(Added), SV(), SV() });
			}
			return;
		}
		const int32 N = Change(Self(C), Item, FMath::Max(1, Int(C, 1, 1)));
		if (N > 0 && IsPlayerReference(Self(C)) && !Bool(C, 2, false) && ShowNotification)
		{
			const TSharedPtr<const FCEGameData> Data = GameData();
			const FString Name = Data ? Data->GetDisplayName(Item) : FString();
			if (!Name.IsEmpty()) ShowNotification(N > 1 ? FString::Printf(TEXT("%s (%d) added"), *Name, N) : FString::Printf(TEXT("%s added"), *Name));
		}
		SendInventoryEvent(Self(C), TEXT("OnItemAdded"), Item, { FormValue(Item, TEXT("Form")), SV::MakeInt(N), SV(), SV() });
	});
	V.RegisterNative(Ref, TEXT("RemoveItem"), [this, Self, Int, Change, Count, IsLooseReference, PutIn, Discard, HeldOf, BaseOf](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Item = ArgForm(C, 0), To = ArgForm(C, 3);
		if (IsLooseReference(Item))
		{
			// That very reference: on to the other container, else out of the game.
			if (const FFormKey* In = State->InContainer.Find(Item); !In || *In != Me) return;
			if (!To.IsNull()) PutIn(Item, To); else Discard(Item);
			const FFormKey Base = BaseOf(Item);
			SendInventoryEvent(Me, TEXT("OnItemRemoved"), Base, { FormValue(Base, TEXT("Form")), SV::MakeInt(1), FormValue(Item, TEXT("ObjectReference")), FormValue(To, TEXT("ObjectReference")) });
			if (!To.IsNull()) SendInventoryEvent(To, TEXT("OnItemAdded"), Base, { FormValue(Base, TEXT("Form")), SV::MakeInt(1), FormValue(Item, TEXT("ObjectReference")), FormValue(Me, TEXT("ObjectReference")) });
			return;
		}
		const int32 Want = Int(C, 1, 1);
		const int32 N = FMath::Min(Want < 0 ? Count(Me, Item) : Want, Count(Me, Item));
		if (N <= 0) return;
		// References of that item it holds go first, as themselves.
		int32 Left = N;
		for (const FFormKey& Held : HeldOf(Me, Item))
		{
			if (Left <= 0) break;
			if (!To.IsNull()) PutIn(Held, To); else Discard(Held);
			--Left;
		}
		Change(Me, Item, -Left);
		if (!To.IsNull()) Change(To, Item, Left);
		SendInventoryEvent(Me, TEXT("OnItemRemoved"), Item, { FormValue(Item, TEXT("Form")), SV::MakeInt(N), SV(), FormValue(To, TEXT("ObjectReference")) });
		if (!To.IsNull()) SendInventoryEvent(To, TEXT("OnItemAdded"), Item, { FormValue(Item, TEXT("Form")), SV::MakeInt(N), SV(), FormValue(Me, TEXT("ObjectReference")) });
	});
	V.RegisterNative(Ref, TEXT("GetItemCount"), [this, Self, Count, Contents](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Item = ArgForm(C, 0);
		if (Item.IsNull())
		{
			if (CountCharacterItem)
			{
				const int32 N = CountCharacterItem(Me, FFormKey());
				if (N >= 0) { C.Result = SV::MakeInt(N); return; }
			}
			int32 Total = 0;
			for (const TPair<FFormKey, int32>& I : Contents(Me)) Total += I.Value;
			C.Result = SV::MakeInt(Total);
			return;
		}
		// A form list counts its forms.
		if (FormType(Item) == Tag("FLST"))
		{
			FRecordData R;
			int32 Total = 0;
			if (ReadRecord(Item, R))
			{
				for (int32 i = 0; i < R.Count(Tag("LNAM")); ++i)
				{
					uint32 Id = 0;
					if (R.Read(Tag("LNAM"), 0, Id, i) && Id) Total += Count(Me, R.ResolveFormId(Id));
				}
			}
			C.Result = SV::MakeInt(Total);
			return;
		}
		C.Result = SV::MakeInt(Count(Me, Item));
	});
	V.RegisterNative(Ref, TEXT("RemoveAllItems"), [this, Self, Change, Contents, HeldOf, PutIn, Discard](FNativeCall& C)
	{
		const FFormKey Me = Self(C), To = ArgForm(C, 0);
		for (const FFormKey& Held : HeldOf(Me, FFormKey()))
		{
			if (!To.IsNull()) PutIn(Held, To); else Discard(Held);
		}
		const TMap<FFormKey, int32> Items = Contents(Me);
		for (const TPair<FFormKey, int32>& I : Items)
		{
			Change(Me, I.Key, -I.Value);
			if (!To.IsNull()) Change(To, I.Key, I.Value);
		}
	});
	V.RegisterNative(Actor, TEXT("EquipItem"), [this, Self, Change, Count, Bool](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Item = ArgForm(C, 0);
		if (Count(Me, Item) == 0) Change(Me, Item, 1);
		if (EquipCharacterItem) EquipCharacterItem(Me, Item, true);
	});
	V.RegisterNative(Actor, TEXT("UnequipItem"), [this, Self](FNativeCall& C) { if (EquipCharacterItem) EquipCharacterItem(Self(C), ArgForm(C, 0), false); });

	// ---------------------------------------------------------------- factions: scripts' ranks, else the base's SNAM; -2 = not a member
	auto Rank = [this, BaseOf](const FFormKey& Reference, const FFormKey& Faction) -> int32
	{
		if (const TMap<FFormKey, int32>* Set = State->FactionRanks.Find(Reference))
		{
			if (const int32* R = Set->Find(Faction)) return *R;
		}
		int32 Out = -2;
		FRecordData R;
		if (ReadRecord(BaseOf(Reference), R)) Pairs<int8>(R, Tag("SNAM"), [&](const FFormKey& F, int8 Rank) { if (F == Faction) Out = Rank; });
		// Not by its base: an alias holding it may put it in the faction.
		return Out >= 0 ? Out : AliasFactionRank(Reference, Faction);
	};
	V.RegisterNative(Actor, TEXT("GetFactionRank"), [this, Self, Rank](FNativeCall& C) { C.Result = SV::MakeInt(Rank(Self(C), ArgForm(C, 0))); });
	V.RegisterNative(Actor, TEXT("IsInFaction"), [this, Self, Rank](FNativeCall& C) { C.Result = SV::MakeBool(Rank(Self(C), ArgForm(C, 0)) >= 0); });
	// (Each change is noted: characters fight by their factions as they now are.)
	V.RegisterNative(Actor, TEXT("SetFactionRank"), [this, Self, Int](FNativeCall& C) { State->FactionRanks.FindOrAdd(Self(C)).Add(ArgForm(C, 0), Int(C, 1, 0)); NoteFactionChange(); });
	V.RegisterNative(Actor, TEXT("AddToFaction"), [this, Self, Rank](FNativeCall& C)
	{
		if (Rank(Self(C), ArgForm(C, 0)) < 0) State->FactionRanks.FindOrAdd(Self(C)).Add(ArgForm(C, 0), 0);
		NoteFactionChange();
	});
	V.RegisterNative(Actor, TEXT("RemoveFromFaction"), [this, Self](FNativeCall& C) { State->FactionRanks.FindOrAdd(Self(C)).Add(ArgForm(C, 0), -2); NoteFactionChange(); });
	// ShowBarterMenu: trading with this actor from its vendor faction's chest (the game's vendors' dialogue calls it).
	V.RegisterNative(Actor, TEXT("ShowBarterMenu"), [this, Self](FNativeCall& C)
	{
		const FFormKey Vendor = Self(C);
		const FFormKey Faction = GetVendorFaction(Vendor);
		if (!Faction.IsNull() && OpenBarter && OpenBarter(Vendor, Faction))
		{
			OnMenuOpenClose(TEXT("BarterMenu"), true);
			return;
		}
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s has no vendor faction to trade from; the barter menu opens and closes"), *Vendor.ToString());
		PendingMenuEvents.Add({ TEXT("BarterMenu"), true });
		PendingMenuEvents.Add({ TEXT("BarterMenu"), false });
	});
	V.RegisterNative(Actor, TEXT("RemoveFromAllFactions"), [this, Self](FNativeCall& C) { State->FactionRanks.Add(Self(C)); NoteFactionChange(); });

	// ---------------------------------------------------------------- perks and spells
	// Perks: the player's are its character's (the game module's); others' are kept here, from their base's PRKR.
	auto ChangePerk = [this](const FFormKey& Who, const FFormKey& Perk, bool bAdd)
	{
		if (Perk.IsNull()) return;
		if (IsPlayerReference(Who) && ChangePlayerPerk) { ChangePlayerPerk(Who, Perk, bAdd); return; }
		GetPerks(Who); // (fills it from the base first)
		if (bAdd) State->Perks.FindOrAdd(Who).Add(Perk); else State->Perks.FindOrAdd(Who).Remove(Perk);
	};
	V.RegisterNative(Actor, TEXT("AddPerk"), [this, Self, ChangePerk](FNativeCall& C) { ChangePerk(Self(C), ArgForm(C, 0), true); });
	V.RegisterNative(Actor, TEXT("RemovePerk"), [this, Self, ChangePerk](FNativeCall& C) { ChangePerk(Self(C), ArgForm(C, 0), false); });
	V.RegisterNative(Actor, TEXT("HasPerk"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(HasPerk(Self(C), ArgForm(C, 0))); });
	V.RegisterNative(Actor, TEXT("AddSpell"), [this, Self](FNativeCall& C) { State->Spells.FindOrAdd(Self(C)).Add(ArgForm(C, 0)); C.Result = SV::MakeBool(true); });
	V.RegisterNative(Actor, TEXT("RemoveSpell"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->Spells.FindOrAdd(Self(C)).Remove(ArgForm(C, 0)) > 0); });
	V.RegisterNative(Actor, TEXT("HasSpell"), [this, Self](FNativeCall& C) { const TSet<FFormKey>* S = State->Spells.Find(Self(C)); C.Result = SV::MakeBool(S && S->Contains(ArgForm(C, 0))); });

	// ---------------------------------------------------------------- life, protection, teammates, packages
	V.RegisterNative(Actor, TEXT("IsDead"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->Dead.Contains(Self(C))); });
	for (const TCHAR* Name : { TEXT("Kill"), TEXT("KillEssential"), TEXT("KillSilent") })
	{
		V.RegisterNative(Actor, Name, [this, Self](FNativeCall& C)
		{
			const FFormKey Me = Self(C);
			if (State->Dead.Contains(Me)) return;
			const FFormKey Killer = C.Args.Num() && C.Args[0].Object ? ArgForm(C, 0) : FFormKey();
			// The game kills the character (which reports back through SetActorDead); with none loaded, just the state.
			if (OnKillActor) OnKillActor(Me, Killer);
			// (The player is never marked dead in the script state: a dead player gets up again.)
			if (!IsPlayerReference(Me) && !State->Dead.Contains(Me)) SetActorDead(Me, true, Killer);
		});
	}
	V.RegisterNative(Actor, TEXT("Resurrect"), [this, Self](FNativeCall& C) { State->Dead.Remove(Self(C)); });
	// Essential: scripts' setting, else the actor base's ACBS flag 0x2.
	auto IsEssential = [this, BaseOf](const FFormKey& Reference)
	{
		if (IsScriptEssential(Reference, BaseOf(Reference))) return true;
		FRecordData R;
		uint32 Flags = 0;
		return ReadRecord(BaseOf(Reference), R) && R.Read(Tag("ACBS"), 0, Flags) && (Flags & 0x2);
	};
	V.RegisterNative(Actor, TEXT("IsEssential"), [this, Self, IsEssential](FNativeCall& C) { C.Result = SV::MakeBool(IsEssential(Self(C))); });
	V.RegisterNative(TEXT("ActorBase"), TEXT("IsEssential"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		uint32 Flags = 0;
		C.Result = SV::MakeBool(State->Essential.Contains(Self(C)) || (ReadRecord(Self(C), R) && R.Read(Tag("ACBS"), 0, Flags) && (Flags & 0x2)));
	});
	V.RegisterNative(TEXT("ActorBase"), TEXT("SetEssential"), [this, Self, Bool](FNativeCall& C)
	{
		if (Bool(C, 0, true)) State->Essential.Add(Self(C)); else State->Essential.Remove(Self(C));
	});
	V.RegisterNative(TEXT("ActorBase"), TEXT("GetSex"), [this, Self](FNativeCall& C) { C.Result = SV::MakeInt(SexOf(Self(C))); });
	V.RegisterNative(TEXT("ActorBase"), TEXT("IsUnique"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		uint32 Flags = 0;
		C.Result = SV::MakeBool(ReadRecord(Self(C), R) && R.Read(Tag("ACBS"), 0, Flags) && (Flags & 0x20));
	});
	V.RegisterNative(Actor, TEXT("IsPlayerTeammate"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->Teammates.Contains(Self(C))); });
	V.RegisterNative(Actor, TEXT("SetPlayerTeammate"), [this, Self, Bool](FNativeCall& C)
	{
		if (Bool(C, 0, true)) State->Teammates.Add(Self(C)); else State->Teammates.Remove(Self(C));
	});
	V.RegisterNative(Actor, TEXT("EvaluatePackage"), [this, Self](FNativeCall& C) { if (EvaluatePackage) EvaluatePackage(Self(C)); });
	V.RegisterNative(Actor, TEXT("GetSitState"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Actor, TEXT("GetLevel"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		int16 Level = 1;
		// ACBS: flags (4), XP offset (2), level (2). (A placed reference reads its base's.) The player's is its character's.
		const FFormKey Me = Self(C);
		if (IsPlayerReference(Me) && GetPlayerLevel) { C.Result = SV::MakeInt(GetPlayerLevel(Me)); return; }
		if (const int32 Loaded = GetActorLevel ? GetActorLevel(Me) : 0; Loaded > 0) { C.Result = SV::MakeInt(Loaded); return; }
		FFormKey Base = State->Created.Contains(Me) ? State->Created[Me] : ReferenceBase(Me);
		if (Base.IsNull()) Base = Me;
		if (ReadRecord(Base, R)) R.Read(Tag("ACBS"), 6, Level);
		C.Result = SV::MakeInt(FMath::Max<int32>(1, Level));
	});

	// ---------------------------------------------------------------- destruction, deletion, locks, map markers
	V.RegisterNative(Ref, TEXT("IsDestroyed"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->Destroyed.Contains(Self(C))); });
	V.RegisterNative(Ref, TEXT("SetDestroyed"), [this, Self, Bool](FNativeCall& C)
	{
		if (Bool(C, 0, true)) State->Destroyed.Add(Self(C)); else State->Destroyed.Remove(Self(C));
	});
	V.RegisterNative(Ref, TEXT("Delete"), [this, Self, BaseOf, Change](FNativeCall& C)
	{
		// Out of whatever holds it, too.
		if (const FFormKey* In = State->InContainer.Find(Self(C)))
		{
			Change(*In, BaseOf(Self(C)), -1);
			State->InContainer.Remove(Self(C));
		}
		State->Deleted.Add(Self(C));
		SetEnabled(Self(C), false);
	});
	V.RegisterNative(Ref, TEXT("IsDeleted"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->Deleted.Contains(Self(C))); });
	// Locks: XLOC (level byte first) until scripts change them.
	V.RegisterNative(Ref, TEXT("GetLockLevel"), [this, Self](FNativeCall& C) { C.Result = SV::MakeInt(GetLock(Self(C)).Level); });
	V.RegisterNative(Ref, TEXT("SetLockLevel"), [this, Self, Int](FNativeCall& C) { State->LockLevels.Add(Self(C), Int(C, 0, 0)); });
	V.RegisterNative(Ref, TEXT("IsLocked"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(GetLock(Self(C)).bLocked); });
	V.RegisterNative(Ref, TEXT("Lock"), [this, Self, Bool](FNativeCall& C) { SetLocked(Self(C), Bool(C, 0, true)); });
	V.RegisterNative(Ref, TEXT("Unlock"), [this, Self](FNativeCall& C) { SetLocked(Self(C), false); });
	V.RegisterNative(Ref, TEXT("AddToMap"), [this, Self](FNativeCall& C)
	{
		// Shown; allowing fast travel there makes it as good as found.
		const FFormKey Marker = Self(C);
		State->MapMarkers.Add(Marker);
		if (C.Args.Num() && C.Args[0].AsBool()) State->DiscoveredMarkers.Add(Marker);
	});
	V.RegisterNative(Ref, TEXT("IsMapMarkerVisible"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->MapMarkers.Contains(Self(C))); });

	// ---------------------------------------------------------------- linked references set by scripts, then the record's
	V.RegisterNative(Ref, TEXT("SetLinkedRef"), [this, Self](FNativeCall& C) { State->Links.Add({ Self(C), ArgForm(C, 1) }, ArgForm(C, 0)); });
	auto LinkedRef = [this](const FFormKey& Me, const FFormKey& Keyword) -> FFormKey
	{
		if (const FFormKey* Set = State->Links.Find({ Me, Keyword })) return *Set;
		FRecordData R;
		if (!ReadRecord(Me, R))
		{
			// Something built (no record): linked by keyword to a terminal on its power grid, as the game links them.
			UCEWorkshopSubsystem* W = Keyword.IsNull() || !GetWorld() ? nullptr : GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
			return W ? W->TerminalLinkedFrom(Me, Keyword) : FFormKey();
		}
		const uint32 LinkTag = R.Count(Tag("XLKR")) > 0 ? Tag("XLKR") : Tag("LNKR");
		for (int32 i = 0; i < R.Count(LinkTag); ++i)
		{
			uint32 K = 0, Target = 0;
			if (!R.Read(LinkTag, 0, K, i) || !R.Read(LinkTag, 4, Target, i)) continue;
			if ((K ? R.ResolveFormId(K) : FFormKey()) == Keyword && Target) return R.ResolveFormId(Target);
		}
		return FFormKey();
	};
	V.RegisterNative(Ref, TEXT("GetLinkedRef"), [this, Self, LinkedRef](FNativeCall& C) { C.Result = FormValue(LinkedRef(Self(C), ArgForm(C, 0)), TEXT("ObjectReference")); });
	// Chains follow the same keyword (bounded: data can loop).
	auto Chain = [LinkedRef](const FFormKey& From, const FFormKey& Keyword, int32 Max)
	{
		TArray<FFormKey> Out;
		for (FFormKey At = LinkedRef(From, Keyword); !At.IsNull() && Out.Num() < Max && !Out.Contains(At) && At != From; At = LinkedRef(At, Keyword)) Out.Add(At);
		return Out;
	};
	V.RegisterNative(Ref, TEXT("GetNthLinkedRef"), [this, Self, Chain, Int](FNativeCall& C)
	{
		const int32 N = Int(C, 0, 1);
		const TArray<FFormKey> List = Chain(Self(C), ArgForm(C, 1), FMath::Clamp(N, 0, 1000));
		C.Result = N == 0 ? FormValue(Self(C), TEXT("ObjectReference")) : List.IsValidIndex(N - 1) ? FormValue(List[N - 1], TEXT("ObjectReference")) : SV();
	});
	V.RegisterNative(Ref, TEXT("countLinkedRefChain"), [this, Self, Chain, Int](FNativeCall& C) { C.Result = SV::MakeInt(Chain(Self(C), ArgForm(C, 0), FMath::Max(1, Int(C, 1, 100))).Num()); });
	V.RegisterNative(Ref, TEXT("GetLinkedRefChain"), [this, Self, Chain, Int](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Array = MakeShared<CEScript::FScriptArray>();
		Array->ElementType = TEXT("ObjectReference");
		for (const FFormKey& F : Chain(Self(C), ArgForm(C, 0), FMath::Max(1, Int(C, 1, 100)))) Array->Items.Add(FormValue(F, TEXT("ObjectReference")));
		C.Result = SV::MakeArray(Array);
	});
	V.RegisterNative(Ref, TEXT("GetLinkedRefChildren"), [this, Self](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> Array = MakeShared<CEScript::FScriptArray>();
		Array->ElementType = TEXT("ObjectReference");
		const FFormKey Me = Self(C), Keyword = ArgForm(C, 0);
		TArray<FFormKey> Found;
		for (const TPair<TPair<FFormKey, FFormKey>, FFormKey>& L : State->Links)
		{
			if (L.Value == Me && L.Key.Value == Keyword) Found.AddUnique(L.Key.Key);
		}
		// A built terminal: what's on its power grid with that keyword on its base links to it (the game's terminal
		// links: Contraptions' getLinkedRefArray from the terminal finds the builder to set the recipe of).
		if (UCEWorkshopSubsystem* W = Keyword.IsNull() || !GetWorld() ? nullptr : GetWorld()->GetSubsystem<UCEWorkshopSubsystem>())
		{
			for (const FFormKey& F : W->TerminalReaches(Me, Keyword)) Found.AddUnique(F);
		}
		for (const FFormKey& F : Found) Array->Items.Add(FormValue(F, TEXT("ObjectReference")));
		C.Result = SV::MakeArray(Array);
	});

	// ---------------------------------------------------------------- where it is: cell, location, display name
	auto CellOf = [this](const FFormKey& Reference) -> FFormKey
	{
		return CurrentCellOf(Reference);
	};
	V.RegisterNative(Ref, TEXT("GetParentCell"), [this, Self, CellOf](FNativeCall& C) { C.Result = FormValue(CellOf(Self(C)), TEXT("Cell")); });
	// A cell's location (XLCN), else its worldspace's.
	auto LocationOf = [this](const FFormKey& Reference) { return ReferenceLocation(Reference); };
	V.RegisterNative(Ref, TEXT("GetCurrentLocation"), [this, Self, LocationOf](FNativeCall& C) { C.Result = FormValue(LocationOf(Self(C)), TEXT("Location")); });
	V.RegisterNative(Ref, TEXT("IsInLocation"), [this, Self, LocationOf](FNativeCall& C)
	{
		// The location or one inside it (PNAM: parent location).
		const FFormKey Want = ArgForm(C, 0);
		FFormKey At = LocationOf(Self(C));
		for (int32 Depth = 0; !At.IsNull() && Depth < 16; ++Depth)
		{
			if (At == Want) { C.Result = SV::MakeBool(true); return; }
			FRecordData R;
			At = ReadRecord(At, R) ? R.GetFormKey(Tag("PNAM")) : FFormKey();
		}
		C.Result = SV::MakeBool(false);
	});
	V.RegisterNative(Ref, TEXT("GetDisplayName"), [this, Self, BaseOf](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FString* Given = State->FormNames.Find(Self(C));
		if (!Given) Given = State->FormNames.Find(BaseOf(Self(C)));
		C.Result = SV::MakeString(Given ? *Given : Data ? Data->GetDisplayName(BaseOf(Self(C))) : FString());
	});
	// ---------------------------------------------------------------- placement
	auto Where = [this](const FFormKey& Reference) { FPlacement P; LocateReference(Reference, P); return P; };
	auto Place = [this](const FFormKey& Reference, const FPlacement& To)
	{
		// Kept even when the character there is moved now: if it's built again (its cell reloads), it starts where the
		// script put it, not at its editor spot (the Vault-Tec rep sent to the vault gate, MQ101).
		State->Moved.Add(Reference, To);
		if (MoveCharacter && MoveCharacter(Reference, To)) return;
		MoveTriggerIfAny(Reference, To);
	};
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		static const TCHAR* Pos[3] = { TEXT("GetPositionX"), TEXT("GetPositionY"), TEXT("GetPositionZ") };
		static const TCHAR* Ang[3] = { TEXT("GetAngleX"), TEXT("GetAngleY"), TEXT("GetAngleZ") };
		V.RegisterNative(Ref, Pos[Axis], [Self, Where, Axis](FNativeCall& C) { C.Result = SV::MakeFloat(Where(Self(C)).Position[Axis]); });
		V.RegisterNative(Ref, Ang[Axis], [Self, Where, Axis](FNativeCall& C) { C.Result = SV::MakeFloat(FMath::RadiansToDegrees(Where(Self(C)).Rotation[Axis])); });
	}
	// A radio transmitter: how far the player is from it (game units).
	V.RegisterNative(Ref, TEXT("GetTransmitterDistance"), [this, Self, Where](FNativeCall& C)
	{
		C.Result = SV::MakeFloat(FVector3f::Dist(Where(Self(C)).Position, Where(ActingPlayer()).Position));
	});
	// (Favors, asking a companion to use something, aren't in the engine: nothing to allow or stop.)
	V.RegisterNative(Ref, TEXT("SetNoFavorAllowed"), [](FNativeCall&) {});
	// The Pip-Boy radio doesn't play stations yet: it's off.
	V.RegisterNative(Ref, TEXT("GetDistance"), [this, Self, Where](FNativeCall& C)
	{
		C.Result = SV::MakeFloat(FVector3f::Dist(Where(Self(C)).Position, Where(ArgForm(C, 0)).Position));
	});
	V.RegisterNative(Ref, TEXT("SetPosition"), [Self, Where, Place, Float](FNativeCall& C)
	{
		FPlacement P = Where(Self(C));
		P.Position = FVector3f(Float(C, 0, 0.f), Float(C, 1, 0.f), Float(C, 2, 0.f));
		Place(Self(C), P);
	});
	V.RegisterNative(Ref, TEXT("SetAngle"), [Self, Where, Place, Float](FNativeCall& C)
	{
		FPlacement P = Where(Self(C));
		P.Rotation = FVector3f(FMath::DegreesToRadians(Float(C, 0, 0.f)), FMath::DegreesToRadians(Float(C, 1, 0.f)), FMath::DegreesToRadians(Float(C, 2, 0.f)));
		Place(Self(C), P);
	});
	// MoveTo(target, offset x, y, z, match rotation): the target's placement plus the offset.
	auto MoveTo = [this, Self, Where, Place, Float, Bool, BaseOf, Change](FNativeCall& C)
	{
		const FFormKey Target = ArgForm(C, 0);
		if (Target.IsNull()) return;
		FPlacement P = Where(Target);
		const FPlacement Mine = Where(Self(C));
		P.Position += FVector3f(Float(C, 1, 0.f), Float(C, 2, 0.f), Float(C, 3, 0.f));
		if (!Bool(C, 4, true)) P.Rotation = Mine.Rotation;
		P.Scale = Mine.Scale;
		if (bInCharGen) CharGenTouched.Add(Self(C));
		if (const FFormKey* In = State->InContainer.Find(Self(C)))
		{
			// Out of the container it was in, into the world.
			Change(*In, BaseOf(Self(C)), -1);
			State->InContainer.Remove(Self(C));
		}
		if (MoveToReference && MoveToReference(Self(C), Target, P)) return;
		// Into another cell: the world spawns an actor there from now on. (Noted before placing it: in multiplayer the
		// cell says which area it goes to.)
		if (const TSharedPtr<const FCEGameData> Data = GameData())
		{
			// Where the target is now (a marker a script moved earlier is there, not in its record's cell).
			const FFormKey Cell = CurrentCellOf(Target);
			const FFormKey World = Cell.IsNull() ? FFormKey() : Data->GetDatabase().GetCellWorld(Cell);
			// (Interiors by cell: outside, where an actor is shown follows its position, so only the worldspace.)
			NotePlacedIn(Self(C), Target);
			if (!Cell.IsNull() && World.IsNull()) MovedCells.Add(Self(C), Cell);
			else MovedCells.Remove(Self(C));
			const FFormKey Home = Data->GetDatabase().GetReferenceCell(Self(C));
			if (!World.IsNull() && (Home.IsNull() || Data->GetDatabase().GetCellWorld(Home) != World)) MovedWorlds.Add(Self(C), World);
			else MovedWorlds.Remove(Self(C));
		}
		Place(Self(C), P);
		SetEnabled(Self(C), true);
	};
	V.RegisterNative(Ref, TEXT("MoveTo"), MoveTo);
	// Drop(silent): out of whoever holds it, onto the ground where they are.
	auto DropHeld = [this, Where, Place, BaseOf, Change](const FFormKey& Held) -> bool
	{
		const FFormKey* In = State->InContainer.Find(Held);
		if (!In) return false;
		const FFormKey Holder = *In;
		State->InContainer.Remove(Held);
		const FFormKey Base = BaseOf(Held);
		Change(Holder, Base, -1);
		FPlacement P = Where(Holder);
		P.Position.Z += 20.f;
		Place(Held, P);
		SetEnabled(Held, true);
		SendRefEvent(Held, TEXT("OnContainerChanged"), { SV(), FormValue(Holder, TEXT("ObjectReference")) });
		SendInventoryEvent(Holder, TEXT("OnItemRemoved"), Base, { FormValue(Base, TEXT("Form")), SV::MakeInt(1), FormValue(Held, TEXT("ObjectReference")), SV() });
		return true;
	};
	V.RegisterNative(Ref, TEXT("Drop"), [this, Self, DropHeld](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		C.Result = DropHeld(Me) ? FormValue(Me, TEXT("ObjectReference")) : SV();
	});
	// DropObject(item, count): its references of that item first, then new ones made of the rest.
	V.RegisterNative(Ref, TEXT("DropObject"), [this, Self, Int, Count, Change, HeldOf, DropHeld, IsLooseReference](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Item = ArgForm(C, 0);
		FFormKey Last;
		if (IsLooseReference(Item))
		{
			if (DropHeld(Item)) Last = Item;
			C.Result = FormValue(Last, TEXT("ObjectReference"));
			return;
		}
		int32 Left = FMath::Min(FMath::Max(1, Int(C, 1, 1)), Count(Me, Item));
		for (const FFormKey& Held : HeldOf(Me, Item))
		{
			if (Left <= 0) break;
			if (DropHeld(Held)) { Last = Held; --Left; }
		}
		if (Left > 0)
		{
			Change(Me, Item, -Left);
			// (A stack drops as a few.) Each new reference left its holder: its base's script hears it, as one held as a
			// reference would (ECO's Universal Workbench item turns into the bench on OnContainerChanged(None, player)).
			TArray<FFormKey> Made;
			for (int32 i = 0; i < FMath::Min(Left, 16); ++i) Made.Add(Last = CreateReference(Item, Me));
			for (const FFormKey& M : Made) if (!M.IsNull()) SendRefEvent(M, TEXT("OnContainerChanged"), { SV(), FormValue(Me, TEXT("ObjectReference")) });
			SendInventoryEvent(Me, TEXT("OnItemRemoved"), Item, { FormValue(Item, TEXT("Form")), SV::MakeInt(Left), FormValue(Last, TEXT("ObjectReference")), SV() });
		}
		C.Result = FormValue(Last, TEXT("ObjectReference"));
	});
	// DropFirstObject(abInitiallyDisabled): one of the first thing it holds, dropped.
	V.RegisterNative(Ref, TEXT("DropFirstObject"), [this, Self, Bool, Change](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		FFormKey First;
		TArray<FFormKey> Held;
		if (ListCharacterItems && ListCharacterItems(Me, Held)) { if (Held.Num()) First = Held[0]; }
		else for (const TPair<FFormKey, int32>& Item : ReferenceContents(Me)) if (Item.Value > 0) { First = Item.Key; break; }
		if (First.IsNull()) { C.Result = SV(); return; }
		Change(Me, First, -1);
		const FFormKey Made = CreateReference(First, Me);
		if (Bool(C, 0, false)) SetEnabled(Made, false);
		if (!Made.IsNull()) SendRefEvent(Made, TEXT("OnContainerChanged"), { SV(), FormValue(Me, TEXT("ObjectReference")) });
		SendInventoryEvent(Me, TEXT("OnItemRemoved"), First, { FormValue(First, TEXT("Form")), SV::MakeInt(1), FormValue(Made, TEXT("ObjectReference")), SV() });
		C.Result = FormValue(Made, TEXT("ObjectReference"));
	});
	// MoveToNode(target, node): to that node of the target's model (a hopper's firing node), else to the target.
	V.RegisterNative(Ref, TEXT("MoveToNode"), [this, Self, Where, Place](FNativeCall& C)
	{
		FPlacement At;
		if (!LocateNode(ArgForm(C, 0), C.Args.IsValidIndex(1) ? C.Args[1].AsString() : FString(), At)) At = Where(ArgForm(C, 0));
		Place(Self(C), At);
	});
	// Conveyor belts: what runs where (the workshop carries things lying on them).
	V.RegisterNative(Ref, TEXT("ApplyConveyorBelt"), [this, Self, Bool](FNativeCall& C)
	{
		FConveyorBelt& Belt = ConveyorBelts.FindOrAdd(Self(C));
		Belt.Node = C.Args.IsValidIndex(0) ? C.Args[0].AsString() : FString();
		for (int32 Axis = 0; Axis < 3; ++Axis) Belt.Velocity[Axis] = C.Args.IsValidIndex(1 + Axis) ? C.Args[1 + Axis].AsFloat() : 0.f;
		Belt.bOn = Bool(C, 4, false);
		Belt.bReverse = Bool(C, 5, false);
		UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: %s conveyor belt on node %s, speed %s"), *Self(C).ToString(), *Belt.Node, *Belt.Velocity.ToString());
	});
	V.RegisterNative(Ref, TEXT("ConveyorBeltOn"), [this, Self, Bool](FNativeCall& C) { if (FConveyorBelt* B = ConveyorBelts.Find(Self(C))) B->bOn = Bool(C, 0, true); });
	V.RegisterNative(Ref, TEXT("IsConveyorBeltOn"), [this, Self](FNativeCall& C) { const FConveyorBelt* B = ConveyorBelts.Find(Self(C)); C.Result = SV::MakeBool(B && B->bOn); });
	V.RegisterNative(Ref, TEXT("ReverseConveyorBelt"), [this, Self, Bool](FNativeCall& C) { if (FConveyorBelt* B = ConveyorBelts.Find(Self(C))) B->bReverse = Bool(C, 0, true); });
	V.RegisterNative(Ref, TEXT("SetConveyorBeltVelocity"), [this, Self](FNativeCall& C)
	{
		if (FConveyorBelt* B = ConveyorBelts.Find(Self(C))) for (int32 Axis = 0; Axis < 3; ++Axis) if (C.Args.IsValidIndex(Axis)) B->Velocity[Axis] = C.Args[Axis].AsFloat();
	});
	// ApplyHavokImpulse(x, y, z, magnitude): a thing that isn't a character is pushed (a machine firing out what it made).
	V.RegisterNative(Ref, TEXT("ApplyHavokImpulse"), [this, Self](FNativeCall& C)
	{
		FVector3f Direction;
		for (int32 Axis = 0; Axis < 3; ++Axis) Direction[Axis] = C.Args.IsValidIndex(Axis) ? C.Args[Axis].AsFloat() : 0.f;
		const float Magnitude = C.Args.IsValidIndex(3) ? C.Args[3].AsFloat() : 0.f;
		if (ApplyObjectImpulse) ApplyObjectImpulse(Self(C), Direction, Magnitude);
	});
	V.RegisterNative(Ref, TEXT("MoveToMyEditorLocation"), [this, Self](FNativeCall& C) { State->Moved.Remove(Self(C)); MovedCells.Remove(Self(C)); MovedWorlds.Remove(Self(C)); });
	// PlaceAtMe(form, count, persistent, initially disabled, delete when able): a new reference of that base where this
	// one is. It exists for scripts (values, inventory, aliases, events); the world draws it once cells take runtime
	// references.
	auto PlaceAt = [this, Self, Int, Bool](FNativeCall& C, int32 FormArg, int32 CountArg, int32 DisabledArg, int32 NodeArg = -1)
	{
		const FFormKey Base = ArgForm(C, FormArg);
		if (Base.IsNull()) { C.Result = SV(); return; }
		// (PlaceActorAtMe has no count: its second argument is the level modifier, 4 by default.)
		const int32 N = CountArg < 0 ? 1 : FMath::Max(1, Int(C, CountArg, 1));
		// An explosion goes off there (its reference is only for the script to hold).
		if (PlaceExplosion && FormType(Base) == CEData::MakeTag("EXPL"))
		{
			FPlacement At;
			if (LocateReference(Self(C), At)) PlaceExplosion(Base, At.Position, Self(C));
		}
		FFormKey Last;
		// As in the game, the caller goes on once the new objects' OnInit has run (scripts read what it sets).
		TArray<uint64> Inits;
		VM->CollectInits(&Inits);
		// A leveled item list places an item it gives (the legendary quest places one from its weapon lists, then fits
		// the legendary mod its weapon's keywords allow): rolled by the place's level, as its contents would be.
		const bool bLeveledItem = FormType(Base) == CEData::MakeTag("LVLI");
		// An item placed many times over is one stack of that many, as the game places it (a builder's ten rounds).
		const bool bStack = !bLeveledItem && N > 1 && IsInventoryItemBase(Base) && FormType(Base) != CEData::MakeTag("WEAP") && FormType(Base) != CEData::MakeTag("ARMO");
		for (int32 i = 0; i < (bStack ? 1 : N); ++i)
		{
			FFormKey Placed = Base;
			if (bLeveledItem)
			{
				const TSharedPtr<const FCEGameData> Data = GameData();
				const int32 Level = GetContentsLevel ? GetContentsLevel(Self(C), CurrentCellOf(Self(C))) : 0;
				const TArray<FCEInventoryItem> Rolled = Data ? CEWorld::RollInventoryEntry(*Data, Base, 1, FMath::Rand(), Level) : TArray<FCEInventoryItem>();
				if (Rolled.IsEmpty()) continue;
				Placed = Rolled[0].Item.ToKey();
				UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: leveled list %s placed as %s (level %d)"), *Base.ToString(), *Placed.ToString(), Level);
			}
			Last = CreateReference(Placed, Self(C));
			if (bStack && !Last.IsNull()) State->DroppedCounts.Add(Last, N);
			// At a node of its model (a machine's spawn point), not its middle.
			if (FPlacement AtNode; NodeArg >= 0 && !Last.IsNull() && C.Args.IsValidIndex(NodeArg) && LocateNode(Self(C), C.Args[NodeArg].AsString(), AtNode))
			{
				State->Moved.Add(Last, AtNode);
				MoveTriggerIfAny(Last, AtNode);
			}
			if (Bool(C, DisabledArg, false)) SetEnabled(Last, false);
		}
		C.Result = FormValue(Last, TEXT("ObjectReference"));
		VM->CollectInits(nullptr);
		{
			// Actors placed are worth knowing about (who made the settler, the ambush): at Log level.
			const uint32 Type = FormType(Base);
			const bool bActor = Type == CEData::MakeTag("NPC_") || Type == CEData::MakeTag("LVLN");
			if (bActor)
			{
				UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s places %d of actor %s (%s), %d OnInit"), *Self(C).ToString(), N, *Base.ToString(), *Last.ToString(), Inits.Num());
			}
			else
			{
				UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: %s places %d of %s (%s), %d OnInit"), *Self(C).ToString(), N, *Base.ToString(), *Last.ToString(), Inits.Num());
			}
		}
		if (Inits.IsEmpty() || !C.StackId) return;
		struct FWait { int32 Left = 0; bool bPending = false; SV Result; };
		const TSharedRef<FWait> Wait = MakeShared<FWait>();
		Wait->Left = Inits.Num();
		Wait->Result = C.Result;
		const uint64 Waiting = C.StackId;
		CEScript::FScriptVM* Machine = VM.Get();
		for (const uint64 Init : Inits)
		{
			Machine->WhenStackDone(Init, [Machine, Wait, Waiting]
			{
				if (--Wait->Left == 0 && Wait->bPending) Machine->Resume(Waiting, Wait->Result);
			});
		}
		Wait->bPending = Wait->Left > 0;
		C.bPending = Wait->bPending;
	};
	V.RegisterNative(Ref, TEXT("PlaceAtMe"), [PlaceAt](FNativeCall& C) { PlaceAt(C, 0, 1, 3); });
	V.RegisterNative(Ref, TEXT("PlaceActorAtMe"), [PlaceAt](FNativeCall& C) { PlaceAt(C, 0, -1, -1); });
	V.RegisterNative(Ref, TEXT("PlaceAtNode"), [PlaceAt](FNativeCall& C) { PlaceAt(C, 1, 2, 4, 0); });

	// ---------------------------------------------------------------- enable / disable without waiting, scale
	V.RegisterNative(Ref, TEXT("EnableNoWait"), [this, Self](FNativeCall& C) { SetEnabled(Self(C), true); });
	V.RegisterNative(Ref, TEXT("DisableNoWait"), [this, Self](FNativeCall& C) { SetEnabled(Self(C), false); });
	V.RegisterNative(Ref, TEXT("GetScale"), [Self, Where](FNativeCall& C) { C.Result = SV::MakeFloat(Where(Self(C)).Scale); });
	V.RegisterNative(Ref, TEXT("SetScale"), [this, Self, Float](FNativeCall& C) { SetReferenceScale(Self(C), Float(C, 0, 1.f)); });

	// ---------------------------------------------------------------- races (RNAM of the actor base)
	auto RaceOf = [this](const FFormKey& Base) { FRecordData R; return ReadRecord(Base, R) ? R.GetFormKey(Tag("RNAM")) : FFormKey(); };
	V.RegisterNative(TEXT("ActorBase"), TEXT("GetRace"), [this, Self, RaceOf](FNativeCall& C) { C.Result = FormValue(RaceOf(Self(C)), TEXT("Race")); });
	// (SetRace's, else its base's.)
	V.RegisterNative(Actor, TEXT("GetRace"), [this, Self, BaseOf, RaceOf](FNativeCall& C)
	{
		const TMap<FFormKey, FFormKey>* Set = State->RefForms.Find(TEXT("Race"));
		const FFormKey* Race = Set ? Set->Find(Self(C)) : nullptr;
		C.Result = FormValue(Race ? *Race : RaceOf(BaseOf(Self(C))), TEXT("Race"));
	});
	V.RegisterNative(Actor, TEXT("SetEssential"), [this, Self, Bool](FNativeCall& C) { if (Bool(C, 0, true)) State->Essential.Add(Self(C)); else State->Essential.Remove(Self(C)); });
	V.RegisterNative(Actor, TEXT("SetProtected"), [this, Self, Bool](FNativeCall& C) { if (Bool(C, 0, true)) State->Protected.Add(Self(C)); else State->Protected.Remove(Self(C)); });
	V.RegisterNative(Actor, TEXT("WornHasKeyword"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(ActorWornHasKeyword && ActorWornHasKeyword(Self(C), ArgForm(C, 0))); });

	// ---------------------------------------------------------------- inventory event filters (per script)
	auto FilterKey = [](const FNativeCall& C)
	{
		const TSharedPtr<FScriptGameObject> Owner = C.Self ? C.Self->Owner.Pin() : nullptr;
		return TPair<uint64, FName>(Owner ? Owner->HostId : 0, C.Self && C.Self->Class ? C.Self->Class->Name : NAME_None);
	};
	V.RegisterNative(TEXT("ScriptObject"), TEXT("AddInventoryEventFilter"), [this, FilterKey](FNativeCall& C) { State->InventoryFilters.FindOrAdd(FilterKey(C)).AddUnique(ArgForm(C, 0)); });
	V.RegisterNative(TEXT("ScriptObject"), TEXT("RemoveInventoryEventFilter"), [this, FilterKey](FNativeCall& C)
	{
		if (TArray<FFormKey>* F = State->InventoryFilters.Find(FilterKey(C))) F->Remove(ArgForm(C, 0));
	});
	V.RegisterNative(TEXT("ScriptObject"), TEXT("RemoveAllInventoryEventFilters"), [this, FilterKey](FNativeCall& C) { State->InventoryFilters.Remove(FilterKey(C)); });

	// ---------------------------------------------------------------- sounds: instance ids (sounds play once the audio side takes them)
	V.RegisterNative(TEXT("Sound"), TEXT("Play"), [this](FNativeCall& C) { C.Result = SV::MakeInt(State->NextSoundId++); });
	V.RegisterNative(TEXT("Sound"), TEXT("PlayAndWait"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(TEXT("Sound"), TEXT("StopInstance"), [](FNativeCall&) {});
}

void UCEScriptSubsystem::SetReferenceScale(const FFormKey& Reference, float Scale)
{
	if (!State || Reference.IsNull()) return;
	FPlacement P;
	LocateReference(Reference, P);
	P.Scale = Scale;
	State->Moved.Add(Reference, P);
	MoveTriggerIfAny(Reference, P);
}

void UCEScriptSubsystem::StartTranslation(const FFormKey& Reference, const FPlacement& To, float Speed, float RotationSpeed)
{
	if (!State || Reference.IsNull()) return;
	if (MoveCharacter && MoveCharacter(Reference, To))
	{
		Glides.Remove(Reference);
		SendRefEvent(Reference, TEXT("OnTranslationComplete"));
		return;
	}
	FPlacement From;
	LocateReference(Reference, From); // (part way, if it's gliding already)
	const float Seconds = CEWorld::GlideSeconds(From, To, Speed, RotationSpeed);
	State->Moved.Add(Reference, To);
	MoveTriggerIfAny(Reference, To);
	if (Seconds < 0.02f)
	{
		Glides.Remove(Reference);
		SendRefEvent(Reference, TEXT("OnTranslationComplete"));
		return;
	}
	FGlide& G = Glides.Add(Reference);
	G.From = From;
	G.To = To;
	G.Start = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	G.Seconds = Seconds;
	UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: %s glides %.0f units over %.2f s"), *Reference.ToString(), FVector3f::Dist(From.Position, To.Position), Seconds);
}

void UCEScriptSubsystem::StopTranslation(const FFormKey& Reference)
{
	if (!State || !Glides.Contains(Reference)) return;
	FPlacement Now;
	LocateReference(Reference, Now);
	Glides.Remove(Reference);
	State->Moved.Add(Reference, Now);
	MoveTriggerIfAny(Reference, Now);
}

void UCEScriptSubsystem::TickGlides()
{
	if (Glides.IsEmpty() || !GetWorld()) return;
	const double Now = GetWorld()->GetTimeSeconds();
	TArray<FFormKey> Done, Almost;
	for (TPair<FFormKey, FGlide>& G : Glides)
	{
		const double Left = G.Value.Start + G.Value.Seconds - Now;
		if (Left <= 0.0) Done.Add(G.Key);
		else if (!G.Value.bAlmostSent && Left <= FMath::Min(0.5, G.Value.Seconds * 0.1))
		{
			G.Value.bAlmostSent = true;
			Almost.Add(G.Key);
		}
	}
	for (const FFormKey& R : Almost) SendRefEvent(R, TEXT("OnTranslationAlmostComplete"));
	for (const FFormKey& R : Done)
	{
		const FGlide* G = Glides.Find(R);
		if (!G) continue;
		const bool bAlmost = G->bAlmostSent;
		Glides.Remove(R);
		if (!bAlmost) SendRefEvent(R, TEXT("OnTranslationAlmostComplete"));
		SendRefEvent(R, TEXT("OnTranslationComplete"));
	}
}

FFormKey UCEScriptSubsystem::TestPlaceWithLook(const FFormKey& Base, const FFormKey& At, const FFormKey& Swap, const FFormKey& Shader)
{
	const FFormKey Reference = State ? CreateReference(Base, At) : FFormKey();
	if (Reference.IsNull()) return Reference;
	if (!Swap.IsNull()) State->RefForms.FindOrAdd(TEXT("MaterialSwap")).Add(Reference, Swap);
	if (!Shader.IsNull()) EffectShaders.FindOrAdd(Reference).Add(Shader, -1.0);
	return Reference;
}

void UCEScriptSubsystem::GetScriptObjectLooks(TMap<FFormKey, FScriptObjectLook>& Out) const
{
	if (!State) return;
	auto IsObject = [this](const FFormKey& R)
	{
		if (R.IsNull() || IsPlayerReference(R)) return false;
		if (const bool* Actor = ActorReferenceCache.Find(R)) return !*Actor;
		// Runtime references have no record: by what was placed (script-placed objects, drawn by the workshop's path).
		bool bActor;
		if (const FFormKey* Base = State->Created.Find(R))
		{
			const uint32 Type = FormType(*Base);
			bActor = Type == 0 || Type == CEData::MakeTag("NPC_") || Type == CEData::MakeTag("LVLN");
		}
		else bActor = FormType(R) != CEData::MakeTag("REFR");
		ActorReferenceCache.Add(R, bActor);
		return !bActor;
	};
	for (const TPair<FFormKey, FPlacement>& M : State->Moved)
	{
		if (!IsObject(M.Key)) continue;
		FScriptObjectLook& L = Out.FindOrAdd(M.Key);
		L.bPlaced = true;
		L.Placement = M.Value;
		if (const FGlide* G = Glides.Find(M.Key))
		{
			L.bGliding = true;
			L.From = G->From;
			L.GlideStart = G->Start;
			L.GlideSeconds = G->Seconds;
		}
	}
	if (const TMap<FFormKey, FFormKey>* Swaps = State->RefForms.Find(TEXT("MaterialSwap")))
	{
		for (const TPair<FFormKey, FFormKey>& S : *Swaps) if (!S.Value.IsNull() && IsObject(S.Key)) Out.FindOrAdd(S.Key).MaterialSwap = S.Value;
	}
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	for (const TPair<FFormKey, TMap<FFormKey, double>>& E : EffectShaders)
	{
		FFormKey Playing;
		for (const TPair<FFormKey, double>& S : E.Value) if (S.Value < 0.0 || S.Value > Now) Playing = S.Key;
		if (!Playing.IsNull() && IsObject(E.Key)) Out.FindOrAdd(E.Key).Shader = Playing;
	}
}

void UCEScriptSubsystem::SetMovedPlacement(const FFormKey& Reference, const FPlacement& Placement)
{
	if (State) State->Moved.Add(Reference, Placement);
}

bool UCEScriptSubsystem::LocateNode(const FFormKey& Reference, const FString& Node, FPlacement& Out) const
{
	if (!LocateReference(Reference, Out)) return false;
	if (Node.IsEmpty()) return true;
	const FFormKey Base = ReferenceBase(Reference);
	UCEWorkshopSubsystem* Workshop = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
	FTransform Local;
	if (Base.IsNull() || !Workshop || !Workshop->NodeOf(Base, Node, Local)) return false;
	// (Position only: the thing's own turn stays, as the node's rarely differs from it.)
	const FTransform At = Local * CEWorld::ToUnrealTransform(Out);
	Out.Position = CEWorld::ToGamePosition(At.GetLocation());
	return true;
}

bool UCEScriptSubsystem::GetMovedPlacement(const FFormKey& Reference, FPlacement& Out) const
{
	const FPlacement* P = State ? State->Moved.Find(Reference) : nullptr;
	if (P) Out = *P;
	return P != nullptr;
}

TMap<FFormKey, int32>& UCEScriptSubsystem::ReferenceContents(const FFormKey& Reference)
{
	if (TMap<FFormKey, int32>* Found = State->Inventories.Find(Reference)) return *Found;
	TMap<FFormKey, int32>& Items = State->Inventories.Add(Reference);
	const FFormKey* Created = State->Created.Find(Reference);
	FRecordData R;
	const FFormKey Base = Created ? *Created : ReadRecord(Reference, R) ? R.GetFormKey(CEData::MakeTag("NAME")) : FFormKey();
	if (const TSharedPtr<const FCEGameData> Data = GameData(); Data && !Base.IsNull())
	{
		// Leveled contents by the place's level (its encounter zone's), as the game rolls them.
		const int32 Level = GetContentsLevel ? GetContentsLevel(Reference, CurrentCellOf(Reference)) : 0;
		for (const FCEInventoryItem& Item : CEWorld::RollInventory(*Data, Base, GetTypeHash(Reference), Level)) Items.FindOrAdd(Item.Item.ToKey()) += Item.Count;
		UE_LOG(LogCEWorld, Verbose, TEXT("Contents of %s (%s) rolled at level %d: %d kinds"), *Reference.ToString(), *Base.ToString(), Level, Items.Num());
	}
	return Items;
}

TArray<FCEInventoryItem> UCEScriptSubsystem::GetReferenceItems(const FFormKey& Reference)
{
	TArray<FCEInventoryItem> Out;
	if (!State || Reference.IsNull()) return Out;
	for (const TPair<FFormKey, int32>& Item : ReferenceContents(Reference)) if (Item.Value > 0) CEWorld::AddToInventory(Out, Item.Key, Item.Value);
	return Out;
}

int32 UCEScriptSubsystem::ChangeReferenceItem(const FFormKey& Reference, const FFormKey& Item, int32 Count)
{
	if (!State || Reference.IsNull() || Item.IsNull() || Count == 0) return 0;
	TMap<FFormKey, int32>& Items = ReferenceContents(Reference);
	int32& Have = Items.FindOrAdd(Item);
	const int32 Before = Have;
	Have = FMath::Max(0, Have + Count);
	const int32 Changed = Have - Before;
	if (Have == 0) Items.Remove(Item);
	if (Changed) ++ReferenceItemRevisions.FindOrAdd(Reference);
	return FMath::Abs(Changed);
}

uint32 UCEScriptSubsystem::GetReferenceItemsRevision(const FFormKey& Reference) const
{
	const uint32* Revision = ReferenceItemRevisions.Find(Reference);
	return Revision ? *Revision : 0;
}

void UCEScriptSubsystem::NotifyItemMoved(const FFormKey& Container, const FFormKey& Item, int32 Count, bool bRemoved, const FFormKey& Other)
{
	using SV = CEScript::FScriptValue;
	if (!State || Container.IsNull() || Count <= 0) return;
	NotifyPclEvent(EPclEvent::ContainerChange, bRemoved ? Container : Other, bRemoved ? Other : Container, Item, Count);
	// A modded item (a legendary) taken from someone keeps its mods with whoever has it now.
	if (bRemoved && !Other.IsNull())
	{
		if (TMap<FFormKey, TArray<FFormKey>>* From = State->ItemMods.Find(Container); From && From->Contains(Item))
		{
			TArray<FFormKey>& To = State->ItemMods.FindOrAdd(Other).FindOrAdd(Item);
			if (To.IsEmpty()) To = (*From)[Item];
			From->Remove(Item);
			++ItemModsRevision;
		}
	}
	SendInventoryEvent(Container, bRemoved ? FName(TEXT("OnItemRemoved")) : FName(TEXT("OnItemAdded")), Item,
		{ FormValue(Item, TEXT("Form")), SV::MakeInt(Count), SV(), FormValue(Other, TEXT("ObjectReference")) });
}

TArray<FFormKey> UCEScriptSubsystem::GetItemMods(const FFormKey& Holder, const FFormKey& Item) const
{
	const TMap<FFormKey, TArray<FFormKey>>* Held = State ? State->ItemMods.Find(Holder) : nullptr;
	const TArray<FFormKey>* Mods = Held ? Held->Find(Item) : nullptr;
	return Mods ? *Mods : TArray<FFormKey>();
}

const TMap<FFormKey, TArray<FFormKey>>* UCEScriptSubsystem::GetHeldItemMods(const FFormKey& Holder) const
{
	return State ? State->ItemMods.Find(Holder) : nullptr;
}

void UCEScriptSubsystem::AttachHeldItemMod(const FFormKey& Holder, const FFormKey& Item, const FFormKey& Mod)
{
	if (!State || Holder.IsNull() || Item.IsNull() || Mod.IsNull()) return;
	State->ItemMods.FindOrAdd(Holder).FindOrAdd(Item).AddUnique(Mod);
	++ItemModsRevision;
}

void UCEScriptSubsystem::BlockActivation(const FFormKey& Reference, bool bBlock, bool bHideText)
{
	if (bBlock) Blocked.Add(Reference); else Blocked.Remove(Reference);
	if (bBlock && bHideText) BlockedHidden.Add(Reference); else BlockedHidden.Remove(Reference);
}

UCEScriptSubsystem::FLock UCEScriptSubsystem::GetLock(const FFormKey& Reference) const
{
	FLock Lock;
	if (Reference.IsNull()) return Lock;
	FRecordData R;
	const bool bRecord = ReadRecord(Reference, R) && R.Count(CEData::MakeTag("XLOC")) > 0;
	if (bRecord)
	{
		uint8 Level = 0;
		uint32 Key = 0;
		R.Read(CEData::MakeTag("XLOC"), 0, Level);
		// A lock without a level is a novice one (as the editor saves it).
		Lock.Level = Level ? Level : 1;
		if (R.Read(CEData::MakeTag("XLOC"), 4, Key) && Key) Lock.Key = R.ResolveFormId(Key);
		Lock.bLocked = true;
	}
	if (State)
	{
		if (const int32* Level = State->LockLevels.Find(Reference)) Lock.Level = *Level;
		if (const bool* Locked = State->Locked.Find(Reference)) Lock.bLocked = *Locked;
	}
	if (Lock.bLocked && Lock.Level <= 0) Lock.Level = 1;
	return Lock;
}

void UCEScriptSubsystem::SetLocked(const FFormKey& Reference, bool bLocked)
{
	if (!State || Reference.IsNull()) return;
	const bool bWas = GetLock(Reference).bLocked;
	State->Locked.Add(Reference, bLocked);
	if (bWas == bLocked) return;
	OnLockChanged.Broadcast(Reference, bLocked);
	SendRefEvent(Reference, TEXT("OnLockStateChanged"));
}

bool UCEScriptSubsystem::HasPerk(const FFormKey& Actor, const FFormKey& Perk) const
{
	return !Perk.IsNull() && GetPerks(Actor).Contains(Perk);
}

void UCEScriptSubsystem::SetLockLevel(const FFormKey& Reference, int32 Level)
{
	if (State && !Reference.IsNull()) State->LockLevels.Add(Reference, Level);
}

FString UCEScriptSubsystem::GetLockLevelName(int32 Level) const
{
	struct FName_ { const TCHAR* Setting; const TCHAR* Fallback; };
	const FName_ Name = Level <= 25 ? FName_{ TEXT("sLockLevelNameEasy"), TEXT("Novice") }
		: Level <= 50 ? FName_{ TEXT("sLockLevelNameAverage"), TEXT("Advanced") }
		: Level <= 75 ? FName_{ TEXT("sLockLevelNameHard"), TEXT("Expert") }
		: Level <= 100 ? FName_{ TEXT("sLockLevelNameVeryHard"), TEXT("Master") }
		: Level == 251 ? FName_{ TEXT("sLockLevelNameBarred"), TEXT("Barred") }
		: Level == 252 ? FName_{ TEXT("sLockLevelNameChained"), TEXT("Chained") }
		: Level == 253 ? FName_{ TEXT("sLockLevelNameTerminal"), TEXT("Terminal") }
		: Level == 254 ? FName_{ TEXT("sLockLevelNameinaccessible"), TEXT("Inaccessible") }
		: FName_{ TEXT("sLockLevelNameImpossible"), TEXT("Requires Key") };
	const FString Text = GetGameSettingString(Name.Setting);
	return Text.IsEmpty() ? FString(Name.Fallback) : Text;
}

bool UCEScriptSubsystem::IsMapMarkerShown(const FFormKey& Marker) const { return State && State->MapMarkers.Contains(Marker); }
bool UCEScriptSubsystem::IsMapMarkerDiscovered(const FFormKey& Marker) const { return State && State->DiscoveredMarkers.Contains(Marker); }
bool UCEScriptSubsystem::RevealMapMarker(const FFormKey& Marker, bool bDiscovered)
{
	if (!State || Marker.IsNull()) return false;
	bool bAlready = false;
	State->MapMarkers.Add(Marker, &bAlready);
	bool bFound = true;
	if (bDiscovered) State->DiscoveredMarkers.Add(Marker, &bFound);
	return !bAlready || (bDiscovered && !bFound);
}

bool UCEScriptSubsystem::BreakLight(const FFormKey& Reference)
{
	if (Reference.IsNull()) return false;
	bool bWas = false;
	BrokenLights.Add(Reference, &bWas);
	if (bWas) return false;
	UE_LOG(LogCEWorld, Log, TEXT("Light %s broken"), *Reference.ToString());
	OnLightBroken.Broadcast(Reference);
	return true;
}

TSharedPtr<FCEBarterDeal> UCEScriptSubsystem::BarterDealFor(const FFormKey& Vendor) const
{
	return BarterDeal && !Vendor.IsNull() && !BarterDeal->SellerBase.IsNull() && ReferenceBase(Vendor) == BarterDeal->SellerBase ? BarterDeal : nullptr;
}

FFormKey UCEScriptSubsystem::GetVendorFaction(const FFormKey& Actor)
{
	if (Actor.IsNull()) return FFormKey();
	if (const TSharedPtr<FCEBarterDeal> Deal = BarterDealFor(Actor)) return Deal->Faction;
	TArray<FFormKey> Factions;
	const TMap<FFormKey, int32>* Changed = State->FactionRanks.Find(Actor);
	if (Changed)
	{
		for (const TPair<FFormKey, int32>& F : *Changed) if (F.Value >= 0) Factions.AddUnique(F.Key);
	}
	// Its base's factions (SNAM), unless a script took it out of one.
	FFormKey Base;
	if (const FFormKey* Created = State->Created.Find(Actor)) Base = *Created;
	else
	{
		FRecordData R;
		if (ReadRecord(Actor, R)) Base = R.GetFormKey(Tag("NAME"));
	}
	FRecordData BaseRecord;
	if (!Base.IsNull() && ReadRecord(Base, BaseRecord))
	{
		Pairs<int8>(BaseRecord, Tag("SNAM"), [&](const FFormKey& F, int8 Rank)
		{
			const int32* Now = Changed ? Changed->Find(F) : nullptr;
			if ((Now ? *Now : int32(Rank)) >= 0) Factions.AddUnique(F);
		});
	}
	for (const FFormKey& F : Factions)
	{
		FRecordData R;
		if (ReadRecord(F, R) && R.Type == Tag("FACT") && !R.GetFormKey(Tag("VENC")).IsNull()) return F;
	}
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s (base %s) is in %d factions, none a vendor's"), *Actor.ToString(), *Base.ToString(), Factions.Num());
	return FFormKey();
}

FFormKey UCEScriptSubsystem::HeldReferenceOf(const FFormKey& Holder, const FFormKey& Base) const
{
	if (!State || Holder.IsNull() || Base.IsNull()) return FFormKey();
	for (const TPair<FFormKey, FFormKey>& P : State->InContainer)
	{
		if (P.Value != Holder || State->Deleted.Contains(P.Key)) continue;
		const FFormKey* Made = State->Created.Find(P.Key);
		if ((Made ? *Made : ReferenceBase(P.Key)) == Base) return P.Key;
	}
	return FFormKey();
}

bool UCEScriptSubsystem::DropHeldReference(const FFormKey& Holder, const FFormKey& Base)
{
	// (As ObjectReference.Drop of it: out of the pack at once, at the holder's feet, its scripts told.)
	const FFormKey Held = HeldReferenceOf(Holder, Base);
	if (Held.IsNull()) return false;
	State->InContainer.Remove(Held);
	if (!ChangeCharacterInventory || !ChangeCharacterInventory(Holder, Base, -1)) ChangeReferenceItem(Holder, Base, -1);
	FPlacement At;
	if (LocateReference(Holder, At))
	{
		if (!FindGround || !FindGround(At.Position)) At.Position.Z += 20.f;
		SetReferencePlacement(Held, At);
	}
	SetEnabled(Held, true);
	SendRefEvent(Held, TEXT("OnContainerChanged"), { FScriptValue(), FormValue(Holder, TEXT("ObjectReference")) });
	SendInventoryEvent(Holder, TEXT("OnItemRemoved"), Base, { FormValue(Base, TEXT("Form")), FScriptValue::MakeInt(1), FormValue(Held, TEXT("ObjectReference")), FScriptValue() });
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s dropped %s (carried as itself)"), *Holder.ToString(), *Held.ToString());
	return true;
}

void UCEScriptSubsystem::EquipHeldReference(const FFormKey& Holder, const FFormKey& Base, bool bEquip)
{
	FFormKey Held = HeldReferenceOf(Holder, Base);
	FRecordData R;
	if (Held.IsNull() && bEquip && ReadRecord(Base, R) && R.Has(Tag("VMAD")) && (R.Type == Tag("ARMO") || R.Type == Tag("WEAP")))
	{
		Held = CreateReference(Base, FFormKey());
		State->InContainer.Add(Held, Holder);
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s's %s carried as itself (%s) for its scripts"), *Holder.ToString(), *Base.ToString(), *Held.ToString());
	}
	if (!Held.IsNull()) SendRefEvent(Held, bEquip ? FName(TEXT("OnEquipped")) : FName(TEXT("OnUnequipped")), { FormValue(Holder, TEXT("Actor")) });
	// The holder's scripts and aliases: OnItemEquipped / OnItemUnequipped(akBaseObject, akReference).
	if (!EnsureVM()) return;
	SendRefEvent(Holder, bEquip ? FName(TEXT("OnItemEquipped")) : FName(TEXT("OnItemUnequipped")),
		{ FormValue(Base, TEXT("Form")), Held.IsNull() ? FScriptValue() : FormValue(Held, TEXT("ObjectReference")) });
	// Garden of Eden's OnEquipUnequip(akSender) to the scripts registered for it (for this actor or anyone).
	SendGoEEvent(TEXT("EquipUnequip"), TEXT("OnEquipUnequip"), { FormValue(Holder, TEXT("Actor")) }, Holder);
	NotifyPclEvent(EPclEvent::Equip, Holder, Base, Held, bEquip ? 1 : 0);
}
