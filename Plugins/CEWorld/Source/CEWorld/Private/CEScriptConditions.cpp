// SPDX-License-Identifier: MIT
// Conditions as scripts' systems see them (quest stage log entries, alias fills), and the searches that fill aliases:
// near another alias's reference, among a location's references of a type, or among references matching conditions.
// Function indices from public community documentation (xEdit definitions), checked against the game's records; a
// function not known here is reported as such, never guessed.
//
// Cost: reference facts are read once and cached; searches look only at the references a fill can reach (the near
// reference's links, a location's references, the loaded cells, placed actors of a base) - never the whole load order.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/Conditions.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "Async/ParallelFor.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	/** Form ids in a field of 4-byte ids (KWDA, XLRT...). */
	bool ListHas(const FRecordData& R, uint32 Field, const FFormKey& Want)
	{
		const TConstArrayView<uint8> B = R.Get(Field);
		for (int32 o = 0; o + 4 <= B.Num(); o += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, B.GetData() + o, 4);
			if (Id && R.ResolveFormId(Id) == Want) return true;
		}
		return false;
	}
}

TConstArrayView<FFormKey> UCEScriptSubsystem::PlacedActorsOf(const FFormKey& Base)
{
	if (!State) return {};
	if (!State->bActorIndex)
	{
		State->bActorIndex = true;
		const TSharedPtr<const FCEGameData> Data = GameData();
		const TArray<FFormKey> Actors = Data ? Data->GetDatabase().GetFormsOfType(Tag("ACHR")) : TArray<FFormKey>();
		TArray<FFormKey> Bases;
		Bases.SetNum(Actors.Num());
		ParallelFor(Actors.Num(), [&](int32 i)
		{
			FRecordData R;
			FString E;
			if (Data->GetDatabase().Read(Actors[i], R, E) && !R.IsDeleted()) Bases[i] = R.GetFormKey(Tag("NAME"));
		});
		for (int32 i = 0; i < Actors.Num(); ++i)
		{
			if (!Bases[i].IsNull()) State->ActorsByBase.FindOrAdd(Bases[i]).Add(Actors[i]);
		}
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: indexed %d placed actors"), Actors.Num());
	}
	const TArray<FFormKey>* Found = State->ActorsByBase.Find(Base);
	return Found ? TConstArrayView<FFormKey>(*Found) : TConstArrayView<FFormKey>();
}

namespace
{
	const FCEScriptState::FRefInfo& RefInfo(UCEScriptSubsystem& S, FCEScriptState& State, const FFormKey& Ref)
	{
		if (const FCEScriptState::FRefInfo* Found = State.RefInfos.Find(Ref)) return *Found;
		FCEScriptState::FRefInfo Info;
		if (const FFormKey* Base = State.Created.Find(Ref))
		{
			Info.Base = *Base;
		}
		else
		{
			FRecordData R;
			if (S.ReadRecord(Ref, R))
			{
				Info.Base = R.GetFormKey(Tag("NAME"));
				const TConstArrayView<uint8> Types = R.Get(Tag("XLRT"));
				for (int32 o = 0; o + 4 <= Types.Num(); o += 4)
				{
					uint32 Id;
					FMemory::Memcpy(&Id, Types.GetData() + o, 4);
					if (Id) Info.RefTypes.Add(R.ResolveFormId(Id));
				}
				const uint32 LinkTag = R.Count(Tag("XLKR")) > 0 ? Tag("XLKR") : Tag("LNKR");
				for (int32 i = 0; i < R.Count(LinkTag); ++i)
				{
					uint32 K = 0, T = 0;
					if (R.Read(LinkTag, 0, K, i) && R.Read(LinkTag, 4, T, i) && T) Info.Links.Emplace(K ? R.ResolveFormId(K) : FFormKey(), R.ResolveFormId(T));
				}
			}
			if (const TSharedPtr<const FCEGameData> Data = S.GameData()) Info.Cell = Data->GetDatabase().GetReferenceCell(Ref);
		}
		return State.RefInfos.Add(Ref, MoveTemp(Info));
	}
}

TOptional<float> UCEScriptSubsystem::ScriptCondition(const FCondition& C, const FFormKey& InSubject, const FFormKey& Quest)
{
	if (!State) return TOptional<float>();
	FCEQuests* Quests = State->Quests.Get();
	auto AliasRef = [&](int32 Id) { return Quests ? Quests->GetAlias(Quest, Id) : FFormKey(); };
	// Run on: 0 subject, 1 the dialogue's target (when known), 2 a reference, 5 a quest alias (Param3); others
	// (combat target, event data...) unknown.
	FFormKey Subject;
	switch (C.RunOn)
	{
	case 0: Subject = InSubject; break;
	case 1: if (ConditionTarget.IsNull()) return TOptional<float>(); Subject = ConditionTarget; break;
	case 2: Subject = C.Reference; break;
	case 5: Subject = AliasRef(C.Param3); break;
	default: return TOptional<float>();
	}
	if (C.Flags & 0x10) return TOptional<float>(); // swap subject and target
	// "Use aliases": a reference parameter is an alias id.
	const FFormKey Param1 = (C.Flags & 0x2) ? AliasRef(int32(C.Param1)) : C.Param1Form;
	auto B = [](bool b) { return b ? 1.f : 0.f; };
	const FFormKey Base = Subject == PlayerReference() ? FFormKey(FName(TEXT("Fallout4.esm")), 0x7) : RefInfo(*this, *State, Subject).Base;
	auto ReadBase = [&](FRecordData& R) { return ReadRecord(Base.IsNull() ? Subject : Base, R); };
	// A reference's location: its cell's (XLCN), else its worldspace's; a location is its own.
	auto LocationOf = [&](const FFormKey& Ref) -> FFormKey { return ReferenceLocation(Ref); };
	auto Within = [&](FFormKey At, const FFormKey& Want)
	{
		for (int32 Depth = 0; !At.IsNull() && Depth < 16; ++Depth)
		{
			if (At == Want) return true;
			FRecordData R;
			At = ReadRecord(At, R) ? R.GetFormKey(Tag("PNAM")) : FFormKey();
		}
		return false;
	};
	switch (C.Function)
	{
	case 1: // GetDistance(reference): game units
	{
		FPlacement A, To;
		if (Param1.IsNull() || !LocateReference(Subject, A) || !LocateReference(Param1, To)) return TOptional<float>();
		return FVector3f::Dist(A.Position, To.Position);
	}
	case 513: // IsCombatTarget(actor): the two are fighting (either has the other as a target)
		if (!CombatTargetsOf || Param1.IsNull()) return TOptional<float>();
		return B(CombatTargetsOf(Param1).Contains(Subject) || CombatTargetsOf(Subject).Contains(Param1));
	case 555: // HasLoaded3D: a character in the world, or a reference of a loaded cell
	{
		if (IsLiveActor && IsLiveActor(Subject)) return 1.f;
		bool bLoaded = false;
		for (const TPair<TObjectKey<ACECellActor>, TArray<FFormKey>>& P : CellScripted) bLoaded |= P.Value.Contains(Subject);
		return B(bLoaded);
	}
	case 719: // IsHostileToActor(actor)
		if (!ActorQuery || Param1.IsNull()) return TOptional<float>();
		return B(ActorQuery(Subject, TEXT("Hostile"), Param1));
	case 449: // GetFactionRelation(actor): 0 neutral, 1 enemy, 2 ally (friends count as allies here)
		if (!ActorQuery || Param1.IsNull()) return TOptional<float>();
		return ActorQuery(Subject, TEXT("FactionEnemy"), Param1) ? 1.f : ActorQuery(Subject, TEXT("FactionAlly"), Param1) ? 2.f : 0.f;
	case 14: case 277: // GetValue, GetBaseValue
	{
		if (C.Function == 14)
		{
			if (const TMap<FFormKey, float>* V = State->Values.Find(Subject); V && V->Contains(C.Param1Form)) return (*V)[C.Param1Form];
		}
		if (const TMap<FFormKey, float>* V = State->BaseValues.Find(Subject); V && V->Contains(C.Param1Form)) return (*V)[C.Param1Form];
		FRecordData R;
		float Out = 0.f;
		if (ReadBase(R))
		{
			for (int32 i = 0; i < R.Count(Tag("PRPS")); ++i)
			{
				uint32 Id = 0;
				float F = 0.f;
				if (R.Read(Tag("PRPS"), 0, Id, i) && R.Read(Tag("PRPS"), 4, F, i) && R.ResolveFormId(Id) == C.Param1Form) Out = F;
			}
		}
		return Out;
	}
	case 286: if (IsSneakingOf) return B(IsSneakingOf(Subject)); return TOptional<float>(); // IsSneaking
	case 35: return B(IsDisabled(Subject));                                              // GetDisabled
	case 46: return B(State->Dead.Contains(Subject));                                    // GetDead
	case 56: return B(Quests && Quests->IsRunning(C.Param1Form));                        // GetQuestRunning
	case 58: return Quests ? float(Quests->GetStage(C.Param1Form)) : 0.f;                // GetStage
	case 59: return B(Quests && Quests->IsStageDone(C.Param1Form, int32(C.Param2)));      // GetStageDone
	case 67: return B(RefInfo(*this, *State, Subject).Cell == C.Param1Form);              // GetInCell
	case 69: { FRecordData R; return B(ReadBase(R) && R.GetFormKey(Tag("RNAM")) == C.Param1Form); } // GetIsRace
	case 70: return B(SexOf(Base.IsNull() ? Subject : Base) == C.Param1);                // GetIsSex
	case 71: case 73:                                                                    // GetInFaction, GetFactionRank
	{
		int32 Rank = -2;
		if (const TMap<FFormKey, int32>* Set = State->FactionRanks.Find(Subject); Set && Set->Contains(C.Param1Form)) Rank = (*Set)[C.Param1Form];
		else
		{
			FRecordData R;
			if (ReadBase(R))
			{
				for (int32 i = 0; i < R.Count(Tag("SNAM")); ++i)
				{
					uint32 Id = 0;
					int8 Value = 0;
					if (R.Read(Tag("SNAM"), 0, Id, i) && R.Read(Tag("SNAM"), 4, Value, i) && R.ResolveFormId(Id) == C.Param1Form) Rank = Value;
				}
			}
		}
		if (Rank < 0) Rank = AliasFactionRank(Subject, C.Param1Form);
		return C.Function == 71 ? B(Rank >= 0) : float(Rank);
	}
	case 72: return B(Base == C.Param1Form || Subject == C.Param1Form);                  // GetIsID
	case 74:                                                                              // GetGlobalValue
	{
		if (const float* G = State->Globals.Find(C.Param1Form)) return *G;
		FRecordData R;
		float V = 0.f;
		if (ReadRecord(C.Param1Form, R)) R.Read(Tag("FLTV"), 0, V);
		return V;
	}
	case 77: return float(FMath::RandRange(0, 99));                                       // GetRandomPercent
	case 80:                                                                              // GetLevel
	{
		if (Subject == PlayerReference() && GetPlayerLevel) return float(GetPlayerLevel());
		FRecordData R;
		int16 Level = 1;
		if (ReadBase(R)) R.Read(Tag("ACBS"), 6, Level);
		return float(FMath::Max<int32>(1, Level));
	}
	case 448: return B(HasPerk(Subject, C.Param1Form));                                    // HasPerk
	case 136: return B(Subject == Param1);                                                // GetIsReference
	case 203: return B(State->Destroyed.Contains(Subject));                               // GetDestroyed
	// The player's radio: there's none to tune yet, so nobody hears a broadcast (quests that wait for the player to
	// listen to a station don't move on by themselves).
	case 613: return 0.f;                                                                 // IsPlayerRadioOn
	case 614: return 0.f;                                                                 // GetPlayerRadioFrequency
	case 811: return 0.f;                                                                 // IsPlayerListening
	case 300:                                                                             // IsInInterior (cell DATA flag 0x1)
	{
		FRecordData R;
		uint16 Flags = 0;
		return B(ReadRecord(RefInfo(*this, *State, Subject).Cell, R) && R.Read(Tag("DATA"), 0, Flags) && (Flags & 0x1));
	}
	case 310:                                                                             // GetInWorldspace
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		return B(Data && Data->GetDatabase().GetCellWorld(RefInfo(*this, *State, Subject).Cell) == C.Param1Form);
	}
	case 359: case 565: return B(Within(LocationOf(Subject), C.Param1Form));              // GetInCurrentLoc, GetIsEditorLocation
	case 426:                                                                             // GetIsVoiceType (a type or a list of them)
	{
		FRecordData R;
		if (!ReadBase(R)) return 0.f;
		const FFormKey Voice = R.GetFormKey(Tag("VTCK"));
		if (Voice == C.Param1Form) return 1.f;
		FRecordData L;
		return B(ReadRecord(C.Param1Form, L) && L.Type == Tag("FLST") && [&] { for (int32 i = 0; i < L.Count(Tag("LNAM")); ++i) { uint32 Id = 0; if (L.Read(Tag("LNAM"), 0, Id, i) && L.ResolveFormId(Id) == Voice) return true; } return false; }());
	}
	case 560:                                                                             // HasKeyword
	{
		if (const TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Subject); Removed && Removed->Contains(C.Param1Form)) return 0.f;
		if (const TSet<FFormKey>* Added = State->KeywordsAdded.Find(Subject); Added && Added->Contains(C.Param1Form)) return 1.f;
		FRecordData R;
		if (ReadRecord(Subject, R) && ListHas(R, Tag("KWDA"), C.Param1Form)) return 1.f;
		return B(ReadBase(R) && ListHas(R, Tag("KWDA"), C.Param1Form));
	}
	case 561: return B(RefInfo(*this, *State, Subject).RefTypes.Contains(C.Param1Form));  // HasRefType
	case 562: { FRecordData R; return B(ReadRecord(LocationOf(Subject), R) && ListHas(R, Tag("KWDA"), C.Param1Form)); } // LocationHasKeyword
	case 563:                                                                             // LocationHasRefType
	{
		FRecordData R;
		TArray<FLocationReference> Refs;
		if (ReadRecord(LocationOf(Subject), R)) CEData::DecodeLocationReferences(R, Refs);
		return B(Refs.ContainsByPredicate([&](const FLocationReference& L) { return L.RefType == C.Param1Form; }));
	}
	case 576: return StoryEventCondition(C, Quest);                                       // GetEventData
	case 566: return B(!Subject.IsNull() && Subject == AliasRef(int32(C.Param1)));       // GetIsAliasRef
	case 650:                                                                             // linked to (alias / reference) by keyword
	{
		const FFormKey Keyword = C.Param2 ? C.Param2Form : FFormKey();
		const TPair<FFormKey, FFormKey> Key(Subject, Keyword);
		if (const FFormKey* Set = State->Links.Find(Key)) return B(*Set == Param1);
		return B(RefInfo(*this, *State, Subject).Links.Contains(TPair<FFormKey, FFormKey>(Keyword, Param1)));
	}
	case 629:                                                                             // GetVMQuestVariable(quest, "::name_var")
	{
		const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(C.Param1Form);
		const FString Name = C.StringParam2.IsEmpty() ? C.StringParam1 : C.StringParam2;
		if (!Obj || Name.IsEmpty()) return TOptional<float>();
		for (const TSharedPtr<FScriptInstance>& I : (*Obj)->Scripts)
		{
			for (const FScriptClass* Cl = I->Class; Cl; Cl = Cl->Parent)
			{
				for (const FString& Try : { Name, FString::Printf(TEXT("::%s_var"), *Name) })
				{
					if (const int32* Index = Cl->VariableIndex.Find(FName(*Try)); Index && I->Variables.IsValidIndex(*Index)) return I->Variables[*Index].AsFloat();
				}
			}
		}
		return TOptional<float>();
	}
	default:
		return TOptional<float>();
	}
}

bool UCEScriptSubsystem::ScriptConditions(TConstArrayView<FCondition> Conditions, const FFormKey& Subject, const FFormKey& Quest, bool bUnknownHolds,
	bool* bOutUnknown)
{
	bool bUnknown = false;
	const bool bHolds = CEData::EvaluateConditions(Conditions, [&](const FCondition& C) -> float
	{
		const TOptional<float> V = ScriptCondition(C, Subject, Quest);
		if (V.IsSet()) return *V;
		bUnknown = true;
		// A value that makes this one condition pass (or fail) as asked.
		const float Against = C.UsesGlobal() ? 0.f : C.Value;
		for (const float Try : { Against, Against + 1.f, Against - 1.f })
		{
			if (C.Test(Try, Against) == bUnknownHolds) return Try;
		}
		return Against;
	}, [&](const FFormKey& Global)
	{
		if (const float* G = State ? State->Globals.Find(Global) : nullptr) return *G;
		FRecordData R;
		float V = 0.f;
		if (ReadRecord(Global, R)) R.Read(Tag("FLTV"), 0, V);
		return V;
	});
	if (bOutUnknown) *bOutUnknown = bUnknown;
	return bHolds;
}

TOptional<FFormKey> UCEScriptSubsystem::FindAliasFill(const FFormKey& Quest, const FQuestRecord::FAlias& Alias)
{
	using EKind = FQuestRecord::FAlias::EKind;
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!State || !State->Quests || !Data) return TOptional<FFormKey>();
	FCEQuests& Quests = *State->Quests;
	// The first candidate whose conditions hold. Conditions this engine can't evaluate: such a candidate still counts
	// (the search was narrow), but finding nothing then means "can't tell", not "nothing".
	bool bAnyUnknown = false;
	// A reference fills one alias of a quest, unless this alias allows reuse in the quest (0x8).
	TSet<FFormKey> Taken;
	if (!(Alias.Flags & 0x8))
	{
		if (const FQuestRecord* Record = QuestRecord(Quest))
		{
			for (const FQuestRecord::FAlias& Other : Record->Aliases)
			{
				if (Other.Id == Alias.Id) continue;
				const FFormKey Held = Quests.GetAlias(Quest, Other.Id);
				if (!Held.IsNull()) Taken.Add(Held);
			}
		}
	}
	auto Pick = [&](TConstArrayView<FFormKey> Candidates) -> FFormKey
	{
		for (const FFormKey& C : Candidates)
		{
			if (C.IsNull() || State->Deleted.Contains(C) || Taken.Contains(C)) continue;
			if (!(Alias.Flags & 0x10) && State->Dead.Contains(C)) continue; // allow dead
			bool bUnknown = false;
			if (ScriptConditions(Alias.Conditions, C, Quest, true, &bUnknown))
			{
				return C;
			}
			bAnyUnknown |= bUnknown;
		}
		return FFormKey();
	};
	auto Result = [&](const FFormKey& Found) -> TOptional<FFormKey>
	{
		if (Found.IsNull() && bAnyUnknown) return TOptional<FFormKey>();
		return Found;
	};

	// Near another alias's reference: references it links to, and that link to it (in its cell).
	if (Alias.NearAlias != INDEX_NONE)
	{
		const FFormKey Near = Quests.GetAlias(Quest, Alias.NearAlias);
		if (Near.IsNull()) return TOptional<FFormKey>();
		TArray<FFormKey> Candidates;
		for (const TPair<FFormKey, FFormKey>& L : RefInfo(*this, *State, Near).Links) Candidates.AddUnique(L.Value);
		const FFormKey Cell = RefInfo(*this, *State, Near).Cell;
		TMap<FFormKey, TArray<FFormKey>>* LinkedFrom = State->CellLinkedFrom.Find(Cell);
		if (!LinkedFrom && !Cell.IsNull())
		{
			LinkedFrom = &State->CellLinkedFrom.Add(Cell);
			for (const FFormKey& Ref : Data->GetDatabase().GetCellReferences(Cell))
			{
				for (const TPair<FFormKey, FFormKey>& L : RefInfo(*this, *State, Ref).Links) LinkedFrom->FindOrAdd(L.Value).Add(Ref);
			}
		}
		if (LinkedFrom)
		{
			if (const TArray<FFormKey>* From = LinkedFrom->Find(Near)) for (const FFormKey& F : *From) Candidates.AddUnique(F);
		}
		return Result(Pick(Candidates));
	}

	// A location's references of a ref type (static references, LCSR / ACSR), filtered by the conditions.
	if (Alias.LocationAlias != INDEX_NONE && !Alias.LocationRefType.IsNull())
	{
		const FFormKey Location = Quests.GetAlias(Quest, Alias.LocationAlias);
		FRecordData R;
		if (Location.IsNull() || !ReadRecord(Location, R)) return TOptional<FFormKey>();
		TArray<FLocationReference> Refs;
		CEData::DecodeLocationReferences(R, Refs);
		TArray<FFormKey> Candidates;
		for (const FLocationReference& L : Refs) if (L.RefType == Alias.LocationRefType) Candidates.Add(L.Reference);
		// The game's map marker ref type: the location's world map marker.
		static const FFormKey MapMarkerRefType(FName(TEXT("Fallout4.esm")), 0x2271F);
		if (Alias.LocationRefType == MapMarkerRefType) Candidates.AddUnique(R.GetFormKey(Tag("MNAM")));
		FFormKey Found = Pick(Candidates);
		if (!Found.IsNull()) return Found;
		// References carrying the type themselves (XLRT): the location's persistent and unique references, then those
		// of its cells and its child locations' cells.
		auto HasType = [&](const FFormKey& Ref) { return RefInfo(*this, *State, Ref).RefTypes.Contains(Alias.LocationRefType); };
		Candidates.Reset();
		for (const uint32 Field : { Tag("LCPR"), Tag("ACPR"), Tag("LCUN"), Tag("ACUN") })
		{
			const bool bUnique = Field == Tag("LCUN") || Field == Tag("ACUN");
			for (int32 i = 0; i < R.Count(Field); ++i)
			{
				const TConstArrayView<uint8> B = R.Get(Field, i);
				for (int32 o = 0; o + 12 <= B.Num(); o += 12)
				{
					uint32 Id = 0;
					FMemory::Memcpy(&Id, B.GetData() + o + (bUnique ? 4 : 0), 4);
					if (Id && HasType(R.ResolveFormId(Id))) Candidates.AddUnique(R.ResolveFormId(Id));
				}
			}
		}
		Found = Pick(Candidates);
		if (!Found.IsNull()) return Found;
		if (!State->bLocationCells)
		{
			State->bLocationCells = true;
			const TArray<FFormKey> Cells = Data->GetDatabase().GetFormsOfType(Tag("CELL"));
			TArray<FFormKey> Of;
			Of.SetNum(Cells.Num());
			ParallelFor(Cells.Num(), [&](int32 i)
			{
				FRecordData C;
				FString E;
				if (Data->GetDatabase().Read(Cells[i], C, E)) Of[i] = C.GetFormKey(Tag("XLCN"));
			});
			for (int32 i = 0; i < Cells.Num(); ++i) if (!Of[i].IsNull()) State->LocationCells.FindOrAdd(Of[i]).Add(Cells[i]);
			UE_LOG(LogCEWorld, Log, TEXT("Scripts: indexed %d cells' locations"), Cells.Num());
		}
		Candidates.Reset();
		for (const TPair<FFormKey, TArray<FFormKey>>& L : State->LocationCells)
		{
			// The location or one inside it (PNAM chain).
			FFormKey At = L.Key;
			bool bInside = false;
			for (int32 Depth = 0; !At.IsNull() && Depth < 16 && !bInside; ++Depth)
			{
				bInside = At == Location;
				FRecordData P;
				if (!bInside) At = ReadRecord(At, P) ? P.GetFormKey(Tag("PNAM")) : FFormKey();
			}
			if (!bInside) continue;
			for (const FFormKey& Cell : L.Value)
			{
				for (const FFormKey& Ref : Data->GetDatabase().GetCellReferences(Cell)) if (HasType(Ref)) Candidates.Add(Ref);
			}
		}
		Found = Pick(Candidates);
		// The game also derives location data we don't rebuild in full: nothing found is "can't tell", not "nothing".
		if (Found.IsNull()) UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: quest %s alias %d: no %s in %s"), *Quest.ToString(), Alias.Id,
			*Alias.LocationRefType.ToString(), *Location.ToString());
		return Found.IsNull() ? TOptional<FFormKey>() : TOptional<FFormKey>(Found);
	}

	if (Alias.Conditions.IsEmpty()) return TOptional<FFormKey>(); // filled by scripts (ForceRefTo)

	// Locations matching the conditions.
	if (Alias.Kind == EKind::Location)
	{
		if (State->Locations.IsEmpty()) State->Locations = Data->GetDatabase().GetFormsOfType(Tag("LCTN"));
		return Result(Pick(State->Locations));
	}
	if (Alias.Kind == EKind::Collection) return TOptional<FFormKey>();

	// References matching the conditions: those loaded (the characters in the world, spawned ones too; only those if
	// actors only), closest to the player first if asked; then (unless only in the loaded area) placed actors of the
	// bases the conditions name (GetIsID).
	TArray<FFormKey> Candidates = LoadedAliasCandidates(Alias);
	FFormKey Found = Pick(Candidates);
	if (Found.IsNull() && !Alias.IsInLoadedArea())
	{
		Candidates.Reset();
		for (const FCondition& C : Alias.Conditions)
		{
			if (C.Function == 72 && C.RunOn == 0 && !C.IsOr()) Candidates.Append(PlacedActorsOf(C.Param1Form));
		}
		Found = Pick(Candidates);
		if (Candidates.IsEmpty()) bAnyUnknown = true; // the rest of the world wasn't searched
	}
	return Result(Found);
}

TArray<FFormKey> UCEScriptSubsystem::LoadedAliasCandidates(const FQuestRecord::FAlias& Alias) const
{
	TArray<FFormKey> Out;
	const bool bActorsOnly = (Alias.Flags & 0x40000) != 0;
	FPlacement Player;
	const bool bPlayer = LocateReference(PlayerReference(), Player);
	// The characters in the world (spawned by scripts or placeatme too, which no cell lists).
	if (FindActorsNear && bPlayer) Out = FindActorsNear(Player.Position, 1.0e9f, (Alias.Flags & 0x10) != 0);
	if (!bActorsOnly)
	{
		for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells) for (const FFormKey& Ref : Cell.Value) Out.AddUnique(Ref);
	}
	// Closest (0x2000): nearest the player first (the first match fills it).
	if ((Alias.Flags & 0x2000) && bPlayer)
	{
		TMap<FFormKey, float> Distance;
		for (const FFormKey& Ref : Out)
		{
			FPlacement At;
			Distance.Add(Ref, LocateReference(Ref, At) ? FVector3f::DistSquared(At.Position, Player.Position) : TNumericLimits<float>::Max());
		}
		Out.StableSort([&Distance](const FFormKey& A, const FFormKey& B) { return Distance[A] < Distance[B]; });
	}
	return Out;
}

TOptional<TArray<FFormKey>> UCEScriptSubsystem::FindCollectionFill(const FFormKey& Quest, const FQuestRecord::FAlias& Alias)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!State || !Data || Alias.Kind != FQuestRecord::FAlias::EKind::Collection) return TOptional<TArray<FFormKey>>();
	// Filled by scripts, or near another alias / from a location (not handled for collections yet).
	if (Alias.Conditions.IsEmpty() || Alias.NearAlias != INDEX_NONE || Alias.LocationAlias != INDEX_NONE || !Alias.ForcedReference.IsNull()
		|| !Alias.ExternalQuest.IsNull() || Alias.bFromEvent)
	{
		UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: quest %s collection %d (%s) not filled here: %d conditions, near %d, location %d, forced %s, external %s, event %d"),
			*Quest.ToString(), Alias.Id, *Alias.Name, Alias.Conditions.Num(), Alias.NearAlias, Alias.LocationAlias, *Alias.ForcedReference.ToString(),
			*Alias.ExternalQuest.ToString(), Alias.bFromEvent);
		return TOptional<TArray<FFormKey>>();
	}
	const double Start = FPlatformTime::Seconds();
	EnsurePersistentIndex();
	// Candidates: the loaded references, then the persistent ones; narrowed by a base (GetIsID) or keyword (HasKeyword)
	// every match must have (an AND condition on the subject).
	TArray<FFormKey> Candidates = LoadedAliasCandidates(Alias);
	if (!Alias.IsInLoadedArea())
	{
		const FCondition* Narrow = Alias.Conditions.FindByPredicate([](const FCondition& C)
		{
			return C.RunOn == 0 && !C.IsOr() && (C.Function == 72 || C.Function == 560) && !C.Param1Form.IsNull();
		});
		if (Narrow && Narrow->Function == 72)
		{
			if (const TArray<FFormKey>* Of = State->PersistentByBase.Find(Narrow->Param1Form)) Candidates.Append(*Of);
		}
		else if (Narrow)
		{
			for (const TPair<FFormKey, TArray<FFormKey>>& Of : State->PersistentByBase)
			{
				FRecordData B;
				if (ReadRecord(Of.Key, B) && ListHas(B, Tag("KWDA"), Narrow->Param1Form)) Candidates.Append(Of.Value);
			}
		}
		else
		{
			Candidates.Append(State->PersistentReferences);
		}
	}
	TArray<FFormKey> Members;
	TSet<FFormKey> Seen;
	for (const FFormKey& C : Candidates)
	{
		bool bAlready = false;
		Seen.Add(C, &bAlready);
		if (bAlready || C.IsNull() || State->Deleted.Contains(C)) continue;
		if (!(Alias.Flags & 0x10) && State->Dead.Contains(C)) continue; // allow dead
		bool bUnknown = false;
		if (ScriptConditions(Alias.Conditions, C, Quest, true, &bUnknown)) Members.Add(C);
	}
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: quest %s collection %d (%s): %d of %d candidates (%.2f s)"), *Quest.ToString(), Alias.Id, *Alias.Name,
		Members.Num(), Seen.Num(), FPlatformTime::Seconds() - Start);
	return Members;
}

void UCEScriptSubsystem::EnsurePersistentIndex()
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!State || State->bPersistentIndex || !Data) return;
	const double Start = FPlatformTime::Seconds();
	State->bPersistentIndex = true;
	State->PersistentReferences = Data->GetDatabase().GetAllPersistentReferences();
	TArray<FFormKey> Bases;
	TArray<TArray<FFormKey, TInlineAllocator<2>>> Links;
	Bases.SetNum(State->PersistentReferences.Num());
	Links.SetNum(State->PersistentReferences.Num());
	ParallelFor(State->PersistentReferences.Num(), [&](int32 i)
	{
		FRecordData R;
		FString E;
		if (!Data->GetDatabase().Read(State->PersistentReferences[i], R, E)) return;
		Bases[i] = R.BaseOverride.IsNull() ? R.GetFormKey(Tag("NAME")) : R.BaseOverride;
		for (int32 j = 0; j < R.Count(Tag("XLKR")); ++j)
		{
			uint32 Target = 0;
			if (R.Read(Tag("XLKR"), 4, Target, j) && Target) Links[i].Add(R.ResolveFormId(Target));
		}
	});
	for (int32 i = 0; i < Bases.Num(); ++i)
	{
		if (!Bases[i].IsNull()) State->PersistentByBase.FindOrAdd(Bases[i]).Add(State->PersistentReferences[i]);
		for (const FFormKey& T : Links[i]) if (!T.IsNull()) State->PersistentLinkedTo.FindOrAdd(T).AddUnique(State->PersistentReferences[i]);
	}
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: indexed %d persistent references (%d bases, %d link targets) in %.2f s"), State->PersistentReferences.Num(),
		State->PersistentByBase.Num(), State->PersistentLinkedTo.Num(), FPlatformTime::Seconds() - Start);
}
