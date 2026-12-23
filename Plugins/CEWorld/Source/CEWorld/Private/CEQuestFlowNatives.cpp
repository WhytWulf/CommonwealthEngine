// SPDX-License-Identifier: MIT
// Natives quests, scenes and NPC scripts call that were missing (by how often the load order's scripts call them):
// ownership, trigger occupancy, linked actors, killers and dead counts, power, custom dialogue, AI switched off,
// look-at, locations' links, relationship ranks, item and record questions. Most answer from the records with what
// scripts changed on top (FCEScriptState::RefForms / RefFlags / RefTexts); a few ask the character (ActorCommand).
#include "CEScriptState.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/ItemRecords.h"
#include "CEScript/ScriptVM.h"
#include "Engine/World.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;

	TSharedPtr<CEScript::FScriptArray> MakeFormArray(FName Type)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		return A;
	}
}

FString UCEScriptSubsystem::GetActivateTextOverride(const FFormKey& Reference) const
{
	if (HostReferences.IsSet()) return HostReferences->ActivateText.FindRef(Reference); // (a client: the host's)
	const TMap<FFormKey, FString>* Texts = State ? State->RefTexts.Find(TEXT("ActivateText")) : nullptr;
	const FString* Text = Texts ? Texts->Find(Reference) : nullptr;
	return Text ? *Text : FString();
}

void UCEScriptSubsystem::SetActivateTextOverride(const FFormKey& Reference, const FString& Text)
{
	if (!State) return;
	TMap<FFormKey, FString>& Texts = State->RefTexts.FindOrAdd(TEXT("ActivateText"));
	if (Text.IsEmpty()) Texts.Remove(Reference);
	else Texts.Add(Reference, Text);
}

void UCEScriptSubsystem::NoteTriggerOccupant(const FFormKey& Trigger, const FFormKey& Actor, bool bInside)
{
	if (bInside) TriggerOccupants.FindOrAdd(Trigger).Add(Actor);
	else if (TSet<FFormKey>* In = TriggerOccupants.Find(Trigger)) In->Remove(Actor);
}

float UCEScriptSubsystem::GetActorAlpha(const FFormKey& Reference) const
{
	const TMap<FFormKey, FString>* Alphas = State ? State->RefTexts.Find(TEXT("Alpha")) : nullptr;
	const FString* A = Alphas ? Alphas->Find(Reference) : nullptr;
	return A ? FCString::Atof(**A) : 1.f;
}

void UCEScriptSubsystem::SetActorAlpha(const FFormKey& Reference, float Alpha)
{
	if (!State || Reference.IsNull()) return;
	Alpha = FMath::Clamp(Alpha, 0.f, 1.f);
	TMap<FFormKey, FString>& Alphas = State->RefTexts.FindOrAdd(TEXT("Alpha"));
	if (Alpha >= 1.f) Alphas.Remove(Reference); else Alphas.Add(Reference, FString::SanitizeFloat(Alpha));
}

bool UCEScriptSubsystem::IsActorInvisible(const FFormKey& Reference) const
{
	return ActiveEffects.ContainsByPredicate([&](const FActiveEffect& E) { return E.Target == Reference && E.Archetype == FMagicEffectInfo::Invisibility; });
}

void UCEScriptSubsystem::RegisterQuestFlowNatives()
{
	FScriptVM& V = *VM;
	const FName Actor(TEXT("Actor")), Ref(TEXT("ObjectReference")), Base(TEXT("ActorBase")), Location(TEXT("Location")), Game(TEXT("Game")),
		Cell(TEXT("Cell"));
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Int = [](const FNativeCall& C, int32 i, int32 Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Forms = [this](const TCHAR* Kind) -> TMap<FFormKey, FFormKey>& { return State->RefForms.FindOrAdd(FName(Kind)); };
	auto Flags = [this](const TCHAR* Kind) -> TSet<FFormKey>& { return State->RefFlags.FindOrAdd(FName(Kind)); };
	// The base a reference was made from (created ones keep theirs).
	auto BaseOf = [this](const FFormKey& Reference) -> FFormKey
	{
		if (const FFormKey* Created = State->Created.Find(Reference)) return *Created;
		if (IsPlayerReference(Reference)) return FFormKey(FName(TEXT("Fallout4.esm")), 0x7);
		return ReferenceBase(Reference);
	};

	// ---------------------------------------------------------------- ownership (XOWN, until scripts change it)
	// A reference's owner: what a script set ("Owner": an actor base, a faction or an actor), else its record's XOWN.
	auto OwnerOf = [this, Forms](const FFormKey& Reference)
	{
		if (const FFormKey* Set = Forms(TEXT("Owner")).Find(Reference)) return *Set;
		FRecordData R;
		return ReadRecord(Reference, R) ? R.GetFormKey(Tag("XOWN")) : FFormKey();
	};
	auto OwnerOfType = [this, OwnerOf](const FFormKey& Reference, uint32 Want)
	{
		const FFormKey Owner = OwnerOf(Reference);
		return !Owner.IsNull() && FormType(Owner) == Want ? Owner : FFormKey();
	};
	auto SetOwner = [this, Forms](const FFormKey& Reference, const FFormKey& Owner) { Forms(TEXT("Owner")).Add(Reference, Owner); };
	V.RegisterNative(Ref, TEXT("GetActorOwner"), [this, Self, OwnerOfType](FNativeCall& C) { C.Result = FormValue(OwnerOfType(Self(C), Tag("NPC_")), TEXT("ActorBase")); });
	V.RegisterNative(Ref, TEXT("GetFactionOwner"), [this, Self, OwnerOfType](FNativeCall& C) { C.Result = FormValue(OwnerOfType(Self(C), Tag("FACT")), TEXT("Faction")); });
	V.RegisterNative(Ref, TEXT("GetActorRefOwner"), [this, Self, OwnerOf](FNativeCall& C)
	{
		const FFormKey Owner = OwnerOf(Self(C));
		C.Result = !Owner.IsNull() && (IsPlayerReference(Owner) || FormType(Owner) == Tag("ACHR") || State->Created.Contains(Owner)) ? FormValue(Owner, TEXT("Actor")) : SV();
	});
	V.RegisterNative(Ref, TEXT("HasActorRefOwner"), [this, Self, OwnerOf](FNativeCall& C)
	{
		const FFormKey Owner = OwnerOf(Self(C));
		C.Result = SV::MakeBool(!Owner.IsNull() && (IsPlayerReference(Owner) || FormType(Owner) == Tag("ACHR") || State->Created.Contains(Owner)));
	});
	auto SetOwnerNative = [this, Self, SetOwner](FNativeCall& C) { SetOwner(Self(C), ArgForm(C, 0)); };
	V.RegisterNative(Ref, TEXT("SetActorOwner"), SetOwnerNative);
	V.RegisterNative(Ref, TEXT("SetFactionOwner"), SetOwnerNative);
	V.RegisterNative(Ref, TEXT("SetActorRefOwner"), SetOwnerNative);
	V.RegisterNative(Cell, TEXT("SetActorOwner"), SetOwnerNative);
	V.RegisterNative(Cell, TEXT("SetFactionOwner"), SetOwnerNative);
	// IsOwnedBy(akActor): owned by it, its base, or a faction it's in.
	V.RegisterNative(Ref, TEXT("IsOwnedBy"), [this, Self, OwnerOf, BaseOf](FNativeCall& C)
	{
		const FFormKey Owner = OwnerOf(Self(C)), Who = ArgForm(C, 0);
		bool bOwned = !Owner.IsNull() && (Owner == Who || Owner == BaseOf(Who));
		if (!bOwned && !Owner.IsNull() && FormType(Owner) == Tag("FACT"))
		{
			const TMap<FFormKey, int32>* Ranks = State->FactionRanks.Find(Who);
			bOwned = Ranks && Ranks->Contains(Owner) && (*Ranks)[Owner] >= 0;
		}
		C.Result = SV::MakeBool(bOwned);
	});

	// ---------------------------------------------------------------- location ref types, editor location
	V.RegisterNative(Ref, TEXT("SetLocRefType"), [this, Self, Forms](FNativeCall& C)
	{
		// SetLocRefType(akLoc, akRefType): this reference has that ref type from now on.
		const FFormKey Me = Self(C), Type = ArgForm(C, 1);
		if (Type.IsNull()) return;
		State->RefFlags.FindOrAdd(FName(*FString::Printf(TEXT("LocRefType %s"), *Type.ToString()))).Add(Me);
		if (FCEScriptState::FRefInfo* Info = State->RefInfos.Find(Me)) Info->RefTypes.AddUnique(Type);
	});
	V.RegisterNative(Ref, TEXT("HasLocRefType"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Type = ArgForm(C, 0);
		bool bHas = State->RefFlags.FindOrAdd(FName(*FString::Printf(TEXT("LocRefType %s"), *Type.ToString()))).Contains(Me);
		FRecordData R;
		if (!bHas && ReadRecord(Me, R))
		{
			for (int32 i = 0; i < R.Count(Tag("XLRT")) && !bHas; ++i)
			{
				const TConstArrayView<uint8> B = R.Get(Tag("XLRT"), i);
				for (int32 k = 0; k + 4 <= B.Num() && !bHas; k += 4)
				{
					uint32 Id = 0;
					FMemory::Memcpy(&Id, B.GetData() + k, 4);
					bHas = Id && R.ResolveFormId(Id) == Type;
				}
			}
		}
		C.Result = SV::MakeBool(bHas);
	});
	V.RegisterNative(Ref, TEXT("GetEditorLocation"), [this, Self](FNativeCall& C)
	{
		// Where the reference was placed: its persistent location (XLCN), else its original cell's location.
		const FFormKey Me = Self(C);
		FRecordData R;
		FFormKey Loc = ReadRecord(Me, R) ? R.GetFormKey(Tag("XLCN")) : FFormKey();
		if (Loc.IsNull()) Loc = ReferenceLocation(Me);
		C.Result = FormValue(Loc, TEXT("Location"));
	});
	V.RegisterNative(Ref, TEXT("SetPersistLoc"), [](FNativeCall&) {});
	V.RegisterNative(Ref, TEXT("ClearFromOldLocations"), [](FNativeCall&) {});

	// ---------------------------------------------------------------- activation text, taken, harvested
	V.RegisterNative(Ref, TEXT("SetActivateTextOverride"), [this, Self](FNativeCall& C)
	{
		// SetActivateTextOverride(akMessage): the rollover says the message's text instead (None: its own again).
		const FFormKey Me = Self(C), Message = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		FRecordData R;
		if (Message.IsNull() || !Data || !ReadRecord(Message, R)) { SetActivateTextOverride(Me, FString()); return; }
		FString Text = Data->GetText(R, Tag("FULL"));
		if (Text.IsEmpty()) Text = Data->GetText(R, Tag("DESC"));
		SetActivateTextOverride(Me, Text);
	});
	V.RegisterNative(Ref, TEXT("SetPlayerHasTaken"), [Self, Flags, Bool](FNativeCall& C) { if (Bool(C, 0, true)) Flags(TEXT("PlayerHasTaken")).Add(Self(C)); else Flags(TEXT("PlayerHasTaken")).Remove(Self(C)); });
	V.RegisterNative(Ref, TEXT("SetHarvested"), [Self, Flags, Bool](FNativeCall& C) { if (Bool(C, 0, true)) Flags(TEXT("Harvested")).Add(Self(C)); else Flags(TEXT("Harvested")).Remove(Self(C)); });
	// IsQuestItem: held by an alias flagged Quest Object (ALFL 0x4) of a running quest.
	V.RegisterNative(Ref, TEXT("IsQuestItem"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool((AliasFlagsOf(Self(C)) & 0x4) != 0); });

	// ---------------------------------------------------------------- triggers, furniture, linked actors
	V.RegisterNative(Ref, TEXT("GetTriggerObjectCount"), [this, Self](FNativeCall& C)
	{
		// Characters inside the trigger now (the living and the dead; disabled ones aren't there).
		int32 Count = 0;
		if (const TSet<FFormKey>* In = TriggerOccupants.Find(Self(C))) for (const FFormKey& A : *In) Count += IsDisabled(A) ? 0 : 1;
		C.Result = SV::MakeInt(Count);
	});
	V.RegisterNative(Ref, TEXT("IsFurnitureInUse"), [this, Self, Bool](FNativeCall& C)
	{
		// IsFurnitureInUse(abIgnoreReserved): someone near is using it.
		const FFormKey Me = Self(C);
		FPlacement At;
		bool bUsed = false;
		if (FindActorsNear && ActorForm && LocateReference(Me, At))
		{
			for (const FFormKey& A : FindActorsNear(At.Position, 600.f, false)) bUsed |= ActorForm(A, TEXT("Furniture")) == Me;
		}
		C.Result = SV::MakeBool(bUsed);
	});
	V.RegisterNative(Ref, TEXT("IsFurnitureMarkerInUse"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		FPlacement At;
		bool bUsed = false;
		if (FindActorsNear && ActorForm && LocateReference(Me, At))
		{
			for (const FFormKey& A : FindActorsNear(At.Position, 600.f, false)) bUsed |= ActorForm(A, TEXT("Furniture")) == Me;
		}
		C.Result = SV::MakeBool(bUsed);
	});

	// ---------------------------------------------------------------- death: killers, dead counts, ash piles
	V.RegisterNative(Actor, TEXT("GetKiller"), [this, Self, Forms](FNativeCall& C) { C.Result = FormValue(Forms(TEXT("Killer")).FindRef(Self(C)), TEXT("Actor")); });
	V.RegisterNative(Base, TEXT("GetDeadCount"), [this, Self, BaseOf](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		int32 Dead = 0;
		for (const FFormKey& D : State->Dead) Dead += BaseOf(D) == Me ? 1 : 0;
		C.Result = SV::MakeInt(Dead);
	});
	// AttachAshPile(akAshPileBase): a pile where the body is (disintegrated); SetCriticalStage(4: disintegrate end) takes the body away.
	V.RegisterNative(Actor, TEXT("AttachAshPile"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		FFormKey Pile = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (Pile.IsNull() && Data) Pile = Data->GetDatabase().FindByEditorId(Tag("ACTI"), TEXT("DefaultAshPile1"));
		if (!Pile.IsNull()) CreateReference(Pile, Me);
	});
	V.RegisterNative(Actor, TEXT("SetCriticalStage"), [this, Self, Int](FNativeCall& C)
	{
		const int32 Stage = Int(C, 0, 0);
		// 2 goo end, 4 disintegrate end: the body is gone (its pile stays).
		if (Stage == 2 || Stage == 4) SetEnabled(Self(C), false);
	});

	// ---------------------------------------------------------------- power, workshops
	V.RegisterNative(Ref, TEXT("IsPowered"), [this, Self](FNativeCall& C)
	{
		const UCEWorkshopSubsystem* Workshops = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
		C.Result = SV::MakeBool(Workshops && Workshops->IsPowered(Self(C)));
	});
	V.RegisterNative(Ref, TEXT("CanProduceForWorkshop"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(Ref, TEXT("RaidTargetsAvailable"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Ref, TEXT("WaitForWorkshopResourceRecalc"), [](FNativeCall&) {});

	// ---------------------------------------------------------------- dialogue: SayCustom
	// SayCustom(akKeyword, akSpeakTo, abSpeakInPlayersHead): a line from the topics of that keyword (custom subtype),
	// the first whose conditions hold for the speaker.
	V.RegisterNative(Ref, TEXT("SayCustom"), [this, Self](FNativeCall& C)
	{
		const FFormKey Speaker = Self(C), Keyword = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || Keyword.IsNull()) return;
		if (!State->bCustomTopics)
		{
			State->bCustomTopics = true;
			const double Start = FPlatformTime::Seconds();
			for (const FFormKey& Dial : Data->GetDatabase().GetFormsOfType(Tag("DIAL")))
			{
				FRecordData R;
				FString Error;
				if (!Data->GetDatabase().Read(Dial, R, Error)) continue;
				const FFormKey K = R.GetFormKey(Tag("KNAM"));
				if (!K.IsNull()) State->CustomTopics.FindOrAdd(K).Add(Dial);
			}
			UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %d custom topic keywords indexed (%.0f ms)"), State->CustomTopics.Num(), (FPlatformTime::Seconds() - Start) * 1000.0);
		}
		const TArray<FFormKey>* Topics = State->CustomTopics.Find(Keyword);
		if (!Topics) return;
		for (const FFormKey& Dial : *Topics)
		{
			FRecordData R;
			const FFormKey Quest = ReadRecord(Dial, R) ? R.GetFormKey(Tag("QNAM")) : FFormKey();
			if (!Quest.IsNull() && State->Quests && !State->Quests->IsRunning(Quest)) continue;
			if (PickInfo(Dial, Speaker, Quest).IsNull())
			{
				UE_LOG(LogCEWorld, Verbose, TEXT("Dialogue: %s has no line of custom %s's topic %s"), *Speaker.ToString(), *Keyword.ToString(), *Dial.ToString());
				continue;
			}
			UE_LOG(LogCEWorld, Log, TEXT("Dialogue: %s says custom %s: topic %s (of %d)"), *Speaker.ToString(), *Keyword.ToString(), *Dial.ToString(), Topics->Num());
			SayTopic(Speaker, Dial, Quest, false, nullptr);
			return;
		}
	});

	// ---------------------------------------------------------------- AI, commands, favours, look-at
	V.RegisterNative(Actor, TEXT("EnableAI"), [this, Self, Flags, Bool](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		const bool bOn = Bool(C, 0, true);
		if (bOn) Flags(TEXT("AIOff")).Remove(Me); else Flags(TEXT("AIOff")).Add(Me);
		if (ActorCommand) ActorCommand(Me, bOn ? FName(TEXT("EnableAI")) : FName(TEXT("DisableAI")), FFormKey());
	});
	V.RegisterNative(Actor, TEXT("IsAIEnabled"), [Self, Flags](FNativeCall& C) { C.Result = SV::MakeBool(!Flags(TEXT("AIOff")).Contains(Self(C))); });
	V.RegisterNative(Actor, TEXT("SetLookAt"), [this, Self](FNativeCall& C) { if (ActorCommand) ActorCommand(Self(C), TEXT("LookAt"), ArgForm(C, 0)); });
	V.RegisterNative(Actor, TEXT("ClearLookAt"), [this, Self](FNativeCall& C) { if (ActorCommand) ActorCommand(Self(C), TEXT("LookAt"), FFormKey()); });
	V.RegisterNative(Actor, TEXT("SetHeadTracking"), [this, Self, Bool](FNativeCall& C) { if (!Bool(C, 0, true) && ActorCommand) ActorCommand(Self(C), TEXT("LookAt"), FFormKey()); });
	auto FlagNative = [Self, Flags, Bool](const TCHAR* Kind) { return [Self, Flags, Bool, Kind](FNativeCall& C) { if (Bool(C, 0, true)) Flags(Kind).Add(Self(C)); else Flags(Kind).Remove(Self(C)); }; };
	auto HasFlag = [Self, Flags](const TCHAR* Kind) { return [Self, Flags, Kind](FNativeCall& C) { C.Result = SV::MakeBool(Flags(Kind).Contains(Self(C))); }; };
	V.RegisterNative(Actor, TEXT("SetCanDoCommand"), FlagNative(TEXT("CanDoCommand")));
	V.RegisterNative(Actor, TEXT("SetDoingFavor"), FlagNative(TEXT("DoingFavor")));
	V.RegisterNative(Actor, TEXT("IsDoingFavor"), HasFlag(TEXT("DoingFavor")));
	V.RegisterNative(Actor, TEXT("SetAvoidPlayer"), FlagNative(TEXT("AvoidPlayer")));
	V.RegisterNative(Actor, TEXT("AllowBleedoutDialogue"), FlagNative(TEXT("BleedoutDialogue")));
	V.RegisterNative(Actor, TEXT("SetAlert"), FlagNative(TEXT("Alert")));
	V.RegisterNative(Actor, TEXT("IsAlerted"), HasFlag(TEXT("Alert")));
	V.RegisterNative(Actor, TEXT("SetCommandState"), [](FNativeCall&) {});
	V.RegisterNative(Actor, TEXT("IsCommandedActor"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Base, TEXT("SetProtected"), FlagNative(TEXT("BaseProtected")));
	V.RegisterNative(Base, TEXT("IsProtected"), [this, Self, Flags](FNativeCall& C)
	{
		FRecordData R;
		uint32 Acbs = 0;
		C.Result = SV::MakeBool(Flags(TEXT("BaseProtected")).Contains(Self(C)) || State->Protected.Contains(Self(C))
			|| (ReadRecord(Self(C), R) && R.Read(Tag("ACBS"), 0, Acbs) && (Acbs & 0x800)));
	});
	V.RegisterNative(Base, TEXT("SetInvulnerable"), FlagNative(TEXT("Invulnerable")));
	V.RegisterNative(Actor, TEXT("ChangeAnimArchetype"), [this, Self, Forms](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		const FFormKey Archetype = ArgForm(C, 0);
		if (Archetype.IsNull()) Forms(TEXT("AnimArchetype")).Remove(Me); else Forms(TEXT("AnimArchetype")).Add(Me, Archetype);
	});
	V.RegisterNative(Actor, TEXT("SetOverrideVoiceType"), [this, Self, Forms](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		const FFormKey Voice = ArgForm(C, 0);
		if (Voice.IsNull()) Forms(TEXT("VoiceType")).Remove(Me); else Forms(TEXT("VoiceType")).Add(Me, Voice);
	});
	V.RegisterNative(Actor, TEXT("ResetHealthAndLimbs"), [this, Self](FNativeCall& C) { if (ActorCommand) ActorCommand(Self(C), TEXT("ResetHealth"), FFormKey()); });
	V.RegisterNative(Actor, TEXT("StartSneaking"), [this, Self](FNativeCall& C) { if (ActorCommand) ActorCommand(Self(C), TEXT("Sneak"), FFormKey()); });
	// PlayIdleWithTarget(akIdle, akTarget): the idle (the target's half plays with it in the game).
	V.RegisterNative(Actor, TEXT("PlayIdleWithTarget"), [this, Self](FNativeCall& C)
	{
		C.Result = SV::MakeBool(PlayCharacterIdle && PlayCharacterIdle(Self(C), ArgForm(C, 0)));
	});
	V.RegisterNative(Actor, TEXT("MarkItemAsFavorite"), [](FNativeCall&) {});
	V.RegisterNative(Actor, TEXT("GetFlyingState"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Actor, TEXT("IsDismembered"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	// PushActorAway(akActor, afMagnitude) / ApplyHavokImpulse: the character staggers or falls (ragdoll above 4).
	V.RegisterNative(Ref, TEXT("PushActorAway"), [this, Self](FNativeCall& C)
	{
		const FFormKey Target = ArgForm(C, 0);
		const float Magnitude = C.Args.IsValidIndex(1) ? C.Args[1].AsFloat() : 1.f;
		if (ActorCommand && !Target.IsNull()) ActorCommand(Target, FName(*FString::Printf(TEXT("PushAway %s %.1f"), *Self(C).ToString(), Magnitude)), Self(C));
	});

	// ---------------------------------------------------------------- relationships
	auto RankBetween = [this, BaseOf](const FFormKey& A, const FFormKey& B) -> int32
	{
		const FFormKey BaseA = BaseOf(A), BaseB = BaseOf(B);
		if (const int32* Set = State->RelationshipRanks.Find({ BaseA, BaseB })) return *Set;
		// RELA records: DATA parent (4), child (4), rank (u16), flags; the parent's rank towards the child, both ways.
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return 0;
		for (const FFormKey& Rela : Data->GetDatabase().GetFormsOfType(Tag("RELA")))
		{
			FRecordData R;
			uint32 Parent = 0, Child = 0;
			uint16 Rank = 0;
			if (!ReadRecord(Rela, R) || !R.Read(Tag("DATA"), 0, Parent) || !R.Read(Tag("DATA"), 4, Child) || !R.Read(Tag("DATA"), 8, Rank)) continue;
			const FFormKey P = R.ResolveFormId(Parent), Ch = R.ResolveFormId(Child);
			if ((P == BaseA && Ch == BaseB) || (P == BaseB && Ch == BaseA)) return int32(Rank) - 4; // 0 lover .. 8 archnemesis -> 4 .. -4
		}
		return 0;
	};
	V.RegisterNative(Actor, TEXT("GetRelationshipRank"), [Self, RankBetween, this](FNativeCall& C) { C.Result = SV::MakeInt(RankBetween(Self(C), ArgForm(C, 0))); });
	V.RegisterNative(Actor, TEXT("SetRelationshipRank"), [this, Self, Int, BaseOf](FNativeCall& C)
	{
		const FFormKey A = BaseOf(Self(C)), B = BaseOf(ArgForm(C, 0));
		State->RelationshipRanks.Add({ A, B }, Int(C, 1, 0));
		State->RelationshipRanks.Add({ B, A }, Int(C, 1, 0));
	});
	V.RegisterNative(Actor, TEXT("GetHighestRelationshipRank"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });
	V.RegisterNative(Actor, TEXT("GetLowestRelationshipRank"), [](FNativeCall& C) { C.Result = SV::MakeInt(0); });

	// ---------------------------------------------------------------- locations: linked locations, resets
	auto LinksOf = [this](const FFormKey& Loc, const FFormKey& Keyword) -> TArray<FFormKey>&
	{
		return State->LocationLinks.FindOrAdd({ Loc, Keyword });
	};
	V.RegisterNative(Location, TEXT("AddLinkedLocation"), [Self, LinksOf, this](FNativeCall& C)
	{
		// AddLinkedLocation(akLoc, akKeyword): both ways, as the game links them.
		const FFormKey Me = Self(C), Other = ArgForm(C, 0), Keyword = ArgForm(C, 1);
		LinksOf(Me, Keyword).AddUnique(Other);
		LinksOf(Other, Keyword).AddUnique(Me);
	});
	V.RegisterNative(Location, TEXT("RemoveLinkedLocation"), [Self, LinksOf, this](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Other = ArgForm(C, 0), Keyword = ArgForm(C, 1);
		LinksOf(Me, Keyword).Remove(Other);
		LinksOf(Other, Keyword).Remove(Me);
	});
	V.RegisterNative(Location, TEXT("IsLinkedLocation"), [Self, LinksOf, this](FNativeCall& C)
	{
		C.Result = SV::MakeBool(LinksOf(Self(C), ArgForm(C, 1)).Contains(ArgForm(C, 0)));
	});
	V.RegisterNative(Location, TEXT("GetAllLinkedLocations"), [this, Self, LinksOf](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeFormArray(TEXT("Location"));
		for (const FFormKey& L : LinksOf(Self(C), ArgForm(C, 0))) A->Items.Add(FormValue(L, TEXT("Location")));
		C.Result = SV::MakeArray(A);
	});
	// Location.Reset / Cell.Reset / EncounterZone.Reset: cleared again, its people and things back on the next visit.
	V.RegisterNative(Location, TEXT("Reset"), [this, Self](FNativeCall& C) { State->ClearedLocations.Remove(Self(C)); });
	V.RegisterNative(Cell, TEXT("Reset"), [](FNativeCall&) {});
	V.RegisterNative(TEXT("EncounterZone"), TEXT("Reset"), [](FNativeCall&) {});
	V.RegisterNative(Ref, TEXT("EnableFastTravel"), [](FNativeCall&) {});
	V.RegisterNative(Cell, TEXT("EnableFastTravel"), [](FNativeCall&) {});
	V.RegisterNative(Ref, TEXT("GetEncounterZone"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		FFormKey Zone = ReadRecord(Self(C), R) ? R.GetFormKey(Tag("XEZN")) : FFormKey();
		if (Zone.IsNull())
		{
			FRecordData CellR;
			if (ReadRecord(CurrentCellOf(Self(C)), CellR)) Zone = CellR.GetFormKey(Tag("XEZN"));
		}
		C.Result = FormValue(Zone, TEXT("EncounterZone"));
	});

	// ---------------------------------------------------------------- Reset: back as it was placed
	// Reset(akTarget = None): enabled, alive, its own inventory and lock, at its placed spot (or moved to the target).
	V.RegisterNative(Ref, TEXT("Reset"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C), To = ArgForm(C, 0);
		State->Dead.Remove(Me);
		State->Inventories.Remove(Me);
		State->Locked.Remove(Me);
		State->LockLevels.Remove(Me);
		State->Moved.Remove(Me);
		if (IsDisabled(Me)) SetEnabled(Me, true);
		FPlacement Placed;
		if (!To.IsNull() && LocateReference(To, Placed)) SetReferencePlacement(Me, Placed);
		else if (LocateReference(Me, Placed)) SetReferencePlacement(Me, Placed);
	});

	// ---------------------------------------------------------------- records: sizes, keys, components, value
	auto Bounds = [this, BaseOf](const FFormKey& Reference, int32 Axis) -> float
	{
		// OBND: x1 y1 z1 x2 y2 z2 (int16 each), scaled by the reference's XSCL.
		FRecordData R;
		int16 Lo = 0, Hi = 0;
		if (!ReadRecord(BaseOf(Reference), R) || !R.Read(Tag("OBND"), Axis * 2, Lo) || !R.Read(Tag("OBND"), 6 + Axis * 2, Hi)) return 0.f;
		float Scale = 1.f;
		FRecordData Ref;
		if (ReadRecord(Reference, Ref)) Ref.Read(Tag("XSCL"), 0, Scale);
		return float(Hi - Lo) * Scale;
	};
	V.RegisterNative(Ref, TEXT("GetWidth"), [Self, Bounds](FNativeCall& C) { C.Result = SV::MakeFloat(Bounds(Self(C), 0)); });
	V.RegisterNative(Ref, TEXT("GetLength"), [Self, Bounds](FNativeCall& C) { C.Result = SV::MakeFloat(Bounds(Self(C), 1)); });
	V.RegisterNative(Ref, TEXT("GetHeight"), [Self, Bounds](FNativeCall& C) { C.Result = SV::MakeFloat(Bounds(Self(C), 2)); });
	V.RegisterNative(Ref, TEXT("GetKey"), [this, Self](FNativeCall& C)
	{
		// XLOC: level (1), padding (3), key (4).
		FRecordData R;
		uint32 Key = 0;
		C.Result = ReadRecord(Self(C), R) && R.Read(Tag("XLOC"), 4, Key) && Key ? FormValue(R.ResolveFormId(Key), TEXT("Key")) : SV();
	});
	// GetComponentCount(akComponent or a misc item): components in what it holds, its junk broken down.
	V.RegisterNative(Ref, TEXT("GetComponentCount"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Want = ArgForm(C, 0);
		int32 Total = 0;
		TArray<FFormKey> Items;
		if (ListCharacterItems && ListCharacterItems(Me, Items))
		{
			for (const FFormKey& Item : Items)
			{
				const int32 N = CountCharacterItem ? CountCharacterItem(Me, Item) : 0;
				Total += ComponentsIn(Item, Want) * N;
			}
		}
		else for (const TPair<FFormKey, int32>& I : ReferenceContents(Me)) Total += ComponentsIn(I.Key, Want) * I.Value;
		C.Result = SV::MakeInt(Total);
	});
	V.RegisterNative(Ref, TEXT("GetInventoryValue"), [this, Self](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		int32 Total = 0;
		auto ValueOf = [this](const FFormKey& Item)
		{
			// DATA value: the first int of most items (weapons: DNAM's).
			FRecordData R;
			int32 Value = 0;
			if (!ReadRecord(Item, R)) return 0;
			if (R.Type == Tag("WEAP")) R.Read(Tag("DNAM"), 0x2C, Value);
			else if (R.Type == Tag("ARMO")) R.Read(Tag("DATA"), 0, Value);
			else R.Read(Tag("DATA"), 0, Value);
			return FMath::Max(0, Value);
		};
		TArray<FFormKey> Items;
		const FFormKey Me = Self(C);
		if (ListCharacterItems && ListCharacterItems(Me, Items)) { for (const FFormKey& I : Items) Total += ValueOf(I) * (CountCharacterItem ? FMath::Max(0, CountCharacterItem(Me, I)) : 1); }
		else for (const TPair<FFormKey, int32>& I : ReferenceContents(Me)) Total += ValueOf(I.Key) * I.Value;
		C.Result = SV::MakeInt(Total);
	});
	V.RegisterNative(TEXT("ObjectMod"), TEXT("GetLooseMod"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		C.Result = ReadRecord(Self(C), R) ? FormValue(R.GetFormKey(Tag("LNAM")), TEXT("MiscObject")) : SV();
	});
	V.RegisterNative(TEXT("Weapon"), TEXT("GetAmmo"), [this, Self](FNativeCall& C)
	{
		// DNAM: ammo first.
		FRecordData R;
		uint32 Ammo = 0;
		C.Result = ReadRecord(Self(C), R) && R.Read(Tag("DNAM"), 0, Ammo) && Ammo ? FormValue(R.ResolveFormId(Ammo), TEXT("Ammo")) : SV();
	});
	V.RegisterNative(TEXT("Weather"), TEXT("GetClassification"), [this, Self](FNativeCall& C)
	{
		// DATA flags (byte 11 in FO4's WTHR DATA): 1 pleasant, 2 cloudy, 4 rainy, 8 snow; -1 none.
		FRecordData R;
		uint8 Flags = 0;
		int32 Class = -1;
		if (ReadRecord(Self(C), R) && R.Read(Tag("DATA"), 11, Flags))
		{
			if (Flags & 0x1) Class = 0; else if (Flags & 0x2) Class = 1; else if (Flags & 0x4) Class = 2; else if (Flags & 0x8) Class = 3;
		}
		C.Result = SV::MakeInt(Class);
	});

	// ---------------------------------------------------------------- game: saves, travel, cosmetic camera
	V.RegisterNative(Game, TEXT("RequestSave"), [this](FNativeCall&) { if (RequestAutoSave) RequestAutoSave(); });
	// FastTravel(akDestination): the player there at once.
	V.RegisterNative(Game, TEXT("FastTravel"), [this](FNativeCall& C)
	{
		const FFormKey To = ArgForm(C, 0);
		FPlacement At;
		if (To.IsNull() || !LocateReference(To, At)) return;
		if (MoveToReference && MoveToReference(ActingPlayer(), To, At)) return;
		if (MoveCharacter) MoveCharacter(ActingPlayer(), At);
	});
	for (const TCHAR* Quiet : { TEXT("StartDialogueCameraOrCenterOnTarget"), TEXT("StopDialogueCamera"), TEXT("ShakeController"), TEXT("TriggerScreenBlood"),
		TEXT("SetCharGenHUDMode"), TEXT("SetInsideMemoryHUDMode"), TEXT("SetCameraTarget"), TEXT("SetPlayerAIDriven"), TEXT("SetPlayerOnElevator") })
	{
		V.RegisterNative(Game, Quiet, [](FNativeCall&) {});
	}
	// The player's Pip-Boy radio (each player's own; scripts see the host's).
	V.RegisterNative(Game, TEXT("GetPlayerRadioFrequency"), [this](FNativeCall& C) { const UCEAudioSubsystem* A = UCEAudioSubsystem::Get(this); C.Result = SV::MakeFloat(A ? A->GetPlayerRadioFrequency() : 0.f); });
	V.RegisterNative(Game, TEXT("IsPlayerRadioOn"), [this](FNativeCall& C) { const UCEAudioSubsystem* A = UCEAudioSubsystem::Get(this); C.Result = SV::MakeBool(A && A->IsPlayerRadioOn()); });
	V.RegisterNative(Game, TEXT("SetPlayerRadioFrequency"), [this](FNativeCall& C)
	{
		if (UCEAudioSubsystem* A = UCEAudioSubsystem::Get(this)) A->SetPlayerRadio(A->IsPlayerRadioOn(), C.Args.Num() ? C.Args[0].AsFloat() : 0.f);
	});
	V.RegisterNative(Game, TEXT("IsPlayerListening"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Actor, TEXT("SetSubGraphFloatVariable"), [](FNativeCall&) {});
	// (Kept with the reference's small texts: saved with them.)
	V.RegisterNative(Actor, TEXT("SetAlpha"), [this, Self](FNativeCall& C) { SetActorAlpha(Self(C), C.Args.Num() ? C.Args[0].AsFloat() : 1.f); });
	V.RegisterNative(Ref, TEXT("PlayImpactEffect"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(TEXT("VisualEffect"), TEXT("Play"), [](FNativeCall&) {});
	V.RegisterNative(TEXT("VisualEffect"), TEXT("Stop"), [](FNativeCall&) {});
	// Radios: on or off as scripts say (MakeRadioReceiver makes one, on).
	// (Off is kept too: a radio that starts on is on until a script says otherwise.)
	V.RegisterNative(Ref, TEXT("SetRadioOn"), [Self, Flags, Bool](FNativeCall& C)
	{
		const bool bOn = Bool(C, 0, true);
		Flags(bOn ? TEXT("RadioOn") : TEXT("RadioOff")).Add(Self(C));
		Flags(bOn ? TEXT("RadioOff") : TEXT("RadioOn")).Remove(Self(C));
	});
	V.RegisterNative(Ref, TEXT("IsRadioOn"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		FRadioReceiver Radio;
		const bool bStarts = ReadRecord(ReferenceBase(Self(C)), R) && CEData::DecodeRadioReceiver(R, Radio) && Radio.bStartsActive;
		C.Result = SV::MakeBool(IsRadioOn(Self(C), bStarts));
	});
	// MakeRadioReceiver(frequency, volume, model, active, no signal static).
	V.RegisterNative(Ref, TEXT("MakeRadioReceiver"), [this, Self, Flags, Bool](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		if (C.Args.Num()) State->RefTexts.FindOrAdd(TEXT("RadioFrequency")).Add(Me, FString::SanitizeFloat(C.Args[0].AsFloat()));
		const bool bOn = C.Args.Num() < 4 || Bool(C, 3, true);
		Flags(bOn ? TEXT("RadioOn") : TEXT("RadioOff")).Add(Me);
		Flags(bOn ? TEXT("RadioOff") : TEXT("RadioOn")).Remove(Me);
	});
	V.RegisterNative(Ref, TEXT("SetRadioVolume"), [](FNativeCall&) {});
	V.RegisterNative(Ref, TEXT("MakeTransmitterRepeater"), [](FNativeCall&) {});

	// ---------------------------------------------------------------- power armor: NPCs in and out
	auto ChangeItem = [this](const FFormKey& Holder, const FFormKey& Item, int32 Count)
	{
		if (ChangeCharacterInventory && ChangeCharacterInventory(Holder, Item, Count)) return;
		ChangeReferenceItem(Holder, Item, Count);
	};
	// SwitchToPowerArmor(akPowerArmor): in (None: out); see UCEScriptSubsystem::SwitchPowerArmor.
	V.RegisterNative(Actor, TEXT("SwitchToPowerArmor"), [this, Self](FNativeCall& C) { SwitchPowerArmor(Self(C), ArgForm(C, 0)); });
	V.RegisterNative(Actor, TEXT("IsInPowerArmor"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(!PowerArmorOf(Self(C)).IsNull()); });

	// ---------------------------------------------------------------- packages, idles, workshops
	// Package.GetOwningQuest: its owner quest (QNAM), else the quest whose alias runs it (ALPC).
	V.RegisterNative(TEXT("Package"), TEXT("GetOwningQuest"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		FRecordData R;
		FFormKey Quest = ReadRecord(Me, R) ? R.GetFormKey(Tag("QNAM")) : FFormKey();
		if (Quest.IsNull())
		{
			if (!State->bPackageQuests)
			{
				State->bPackageQuests = true;
				const TSharedPtr<const FCEGameData> Data = GameData();
				if (Data)
				{
					for (const FFormKey& Q : Data->GetDatabase().GetFormsOfType(Tag("QUST")))
					{
						FRecordData QR;
						if (!ReadRecord(Q, QR)) continue;
						for (int32 i = 0; i < QR.Count(Tag("ALPC")); ++i)
						{
							uint32 Id = 0;
							if (QR.Read(Tag("ALPC"), 0, Id, i) && Id) State->PackageQuests.Add(QR.ResolveFormId(Id), Q);
						}
					}
				}
			}
			Quest = State->PackageQuests.FindRef(Me);
		}
		C.Result = FormValue(Quest, TEXT("Quest"));
	});
	// PlayIdleAction(akAction, akTarget): the action (ActionDraw, ActionIdleWarn...) through its graph.
	V.RegisterNative(Actor, TEXT("PlayIdleAction"), [this, Self](FNativeCall& C)
	{
		FRecordData R;
		const FString Action = ReadRecord(ArgForm(C, 0), R) ? R.GetString(Tag("EDID")) : FString();
		if (!Action.IsEmpty() && ActorCommand) ActorCommand(Self(C), FName(*FString::Printf(TEXT("Action %s"), *Action)), FFormKey());
		C.Result = SV::MakeBool(!Action.IsEmpty());
	});
	// StartWorkshop(abStart = true): the player into this workbench's workshop mode.
	V.RegisterNative(Ref, TEXT("StartWorkshop"), [this, Self, Bool](FNativeCall& C)
	{
		if (Bool(C, 0, true) && RunConsoleCommand) RunConsoleCommand(FString::Printf(TEXT("workshop enter %s"), *Self(C).ToString()));
	});
	V.RegisterNative(Ref, TEXT("Repair"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		State->Destroyed.Remove(Me);
		State->DestructionDamage.Remove(Me);
		State->DestructionStages.Remove(Me);
		if (ClearReferenceDestruction) ClearReferenceDestruction(Me);
	});
	// RemoveComponents(akComponent, aiCount, abSilent): components taken from what it holds (the component items
	// first, then junk containing it, broken down: what's left over of that junk's other parts stays).
	V.RegisterNative(Ref, TEXT("RemoveComponents"), [this, Self, Int, ChangeItem](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Component = ArgForm(C, 0);
		int32 Left = Int(C, 1, 1);
		TArray<TPair<FFormKey, int32>> Held;
		TArray<FFormKey> Items;
		if (ListCharacterItems && ListCharacterItems(Me, Items)) for (const FFormKey& I : Items) Held.Emplace(I, CountCharacterItem ? CountCharacterItem(Me, I) : 0);
		else for (const TPair<FFormKey, int32>& I : ReferenceContents(Me)) Held.Emplace(I.Key, I.Value);
		Held.Sort([this, &Component](const TPair<FFormKey, int32>& A, const TPair<FFormKey, int32>& B) { return (A.Key == Component) > (B.Key == Component); });
		// What a broken-down junk item had more than was wanted comes back as those components' scrap items (MNAM),
		// as at a workbench.
		TMap<FFormKey, int32> Back;
		for (const TPair<FFormKey, int32>& I : Held)
		{
			const int32 Per = ComponentsIn(I.Key, Component);
			FRecordData R;
			const bool bJunk = I.Key != Component && Per > 0 && ReadRecord(I.Key, R) && R.Type == Tag("MISC");
			for (int32 n = 0; n < I.Value && Left > 0 && Per > 0; ++n)
			{
				ChangeItem(Me, I.Key, -1);
				const int32 Used = FMath::Min(Per, Left);
				Left -= Per;
				if (!bJunk) continue;
				const TConstArrayView<uint8> B = R.Get(Tag("CVPA"));
				for (int32 i = 0; i + 8 <= B.Num(); i += 8)
				{
					uint32 Id = 0, Count = 0;
					FMemory::Memcpy(&Id, B.GetData() + i, 4);
					FMemory::Memcpy(&Count, B.GetData() + i + 4, 4);
					const FFormKey Part = Id ? R.ResolveFormId(Id) : FFormKey();
					if (Part.IsNull() || Count == 0) continue;
					Back.FindOrAdd(Part) += int32(Count) - (Part == Component ? Used : 0);
				}
				// (Each of the wanted component's lines was counted whole above; Used comes off only once.)
			}
			if (Left <= 0) break;
		}
		for (const TPair<FFormKey, int32>& P : Back)
		{
			FRecordData Cmpo;
			const FFormKey Scrap = P.Value > 0 && ReadRecord(P.Key, Cmpo) ? Cmpo.GetFormKey(Tag("MNAM")) : FFormKey();
			// (A scrap item that is itself the junk just broken: one adhesive from one c_Adhesive - nothing comes back.)
			if (!Scrap.IsNull()) ChangeItem(Me, Scrap, P.Value);
		}
	});
	V.RegisterNative(Ref, TEXT("StoreInWorkshop"), [this, Self](FNativeCall& C)
	{
		// StoreInWorkshop(akWorkshop): into the workbench's container, out of the world.
		const FFormKey Me = Self(C), Bench = ArgForm(C, 0);
		const FFormKey Base = ReferenceBase(Me);
		if (Bench.IsNull() || Base.IsNull()) return;
		ChangeReferenceItem(Bench, Base, 1);
		SetEnabled(Me, false);
	});
	V.RegisterNative(Ref, TEXT("GetConnectedObjects"), [this, Self](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeFormArray(TEXT("ObjectReference"));
		const FFormKey Me = Self(C);
		for (const TPair<FFormKey, TPair<FFormKey, FFormKey>>& W : State->WorkshopWires)
		{
			if (W.Value.Key == Me) A->Items.Add(FormValue(W.Value.Value, TEXT("ObjectReference")));
			else if (W.Value.Value == Me) A->Items.Add(FormValue(W.Value.Key, TEXT("ObjectReference")));
		}
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Ref, TEXT("IsWithinBuildableArea"), [this, Self](FNativeCall& C)
	{
		// IsWithinBuildableArea(akWorkshop): within its build area (the workbench's linked area, else 120 m of it).
		const FFormKey Bench = ArgForm(C, 0);
		FPlacement A, B;
		C.Result = SV::MakeBool(LocateReference(Self(C), A) && LocateReference(Bench, B) && FVector3f::Dist(A.Position, B.Position) < 120.f * 70.f);
	});
	for (const TCHAR* Quiet : { TEXT("Dismount"), TEXT("SetDirectAtTarget"), TEXT("SendStealAlarm"),
		TEXT("FanMotorOn"), TEXT("ApplyMaterialSwap"), TEXT("InterruptCast") })
	{
		V.RegisterNative(FName(Quiet) == TEXT("Dismount") ? Actor : Ref, Quiet, [](FNativeCall&) {});
	}
	V.RegisterNative(Actor, TEXT("IsOnMount"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Actor, TEXT("IsBeingRiddenBy"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Actor, TEXT("SendAssaultAlarm"), [](FNativeCall&) {});
	V.RegisterNative(Game, TEXT("TurnPlayerRadioOn"), [this, Bool](FNativeCall& C)
	{
		if (UCEAudioSubsystem* A = UCEAudioSubsystem::Get(this)) A->SetPlayerRadio(Bool(C, 0, true), A->GetPlayerRadioFrequency());
	});

	// ---------------------------------------------------------------- batch 3
	// Weapon.Fire(akSource, akAmmo): one shot from the source (the game's turrets, artillery and set pieces).
	V.RegisterNative(TEXT("Weapon"), TEXT("Fire"), [this, Self](FNativeCall& C)
	{
		if (FireWeaponFrom) FireWeaponFrom(ArgForm(C, 0), Self(C), ArgForm(C, 1));
	});
	V.RegisterNative(Actor, TEXT("MoveToPackageLocation"), [this, Self](FNativeCall& C)
	{
		if (ActorCommand) ActorCommand(Self(C), TEXT("MoveToPackageLocation"), FFormKey());
	});
	// HasNode(name): the model's nodes aren't known here; none.
	V.RegisterNative(Ref, TEXT("HasNode"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	// The settlement picker (caravan routes, recruiting): no menu for scripts here yet; as if cancelled.
	V.RegisterNative(Ref, TEXT("OpenWorkshopSettlementMenu"), [](FNativeCall& C) { C.Result = SV(); });
	V.RegisterNative(Ref, TEXT("OpenWorkshopSettlementMenuEx"), [](FNativeCall& C) { C.Result = SV(); });
	// SetRace(akRace): its race from now on (GetRace), none: back to its base's.
	// (Its body: the character takes it into its look, SyncScriptRace.)
	V.RegisterNative(Actor, TEXT("SetRace"), [this, Self](FNativeCall& C) { SetScriptRace(Self(C), ArgForm(C, 0)); });
	// Deferred kill: hurt to 0 and beyond doesn't kill until it ends (then, if at 0 health, it dies).
	V.RegisterNative(Actor, TEXT("StartDeferredKill"), [Self, Flags](FNativeCall& C) { Flags(TEXT("DeferredKill")).Add(Self(C)); });
	V.RegisterNative(Actor, TEXT("EndDeferredKill"), [this, Self, Flags](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		Flags(TEXT("DeferredKill")).Remove(Me);
		const TMap<FFormKey, float>* Values = State->Values.Find(Me);
		static const FFormKey Health(FName(TEXT("Fallout4.esm")), 0x2D4);
		if (Values && Values->Contains(Health) && (*Values)[Health] <= 0.f && !State->Dead.Contains(Me) && !IsPlayerReference(Me))
		{
			if (OnKillActor) OnKillActor(Me, FFormKey());
			if (!State->Dead.Contains(Me)) SetActorDead(Me, true, FFormKey());
		}
	});
	V.RegisterNative(Actor, TEXT("GetEquippedSpell"), [](FNativeCall& C) { C.Result = SV(); });
	V.RegisterNative(Actor, TEXT("SetAllowFlying"), FlagNative(TEXT("AllowFlying")));
	// Cannibal / vampire feeding: the feeding idle (the perks' effects are their own magic effects).
	for (const TCHAR* Feed : { TEXT("StartCannibal"), TEXT("StartVampireFeed") })
	{
		V.RegisterNative(Actor, Feed, [this, Self, Feed](FNativeCall& C)
		{
			if (ActorCommand) ActorCommand(Self(C), TEXT("Action ActionIdle"), FFormKey());
			// The corpse fed on is marked (HasBeenEaten): Cannibal offers each one once.
			if (FCString::Strcmp(Feed, TEXT("StartCannibal")) == 0 && C.Args.Num() > 0 && C.Args[0].Object && State)
			{
				const FFormKey Target = FormOf(C.Args[0].Object);
				if (!Target.IsNull()) State->Eaten.Add(Target);
			}
			C.Result = SV::MakeBool(true);
		});
	}
	V.RegisterNative(Actor, TEXT("AttemptAnimationSetSwitch"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Actor, TEXT("ClearExpressionOverride"), [](FNativeCall&) {});
	// Terminal.ShowOnPipboy: the terminal on the Pip-Boy (holotape terminals): through the terminal menu.
	V.RegisterNative(TEXT("Terminal"), TEXT("ShowOnPipboy"), [this, Self](FNativeCall& C)
	{
		if (ShowTerminal) ShowTerminal(Self(C));
	});
	// Quiet: visuals and physics the world handles itself.
	for (const TCHAR* Quiet : { TEXT("AttachTo"), TEXT("AttachWire"), TEXT("ProcessTrapHit"), TEXT("AddDependentAnimatedObjectReference"), TEXT("ForceAddRagdollToWorld") })
	{
		V.RegisterNative(Ref, Quiet, [](FNativeCall& C) { C.Result = SV(); });
	}
	// Its model's Havok mass (kg; 1 without a body): machines push what they make by mass times speed.
	V.RegisterNative(Ref, TEXT("GetMass"), [this, Self](FNativeCall& C)
	{
		UCEWorkshopSubsystem* Workshop = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
		const FFormKey Base = ReferenceBase(Self(C));
		C.Result = SV::MakeFloat(Workshop && !Base.IsNull() ? Workshop->MassOf(Base) : 1.f);
	});
}

int32 UCEScriptSubsystem::ComponentsIn(const FFormKey& Item, const FFormKey& Component)
{
	if (Item == Component) return 1;
	// A misc item's components: CVPA, component (4) and count (4) each.
	FRecordData R;
	if (!ReadRecord(Item, R) || R.Type != Tag("MISC")) return 0;
	const TConstArrayView<uint8> B = R.Get(Tag("CVPA"));
	int32 Total = 0;
	for (int32 i = 0; i + 8 <= B.Num(); i += 8)
	{
		uint32 Id = 0, Count = 0;
		FMemory::Memcpy(&Id, B.GetData() + i, 4);
		FMemory::Memcpy(&Count, B.GetData() + i + 4, 4);
		if (Id && R.ResolveFormId(Id) == Component) Total += int32(Count);
	}
	return Total;
}

FFormKey UCEScriptSubsystem::PowerArmorOf(const FFormKey& Actor) const
{
	const TMap<FFormKey, FFormKey>* InArmor = State ? State->RefForms.Find(FName(TEXT("PowerArmor"))) : nullptr;
	return InArmor ? InArmor->FindRef(Actor) : FFormKey();
}

FFormKey UCEScriptSubsystem::PowerArmorFrameArmor(const FFormKey& Furniture) const
{
	// The frame armour a frame (FURN) is worn as: the one sharing its "usePowerArmorFrame..." keyword (a BoS or raider
	// frame), else the plain frame (ArmorPoweredFrame), else any.
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return FFormKey();
	const FFormDatabase& Db = Data->GetDatabase();
	auto Keywords = [&](const FFormKey& Form)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		FString Error;
		if (!Db.Read(Form, R, Error)) return Out;
		const TConstArrayView<uint8> K = R.Get(Tag("KWDA"));
		for (int32 i = 0; i + 4 <= K.Num(); i += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, K.GetData() + i, 4);
			Out.Add(R.ResolveFormId(Id));
		}
		return Out;
	};
	TArray<FFormKey> Wanted;
	for (const FFormKey& K : Keywords(Furniture))
	{
		FRecordData R;
		FString Error;
		if (Db.Read(K, R, Error) && R.GetString(Tag("EDID")).StartsWith(TEXT("usePowerArmorFrame"))) Wanted.Add(K);
	}
	FFormKey Plain, Any;
	for (const FFormKey& Armor : Db.GetFormsOfType(Tag("ARMO")))
	{
		if (!CEWorld::IsPowerArmorFrame(*Data, Armor)) continue;
		const TArray<FFormKey> Has = Keywords(Armor);
		for (const FFormKey& K : Wanted) if (Has.Contains(K)) return Armor;
		FRecordData R;
		FString Error;
		if (Plain.IsNull() && Db.Read(Armor, R, Error) && R.GetString(Tag("EDID")).Equals(TEXT("ArmorPoweredFrame"), ESearchCase::IgnoreCase)) Plain = Armor;
		if (Any.IsNull()) Any = Armor;
	}
	return !Plain.IsNull() ? Plain : Any;
}

void UCEScriptSubsystem::SwitchPowerArmor(const FFormKey& Me, const FFormKey& Frame)
{
	// In: the frame's pieces worn (one of each slot), the frame itself worn as its frame armour (the body then stands in
	// it: CEWorld::BodyRaceOf), the frame gone from the world. Out (Frame null): the pieces back in the frame, which stands
	// where the wearer was.
	if (!State || Me.IsNull()) return;
	auto ChangeItem = [this](const FFormKey& Holder, const FFormKey& Item, int32 Count)
	{
		if (ChangeCharacterInventory && ChangeCharacterInventory(Holder, Item, Count)) return;
		ChangeReferenceItem(Holder, Item, Count);
	};
	// (All three made first: adding one can move the others, so the references are taken after.)
	const FName WornName(*FString::Printf(TEXT("PowerArmorWorn %s"), *Me.ToString()));
	for (const FName& Name : { FName(TEXT("PowerArmor")), FName(TEXT("PowerArmorFrameArmor")), WornName }) State->RefForms.FindOrAdd(Name);
	TMap<FFormKey, FFormKey>& InArmor = State->RefForms.FindChecked(FName(TEXT("PowerArmor")));
	TMap<FFormKey, FFormKey>& FrameArmor = State->RefForms.FindChecked(FName(TEXT("PowerArmorFrameArmor")));
	// The pieces it wears from a frame: piece -> frame (one of each).
	TMap<FFormKey, FFormKey>& Worn = State->RefForms.FindChecked(WornName);
	if (const FFormKey Old = InArmor.FindRef(Me); !Old.IsNull())
	{
		if (Old == Frame) return;
		for (auto It = Worn.CreateIterator(); It; ++It)
		{
			if (It.Value() != Old) continue;
			const FFormKey Piece = It.Key();
			if (EquipCharacterItem) EquipCharacterItem(Me, Piece, false);
			ChangeItem(Me, Piece, -1);
			ChangeReferenceItem(Old, Piece, 1);
			It.RemoveCurrent();
		}
		if (const FFormKey Armor = FrameArmor.FindRef(Me); !Armor.IsNull())
		{
			if (EquipCharacterItem) EquipCharacterItem(Me, Armor, false);
			ChangeItem(Me, Armor, -1);
			FrameArmor.Remove(Me);
		}
		FPlacement At;
		if (LocateReference(Me, At)) SetReferencePlacement(Old, At);
		SetEnabled(Old, true);
		InArmor.Remove(Me);
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s out of power armor %s"), *Me.ToString(), *Old.ToString());
	}
	if (Frame.IsNull()) return;
	const TSharedPtr<const FCEGameData> Data = GameData();
	TArray<FFormKey> Pieces;
	uint32 Slots = 0;
	for (const TPair<FFormKey, int32>& I : ReferenceContents(Frame))
	{
		if (I.Value <= 0 || FormType(I.Key) != Tag("ARMO") || (Data && !CEWorld::IsPowerArmorItem(*Data, I.Key))) continue;
		FRecordData R;
		const TConstArrayView<uint8> Bod = ReadRecord(I.Key, R) ? R.Get(Tag("BOD2")) : TConstArrayView<uint8>();
		uint32 S = 0;
		if (Bod.Num() >= 4) FMemory::Memcpy(&S, Bod.GetData(), 4);
		if (S & Slots) continue;
		Slots |= S;
		Pieces.Add(I.Key);
	}
	for (const FFormKey& Piece : Pieces)
	{
		ChangeReferenceItem(Frame, Piece, -1);
		ChangeItem(Me, Piece, 1);
		if (EquipCharacterItem) EquipCharacterItem(Me, Piece, true);
		Worn.Add(Piece, Frame);
	}
	if (const FFormKey Armor = PowerArmorFrameArmor(ReferenceBase(Frame)); !Armor.IsNull())
	{
		ChangeItem(Me, Armor, 1);
		if (EquipCharacterItem) EquipCharacterItem(Me, Armor, true);
		FrameArmor.Add(Me, Armor);
	}
	SetEnabled(Frame, false);
	InArmor.Add(Me, Frame);
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s into power armor %s (%d pieces, frame armour %s)"), *Me.ToString(), *Frame.ToString(), Pieces.Num(), *FrameArmor.FindRef(Me).ToString());
}

void UCEScriptSubsystem::GiveOwnPowerArmor(const FFormKey& Me, const FFormKey& FrameBase)
{
	if (!State || Me.IsNull() || FrameBase.IsNull()) return;
	const FName GivenName(TEXT("PowerArmorGiven"));
	if (const TMap<FFormKey, FFormKey>* Given = State->RefForms.Find(GivenName); Given && Given->Contains(Me)) return;
	if (!PowerArmorOf(Me).IsNull()) return;
	const FFormKey Frame = CreateReference(FrameBase, Me);
	if (Frame.IsNull()) return;
	State->RefForms.FindOrAdd(GivenName).Add(Me, Frame);
	SwitchPowerArmor(Me, Frame);
}

float UCEScriptSubsystem::GetPowerArmorPieceHealth(const FFormKey& Holder, const FFormKey& Piece, float Max) const
{
	// (Under the holder's values, keyed by the piece: an armour form is never an actor value.)
	const TMap<FFormKey, float>* Held = State ? State->Values.Find(Holder) : nullptr;
	const float* Health = Held ? Held->Find(Piece) : nullptr;
	return Health ? FMath::Min(*Health, Max) : Max;
}

void UCEScriptSubsystem::SetPowerArmorPieceHealth(const FFormKey& Holder, const FFormKey& Piece, float Health)
{
	if (State && !Holder.IsNull() && !Piece.IsNull()) State->Values.FindOrAdd(Holder).Add(Piece, FMath::Max(0.f, Health));
}
