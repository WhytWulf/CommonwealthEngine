// SPDX-License-Identifier: MIT
// Conditions as scripts' systems see them (quest stage log entries, alias fills), and the searches that fill aliases:
// near another alias's reference, among a location's references of a type, or among references matching conditions.
// Function indices from public community documentation (xEdit definitions), checked against the game's records; a
// function not known here is reported as such, never guessed.
//
// Cost: reference facts are read once and cached; searches look only at the references a fill can reach (the near
// reference's links, a location's references, the loaded cells, placed actors of a base) - never the whole load order.
#include "CEScriptState.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEAudio.h"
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

	/** A base record has a keyword: its own, or for an actor base its race's too (as HasKeyword on the actor). */
	bool BaseHasKeyword(const UCEScriptSubsystem& S, const FFormKey& Base, const FFormKey& Keyword)
	{
		FRecordData R;
		if (!S.ReadRecord(Base, R)) return false;
		if (ListHas(R, Tag("KWDA"), Keyword)) return true;
		if (R.Type != Tag("NPC_")) return false;
		const FFormKey Race = R.GetFormKey(Tag("RNAM"));
		FRecordData RaceRecord;
		return !Race.IsNull() && S.ReadRecord(Race, RaceRecord) && ListHas(RaceRecord, Tag("KWDA"), Keyword);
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
	// Run on: 0 subject, 1 the dialogue's target (when known), 2 a reference, 5 a quest alias (Param3), 7 the story
	// event's data (Param3 names the member); others (combat target...) unknown.
	FFormKey Subject;
	switch (C.RunOn)
	{
	case 0: Subject = InSubject; break;
	case 1: if (ConditionTarget.IsNull()) return TOptional<float>(); Subject = ConditionTarget; break;
	case 2: Subject = C.Reference; break;
	case 5: Subject = AliasRef(C.Param3); break;
	case 4: Subject = LinkedReference(InSubject, FFormKey()); break; // its linked reference
	case 7:                                                          // event data: the story event's member (Param3: 'R1'...)
	{
		const FFormKey* Member = StoryEvent ? StoryEvent->Forms.Find(uint16(uint32(C.Param3) & 0xFFFF)) : nullptr;
		if (!Member) return TOptional<float>();
		Subject = *Member;
		break;
	}
	default: return TOptional<float>();
	}
	if (C.Flags & 0x10) return TOptional<float>(); // swap subject and target
	// "Use aliases": a reference parameter is an alias id.
	const FFormKey Param1 = (C.Flags & 0x2) ? AliasRef(int32(C.Param1)) : C.Param1Form;
	auto B = [](bool b) { return b ? 1.f : 0.f; };
	const FFormKey Base = IsPlayerReference(Subject) ? FFormKey(FName(TEXT("Fallout4.esm")), 0x7) : RefInfo(*this, *State, Subject).Base;
	auto ReadBase = [&](FRecordData& R) { return ReadRecord(Base.IsNull() ? Subject : Base, R); };
	// A character in the world answers for its own state (weapon out, what it wears, its health, how it moves...).
	// (Only the functions the body answers: the lookup walks the world's characters.)
	static const TSet<uint16> LiveFunctions = { 682, 722, 776, 182, 263, 141, 249, 25, 568, 704, 623, 683, 49, 580, 329, 773, 430, 640, 27, 769, 286, 672, 801, 589 };
	if (ActorCondition && !Subject.IsNull() && LiveFunctions.Contains(C.Function))
	{
		FCondition Live = C;
		Live.Param1Form = Param1;
		if (const TOptional<float> V = ActorCondition(Subject, Live); V.IsSet()) return V;
	}
	// The same function on the subject (dialogue variants of GetItemCount, HasPerk...).
	auto As = [&](uint16 Function) { FCondition Same = C; Same.Function = Function; Same.RunOn = 0; Same.Flags &= ~0x2; Same.Param1Form = Param1; return ScriptCondition(Same, Subject, Quest); };
	// The hour of the day (0..24).
	auto Hour = [&]() { return WorldGameHour ? float(FMath::Fmod(double(WorldGameHour()), 24.0)) : VM ? float(FMath::Fmod(VM->GetGameHours(), 24.0)) : 12.f; };
	// The weather's classification flags (WTHR DATA byte 11: 1 pleasant, 2 cloudy, 4 rainy, 8 snow).
	auto WeatherFlags = [&]() -> uint8 { FRecordData W; uint8 F = 0; if (GetWeather && ReadRecord(GetWeather(), W)) W.Read(Tag("DATA"), 11, F); return F; };
	auto ActorFlags = [&]() -> uint32 { FRecordData R; uint32 F = 0; if (ReadBase(R) && R.Type == Tag("NPC_")) R.Read(Tag("ACBS"), 0, F); return F; };
	// A reference's location: its cell's (XLCN), else its worldspace's; a location is its own.
	// (While a story event runs, where its people are is worked out once: its nodes ask again and again.)
	auto LocationOf = [&](const FFormKey& Ref) -> FFormKey
	{
		if (!StoryEvent) return ReferenceLocation(Ref);
		if (const FFormKey* Known = StoryEventLocations.Find(Ref)) return *Known;
		return StoryEventLocations.Add(Ref, ReferenceLocation(Ref));
	};
	auto Within = [&](FFormKey At, const FFormKey& Want)
	{
		for (int32 Depth = 0; !At.IsNull() && Depth < 16; ++Depth)
		{
			if (At == Want) return true;
			// (A location's parent, read once.)
			if (const FFormKey* Parent = State->LocationParents.Find(At)) { At = *Parent; continue; }
			FRecordData R;
			const FFormKey Parent = ReadRecord(At, R) ? R.GetFormKey(Tag("PNAM")) : FFormKey();
			State->LocationParents.Add(At, Parent);
			At = Parent;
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
		if (ReadBase(R))
		{
			for (int32 i = 0; i < R.Count(Tag("PRPS")); ++i)
			{
				uint32 Id = 0;
				float F = 0.f;
				if (R.Read(Tag("PRPS"), 0, Id, i) && R.Read(Tag("PRPS"), 4, F, i) && R.ResolveFormId(Id) == C.Param1Form) return F;
			}
		}
		// Else the value's own default (AVIF NAM0: a limb's condition is 100), as GetValue in scripts.
		return GetActorBaseValue(Subject, C.Param1Form);
	}
	case 286: if (IsSneakingOf) return B(IsSneakingOf(Subject)); return TOptional<float>(); // IsSneaking
	case 35: return B(IsDisabled(Subject));                                              // GetDisabled
	case 46: return B(State->Dead.Contains(Subject));                                    // GetDead
	case 127: return B(State->Eaten.Contains(Subject));                                  // HasBeenEaten
	case 56: return B(Quests && Quests->IsRunning(C.Param1Form));                        // GetQuestRunning
	case 58: return Quests ? float(Quests->GetStage(C.Param1Form)) : 0.f;                // GetStage
	case 59: return B(Quests && Quests->IsStageDone(C.Param1Form, int32(C.Param2)));      // GetStageDone
	case 67: return B(!Subject.IsNull() && CurrentCellOf(Subject) == C.Param1Form);       // GetInCell: where it is now (a script may have moved it; the player has no record)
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
		// (A levelled actor's factions are those of what it came out as: its body knows them.)
		const bool bSetByScript = State->FactionRanks.Contains(Subject) && State->FactionRanks[Subject].Contains(C.Param1Form);
		if (Rank < 0 && !bSetByScript && ActorQuery && !Subject.IsNull() && ActorQuery(Subject, TEXT("InFaction"), C.Param1Form)) Rank = 0;
		return C.Function == 71 ? B(Rank >= 0) : float(Rank);
	}
	case 72: return B(Base == C.Param1Form || Subject == C.Param1Form);                  // GetIsID
	case 74: return GlobalValue(C.Param1Form);                                             // GetGlobalValue
	case 117:                                                                             // IsPlayerInRegion (the cell's XCLR)
	{
		const UCEAudioSubsystem* Audio = GetWorld() ? GetWorld()->GetSubsystem<UCEAudioSubsystem>() : nullptr;
		if (!Audio) return TOptional<float>();
		return B(Audio->GetRegions().Contains(C.Param1Form));
	}
	case 77: return float(FMath::RandRange(0, 99));                                       // GetRandomPercent
	case 80:                                                                              // GetLevel
	{
		if (IsPlayerReference(Subject) && GetPlayerLevel) return float(GetPlayerLevel(Subject));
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
	case 613: { const UCEAudioSubsystem* A = UCEAudioSubsystem::Get(this); return B(A && A->IsPlayerRadioOn()); } // IsPlayerRadioOn
	case 614: return 0.f;                                                                 // GetPlayerRadioFrequency
	case 811: return 0.f;                                                                 // IsPlayerListening
	case 300:                                                                             // IsInInterior (cell DATA flag 0x1)
	{
		FRecordData R;
		uint16 Flags = 0;
		return B(!Subject.IsNull() && ReadRecord(CurrentCellOf(Subject), R) && R.Read(Tag("DATA"), 0, Flags) && (Flags & 0x1));
	}
	case 310:                                                                             // GetInWorldspace
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		return B(Data && !Subject.IsNull() && Data->GetDatabase().GetCellWorld(CurrentCellOf(Subject)) == C.Param1Form);
	}
	case 359: case 565: return B(Within(LocationOf(Subject), C.Param1Form));              // GetInCurrentLoc, GetIsEditorLocation
	case 426:                                                                             // GetIsVoiceType (a type or a list of them)
	{
		// (The actor it came out as: a levelled list has none of its own.)
		FFormKey Voice = Subject.IsNull() ? FFormKey() : VoiceTypeFormOf(Subject);
		if (Voice.IsNull())
		{
			FRecordData R;
			if (!ReadBase(R)) return 0.f;
			Voice = R.GetFormKey(Tag("VTCK"));
		}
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
		if (!ReadBase(R)) return 0.f;
		if (ListHas(R, Tag("KWDA"), C.Param1Form)) return 1.f;
		// An actor has its race's keywords too (what RobCo Patcher's race keywordsToAdd and creature tiers rely on).
		if (R.Type != Tag("NPC_")) return 0.f;
		const FFormKey Race = R.GetFormKey(Tag("RNAM"));
		FRecordData RaceRecord;
		return B(!Race.IsNull() && ReadRecord(Race, RaceRecord) && ListHas(RaceRecord, Tag("KWDA"), C.Param1Form));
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
	case 47:                                                                              // GetItemCount(item or form list)
	{
		auto CountOf = [&](const FFormKey& Item)
		{
			if (CountCharacterItem) { const int32 N = CountCharacterItem(Subject, Item); if (N >= 0) return N; }
			const int32* N = ReferenceContents(Subject).Find(Item);
			return N ? *N : 0;
		};
		FRecordData R;
		if (FormType(C.Param1Form) != Tag("FLST") || !ReadRecord(C.Param1Form, R)) return float(CountOf(C.Param1Form));
		int32 Total = 0;
		for (int32 i = 0; i < R.Count(Tag("LNAM")); ++i) { uint32 Id = 0; if (R.Read(Tag("LNAM"), 0, Id, i) && Id) Total += CountOf(R.ResolveFormId(Id)); }
		return float(Total);
	}
	// ---- dialogue variants, locks, time, weather, scenes
	case 510: return As(47);                                                              // DialogueGetItemCount
	case 507: return As(448);                                                             // DialogueHasPerk
	case 5: return B(GetLock(Subject).bLocked);                                           // GetLocked
	case 65: return float(GetLock(Subject).Level);                                        // GetLockLevel
	case 18: return Hour();                                                               // GetCurrentTime
	case 757: { const float H = Hour(); return B(H >= 5.f && H < 7.f); }                  // IsTimeSpanSunrise
	case 762: { const float H = Hour(); return B(H >= 20.f || H < 5.f); }                 // IsTimeSpanNight
	case 763: { const float H = Hour(); return B(H >= 23.f || H < 1.f); }                 // IsTimeSpanMidnight
	case 764: { const float H = Hour(); return B(H >= 5.f && H < 20.f); }                 // IsTimeSpanAnyDay
	case 765: { const float H = Hour(); return B(H >= 18.f || H < 7.f); }                 // IsTimeSpanAnyNight
	case 761: { const float H = Hour(); return B(H >= 18.f && H < 20.f); }                // IsTimeSpanSunset
	case 758: { const float H = Hour(); return B(H >= 7.f && H < 12.f); }                 // IsTimeSpanMorning
	case 759: { const float H = Hour(); return B(H >= 12.f && H < 17.f); }                // IsTimeSpanAfternoon
	case 760: { const float H = Hour(); return B(H >= 17.f && H < 20.f); }                // IsTimeSpanEvening
	case 62: return B((WeatherFlags() & 0x4) != 0);                                       // IsRaining
	case 266: return B((WeatherFlags() & 0x1) != 0);                                      // IsPleasant
	case 267: return B((WeatherFlags() & 0x2) != 0);                                      // IsCloudy
	case 75: return B((WeatherFlags() & 0x8) != 0);                                       // IsSnowing
	case 149: return B(GetWeather && GetWeather() == C.Param1Form);                       // GetIsCurrentWeather
	case 248: return B(State->ScenesPlaying.Contains(C.Param1Form));                      // IsScenePlaying
	case 414: return B(!Param1.IsNull() && !State->Deleted.Contains(Param1));             // Exists(reference)
	case 6:                                                                               // GetPos(axis)
	{
		FPlacement P;
		if (!LocateReference(Subject, P)) return TOptional<float>();
		const uint32 Axis = C.Param1 & 0xFF;
		return Axis == 'X' ? P.Position.X : Axis == 'Y' ? P.Position.Y : P.Position.Z;
	}
	case 8:                                                                               // GetAngle(axis): degrees
	{
		FPlacement P;
		if (!LocateReference(Subject, P)) return TOptional<float>();
		const uint32 Axis = C.Param1 & 0xFF;
		return FMath::RadiansToDegrees(Axis == 'X' ? P.Rotation.X : Axis == 'Y' ? P.Rotation.Y : P.Rotation.Z);
	}
	case 651:                                                                             // GetKeywordDataForCurrentLocation(keyword)
	{
		const float* V = State->LocationKeywordData.Find(TPair<FFormKey, FFormKey>(LocationOf(Subject), C.Param1Form));
		return V ? *V : 0.f;
	}
	case 605: return B(!C.Param2Form.IsNull() && AliasRef(int32(C.Param1)) == C.Param2Form); // LocationAliasIsLocation(alias, location)
	case 625:                                                                             // IsLocationLoaded(location): a loaded cell in it
	{
		for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells)
		{
			FRecordData R;
			if (ReadRecord(Cell.Key, R) && Within(R.GetFormKey(Tag("XLCN")), C.Param1Form)) return 1.f;
		}
		return 0.f;
	}
	// ---- actors' standing
	case 453: return B(State->Teammates.Contains(Subject));                               // GetPlayerTeammate
	case 354: return B(State->Essential.Contains(Subject) || (ActorFlags() & 0x2));       // IsEssential
	case 476: return B(State->Protected.Contains(Subject) || (ActorFlags() & 0x800));     // IsProtected
	case 641: return B((ActorFlags() & 0x20) != 0);                                       // IsUnique
	case 242: return State->Unconscious.Contains(Subject) ? 1.f : 0.f;                    // GetUnconscious
	case 465:                                                                             // GetKeywordItemCount(keyword)
	{
		TArray<FFormKey> Held;
		TMap<FFormKey, int32> Counts;
		if (ListCharacterItems && ListCharacterItems(Subject, Held)) { for (const FFormKey& I : Held) Counts.Add(I, CountCharacterItem ? FMath::Max(0, CountCharacterItem(Subject, I)) : 1); }
		else Counts = ReferenceContents(Subject);
		int32 N = 0;
		for (const TPair<FFormKey, int32>& I : Counts) { FRecordData R; if (I.Value > 0 && ReadRecord(I.Key, R) && ListHas(R, Tag("KWDA"), C.Param1Form)) N += I.Value; }
		return float(N);
	}
	case 398:                                                                             // IsWeaponInList(form list): the equipped weapon
	{
		const FFormKey Weapon = ActorForm ? ActorForm(Subject, TEXT("EquippedWeapon")) : FFormKey();
		return B(!Weapon.IsNull() && GetListContents(C.Param1Form).Contains(Weapon));
	}
	case 214: case 699:                                                                   // HasMagicEffect(effect), HasMagicEffectKeyword(keyword)
	{
		for (const FActiveEffect& E : ActiveEffects)
		{
			if (E.Target != Subject) continue;
			if (C.Function == 214 && E.Effect == C.Param1Form) return 1.f;
			FRecordData R;
			if (C.Function == 699 && ReadRecord(E.Effect, R) && ListHas(R, Tag("KWDA"), C.Param1Form)) return 1.f;
		}
		return 0.f;
	}
	// ---- what this world doesn't have: mounts, flight, the dialogue camera, crippled limbs, commands, groups
	case 327: case 784: case 594: case 633: case 779: case 358: case 511: case 536: case 709: case 415:
		return 0.f;
	case 749:                                                                             // ModdedItemHasKeyword(keyword): the workbench's item
		if (!ConditionItemKeywords.IsSet()) return TOptional<float>();
		return B(ConditionItemKeywords->Contains(C.Param1Form));
	case 550: return B(IsSceneActionComplete(C.Param1Form, int32(C.Param2)));             // IsSceneActionComplete(scene, action)
	case 50: { const TSet<FFormKey>* T = State->RefFlags.Find(TEXT("TalkedToPC")); return B(T && T->Contains(Subject)); } // GetTalkedToPC
	case 157:                                                                             // GetOpenState: 1 open, 3 closed (0 not a door)
	{
		// (Anything but a door: none. Loot Detector's Doors collection took in every reference near the player.)
		if (IsPlayerReference(Subject) || (Base.IsNull() ? false : FormType(Base) != Tag("DOOR"))) return 0.f;
		const ACECellActor* Cell = FindCellActor(Subject);
		const TOptional<bool> Open = Cell ? Cell->IsDoorOpen(Subject) : TOptional<bool>();
		if (!Open.IsSet()) return TOptional<float>();
		return Open.GetValue() ? 1.f : 3.f;
	}
	case 255: return 1.f;                                                                 // GetOffersServicesNow (vendors trade any hour)
	case 391: return B(IsFirstPerson && IsFirstPerson());                                 // IsPC1stPerson
	case 544: case 644:                                                                   // GetSpeechChallengeSuccessLevel, GetInfoChallangeSuccess
	{
		// The player's last speech challenge (with this speaker, in this conversation): 1 passed, 0 not (none yet: 0).
		const int32* R = SpeechChallengeResults.Find(Subject);
		if (!R) R = SpeechChallengeResults.Find(ActingPlayer());
		return R ? float(*R) : 0.f;
	}
	case 543: return B(Quests && Quests->IsCompleted(C.Param1Form));                      // GetQuestCompleted
	case 353:                                                                             // IsActor
	{
		if (IsPlayerReference(Subject)) return 1.f;
		const uint32 T = FormType(Base);
		return B(T == Tag("NPC_") || T == Tag("LVLN") || State->Created.Contains(Subject) && FormType(State->Created[Subject]) == Tag("NPC_"));
	}
	case 432:                                                                             // GetIsObjectType(form type code)
	{
		static const TMap<uint32, const char*> Types = { { 0, "ACTI" }, { 1, "ARMO" }, { 2, "BOOK" }, { 3, "CONT" }, { 4, "DOOR" }, { 5, "INGR" }, { 6, "LIGH" },
			{ 7, "MISC" }, { 8, "STAT" }, { 9, "GRAS" }, { 10, "TREE" }, { 12, "WEAP" }, { 13, "NPC_" }, { 14, "LVLN" }, { 15, "SPEL" }, { 16, "ENCH" }, { 17, "ALCH" },
			{ 18, "LVLI" }, { 19, "KEYM" }, { 20, "AMMO" }, { 21, "FLOR" }, { 22, "FURN" }, { 23, "SOUN" }, { 28, "ANIO" }, { 30, "IDLM" }, { 32, "PROJ" }, { 33, "TACT" },
			{ 34, "EXPL" }, { 38, "FLST" }, { 39, "PERK" }, { 42, "MSTT" }, { 46, "QUST" }, { 47, "PACK" }, { 50, "RACE" }, { 53, "FACT" }, { 54, "NOTE" },
			{ 71, "LCTN" }, { 84, "ARTO" }, { 103, "PKIN" }, { 109, "CMPO" }, { 110, "OMOD" }, { 116, "TERM" } };
		const char* const* Want = Types.Find(C.Param1);
		if (!Want) return TOptional<float>();
		const FFormKey Of = IsPlayerReference(Subject) ? Base : (Base.IsNull() ? Subject : Base);
		const char* W = *Want; return B(FormType(Of) == (uint32(uint8(W[0])) | (uint32(uint8(W[1])) << 8) | (uint32(uint8(W[2])) << 16) | (uint32(uint8(W[3])) << 24)));
	}
	case 444:                                                                             // GetInCurrentLocFormList(form list of locations)
	{
		FRecordData R;
		if (!ReadRecord(C.Param1Form, R)) return 0.f;
		TArray<FFormKey> Listed;
		for (int32 i = 0; i < R.Count(Tag("LNAM")); ++i) { uint32 Id = 0; if (R.Read(Tag("LNAM"), 0, Id, i) && Id) Listed.Add(R.ResolveFormId(Id)); }
		if (const TArray<FFormKey>* Added = State->ListAdded.Find(C.Param1Form)) Listed.Append(*Added);
		const FFormKey Here = LocationOf(Subject);
		for (const FFormKey& L : Listed) if (Within(Here, L)) return 1.f;
		return 0.f;
	}
	case 372:                                                                             // IsInList(form list): the subject or its base
	{
		FRecordData R;
		if (!ReadRecord(C.Param1Form, R)) return 0.f;
		return B(ListHas(R, Tag("LNAM"), Subject) || (!Base.IsNull() && ListHas(R, Tag("LNAM"), Base)) || (State->ListAdded.Contains(C.Param1Form)
			&& (State->ListAdded[C.Param1Form].Contains(Subject) || State->ListAdded[C.Param1Form].Contains(Base))));
	}
	case 84:                                                                              // GetDeadCount(actor base)
	{
		int32 Dead = 0;
		for (const FFormKey& D : State->Dead) if (RefInfo(*this, *State, D).Base == C.Param1Form || State->Created.FindRef(D) == C.Param1Form) ++Dead;
		return float(Dead);
	}
	case 362: return B(!LinkedReference(Subject, C.Param1Form).IsNull());                 // HasLinkedRef(keyword)
	case 365:                                                                             // IsChild: the race's child flag
	{
		FRecordData Npc, Race;
		uint32 Flags = 0;
		return B(ReadBase(Npc) && ReadRecord(Npc.GetFormKey(Tag("RNAM")), Race) && Race.Read(Tag("DATA"), 32, Flags) && (Flags & 0x4));
	}
	case 805: return 1.f;                                                                 // LocationAllowsReset (places reset here)
	case 797: return B(State->ClearedLocations.Contains(LocationOf(Subject)));            // GetCurrentLocationCleared
	case 250: return B(State->ClearedLocations.Contains(C.Param1Form));                   // GetLocationCleared(location)
	case 360: return B(Within(LocationOf(Subject), AliasRef(int32(C.Param1)))); // GetInCurrentLocAlias
	case 181:                                                                             // HasSameEditorLocAsRefAlias(alias, keyword)
	{
		const FFormKey Other = AliasRef(int32(C.Param1));
		const FFormKey Mine = LocationOf(Subject), Theirs = LocationOf(Other);
		return B(!Other.IsNull() && !Mine.IsNull() && Mine == Theirs);
	}
	case 161: return B(ActorForm && ActorForm(Subject, TEXT("CurrentPackage")) == C.Param1Form); // GetIsCurrentPackage
	case 590: return B(!SceneOfActor(Subject).IsNull());                                   // IsInScene
	case 32:                                                                              // GetInSameCell(reference)
	{
		const FFormKey Mine = CurrentCellOf(Subject), Theirs = CurrentCellOf(Param1);
		return B(!Mine.IsNull() && Mine == Theirs);
	}
	case 639:                                                                             // GetWithinDistance(reference, distance)
	{
		FPlacement A, P;
		if (!LocateReference(Subject, A) || !LocateReference(Param1, P)) return TOptional<float>();
		float Limit = 0.f;
		FMemory::Memcpy(&Limit, &C.Param2, 4);
		return B(FVector3f::Dist(A.Position, P.Position) <= Limit);
	}
	case 45: if (IsDetectedByOf) return B(IsDetectedByOf(Param1, Subject)); return TOptional<float>(); // GetDetected(target): subject sees it
	case 289: if (CombatStateOf) return B(CombatStateOf(Subject, nullptr) > 0); return TOptional<float>(); // IsInCombat
	case 323: if (CombatStateOf) return float(CombatStateOf(Subject, nullptr)); return TOptional<float>(); // GetCombatState
	case 237: return B(State->Ghosts.Contains(Subject));                                  // GetIsGhost
	case 133:                                                                             // SameFactionAsPC: any faction both are in
	{
		const TMap<FFormKey, int32>* Mine = State->FactionRanks.Find(Subject);
		const TMap<FFormKey, int32>* Players = State->FactionRanks.Find(ActingPlayer());
		if (!Mine || !Players) return 0.f;
		for (const TPair<FFormKey, int32>& F : *Mine) if (F.Value >= 0 && Players->Contains(F.Key) && (*Players)[F.Key] >= 0) return 1.f;
		return 0.f;
	}
	case 700: return 0.f;                                                                 // IsCommandedActor (no command mode)
	case 726: return B(Subject.IsNull() || State->Deleted.Contains(Subject));             // DoesNotExist
	case 491: return B(State->MapMarkers.Contains(Subject));                              // GetMapMarkerVisible
	case 278:                                                                             // IsOwner(actor base or faction): the subject owns Param1?
	{
		const FFormKey Owner = State->RefForms.FindOrAdd(TEXT("Owner")).FindRef(Subject);
		FRecordData R;
		const FFormKey Data = Owner.IsNull() && ReadRecord(Subject, R) ? R.GetFormKey(Tag("XOWN")) : Owner;
		// No form asked about (mods' "free to take" checks): unowned, or the player's.
		if (C.Param1Form.IsNull())
		{
			static const FName Game(TEXT("Fallout4.esm"));
			return B(Data.IsNull() || Data == FFormKey(Game, 0x7) || Data == FFormKey(Game, 0x1C21C));
		}
		return B(!Data.IsNull() && Data == C.Param1Form);
	}
	case 659:                                                                             // HasVMScript("name" in CIS1)
	{
		if (Subject.IsNull() || C.StringParam1.IsEmpty() || !EnsureVM()) return TOptional<float>();
		const TSharedRef<FScriptGameObject> Obj = GetObject(Subject);
		return B(Obj->Scripts.ContainsByPredicate([&C](const TSharedPtr<FScriptInstance>& I)
		{
			return I && I->Class && I->Class->Name.ToString().Equals(C.StringParam1, ESearchCase::IgnoreCase);
		}));
	}
	case 162: return B(ActorForm && ActorForm(Subject, TEXT("Furniture")) == Param1);    // IsCurrentFurnitureRef
	case 130: return B(State->Dead.Contains(Subject));                                    // GetDying (as dead)
	case 794:                                                                             // IsEncounterAbovePlayerLevel
	{
		const int32 Player = GetPlayerLevel ? GetPlayerLevel(PlayerReference()) : 1;
		const int32 Zone = GetContentsLevel ? GetContentsLevel(Subject, CurrentCellOf(Subject)) : 0;
		return B(Zone > Player);
	}
	case 660:                                                                             // GetVMScriptVariable(reference, "::name_var")
	{
		// CIS1 the script, CIS2 the variable (Param1 isn't a form). A placed reference has its scripts loaded or not,
		// as in the game: bind them if nothing has yet.
		const FFormKey Target = Subject;
		const FString Name = C.StringParam2.IsEmpty() ? C.StringParam1 : C.StringParam2;
		if (Target.IsNull() || Name.IsEmpty() || !EnsureVM()) return TOptional<float>();
		const TSharedRef<FScriptGameObject> Obj = GetObject(Target);
		// Without the script attached, the variable isn't there: 0 (as the game reads it).
		if (C.StringParam2.Len() && C.StringParam1.Len() && !Obj->Scripts.ContainsByPredicate([&C](const TSharedPtr<FScriptInstance>& I)
		{
			for (const FScriptClass* Cl = I ? I->Class : nullptr; Cl; Cl = Cl->Parent) if (Cl->Name.ToString().Equals(C.StringParam1, ESearchCase::IgnoreCase)) return true;
			return false;
		})) return 0.f;
		for (const TSharedPtr<FScriptInstance>& I : Obj->Scripts)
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
		return GlobalValue(Global);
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

	// From the story manager's event, no member named: the event's references (not its location or keyword), the
	// first that matches (two people talking: each part goes to the one with its voice).
	if (Alias.bFromEvent)
	{
		if (!StoryEvent) return TOptional<FFormKey>();
		TArray<FFormKey> Candidates;
		for (const TPair<uint16, FFormKey>& M : StoryEvent->Forms)
		{
			const uint32 Type = FormType(M.Value);
			if (!M.Value.IsNull() && Type != Tag("LCTN") && Type != Tag("KYWD")) Candidates.Add(M.Value);
		}
		const FFormKey Found = Pick(Candidates);
		if (UE_LOG_ACTIVE(LogCEWorld, Verbose))
		{
			FString Who;
			for (const FFormKey& C : Candidates) Who += FString::Printf(TEXT(" %s (voice %s)"), *C.ToString(), *VoiceTypeFormOf(C).ToString());
			UE_LOG(LogCEWorld, Verbose, TEXT("Quests: %s alias %d from the event:%s -> %s"), *Quest.ToString(), Alias.Id, *Who, *Found.ToString());
		}
		return Result(Found);
	}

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
		// The master's lists and each override's additions (an override that doesn't repeat them keeps them).
		const TArray<FRecordData> Versions = Data->GetDatabase().ReadAllVersions(Location);
		TArray<FLocationReference> Refs;
		for (const FRecordData& Version : Versions) CEData::DecodeLocationReferences(Version, Refs);
		TArray<FFormKey> Candidates;
		for (const FLocationReference& L : Refs) if (L.RefType == Alias.LocationRefType) Candidates.Add(L.Reference);
		// The game's map marker ref type: the location's world map marker.
		static const FFormKey MapMarkerRefType(FName(TEXT("Fallout4.esm")), 0x2271F);
		if (Alias.LocationRefType == MapMarkerRefType) Candidates.AddUnique(R.GetFormKey(Tag("MNAM")));
		FFormKey Found = Pick(Candidates);
		if (!Found.IsNull()) return Found;
		bool bAnyTyped = !Candidates.IsEmpty();
		// References carrying the type themselves (XLRT): the location's persistent and unique references, then those
		// of its cells and its child locations' cells.
		auto HasType = [&](const FFormKey& Ref) { return RefInfo(*this, *State, Ref).RefTypes.Contains(Alias.LocationRefType); };
		Candidates.Reset();
		for (const FRecordData& V : Versions)
		{
			for (const uint32 Field : { Tag("LCPR"), Tag("ACPR"), Tag("LCUN"), Tag("ACUN") })
			{
				const bool bUnique = Field == Tag("LCUN") || Field == Tag("ACUN");
				for (int32 i = 0; i < V.Count(Field); ++i)
				{
					const TConstArrayView<uint8> B = V.Get(Field, i);
					for (int32 o = 0; o + 12 <= B.Num(); o += 12)
					{
						uint32 Id = 0;
						FMemory::Memcpy(&Id, B.GetData() + o + (bUnique ? 4 : 0), 4);
						if (Id && HasType(V.ResolveFormId(Id))) Candidates.AddUnique(V.ResolveFormId(Id));
					}
				}
			}
		}
		Found = Pick(Candidates);
		if (!Found.IsNull()) return Found;
		bAnyTyped |= !Candidates.IsEmpty();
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
		// References of the type exist but none qualifies (dead, taken, conditions false): nothing, for certain.
		if (Found.IsNull() && (bAnyTyped || !Candidates.IsEmpty()) && !bAnyUnknown) return Found;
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
		// Narrowed by a base every match must be (GetIsID): its placed actors and persistent references. The game
		// searches the persistent references outside the loaded area, so none there is none.
		bool bNarrowed = false;
		for (const FCondition& C : Alias.Conditions)
		{
			if (C.Function != 72 || C.RunOn != 0 || C.IsOr() || C.Param1Form.IsNull()) continue;
			bNarrowed = true;
			Candidates.Append(PlacedActorsOf(C.Param1Form));
			EnsurePersistentIndex();
			if (const TArray<FFormKey>* Of = State->PersistentByBase.Find(C.Param1Form)) for (const FFormKey& R : *Of) Candidates.AddUnique(R);
		}
		// Else persistent references whose base has a keyword every match needs (HasKeyword: workshops, say).
		const FCondition* Keyword = Candidates.IsEmpty() ? Alias.Conditions.FindByPredicate([](const FCondition& C)
		{
			return C.RunOn == 0 && !C.IsOr() && C.Function == 560 && !C.Param1Form.IsNull();
		}) : nullptr;
		if (Keyword)
		{
			TArray<FFormKey>* With = State->PersistentByKeyword.Find(Keyword->Param1Form);
			if (!With)
			{
				EnsurePersistentIndex();
				With = &State->PersistentByKeyword.Add(Keyword->Param1Form);
				for (const TPair<FFormKey, TArray<FFormKey>>& Of : State->PersistentByBase)
				{
					if (BaseHasKeyword(*this, Of.Key, Keyword->Param1Form)) With->Append(Of.Value);
				}
			}
			Candidates.Append(*With);
			if (Alias.Flags & 0x2000)
			{
				// Closest first.
				FPlacement Player;
				if (LocateReference(ActingPlayer(), Player))
				{
					TMap<FFormKey, float> Distance;
					for (const FFormKey& Ref : Candidates)
					{
						FPlacement At;
						Distance.Add(Ref, LocateReference(Ref, At) ? FVector3f::DistSquared(At.Position, Player.Position) : TNumericLimits<float>::Max());
					}
					Candidates.StableSort([&Distance](const FFormKey& A, const FFormKey& B) { return Distance[A] < Distance[B]; });
				}
			}
		}
		if (Keyword) bNarrowed = true;
		Found = Pick(Candidates);
		if (Candidates.IsEmpty() && !bNarrowed) bAnyUnknown = true; // the rest of the world wasn't searched
	}
	return Result(Found);
}

TArray<FFormKey> UCEScriptSubsystem::LoadedAliasCandidates(const FQuestRecord::FAlias& Alias) const
{
	TArray<FFormKey> Out;
	const bool bActorsOnly = (Alias.Flags & 0x40000) != 0;
	FPlacement Player;
	const bool bPlayer = LocateReference(ActingPlayer(), Player);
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
				if (BaseHasKeyword(*this, Of.Key, Narrow->Param1Form)) Candidates.Append(Of.Value);
			}
		}
		else
		{
			// Actors only (0x40000): not every door, marker and container in the game (KZEB_TeammateScan, refilled
			// whenever a menu opens, took half a second over 140,000 of them).
			Candidates.Append((Alias.Flags & 0x40000) ? State->PersistentActors : State->PersistentReferences);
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
	TArray<bool> IsActor;
	IsActor.SetNumZeroed(State->PersistentReferences.Num());
	ParallelFor(State->PersistentReferences.Num(), [&](int32 i)
	{
		FRecordData R;
		FString E;
		if (!Data->GetDatabase().Read(State->PersistentReferences[i], R, E)) return;
		Bases[i] = R.BaseOverride.IsNull() ? R.GetFormKey(Tag("NAME")) : R.BaseOverride;
		IsActor[i] = R.Type == Tag("ACHR");
		for (int32 j = 0; j < R.Count(Tag("XLKR")); ++j)
		{
			uint32 Target = 0;
			if (R.Read(Tag("XLKR"), 4, Target, j) && Target) Links[i].Add(R.ResolveFormId(Target));
		}
	});
	for (int32 i = 0; i < Bases.Num(); ++i)
	{
		if (!Bases[i].IsNull()) State->PersistentByBase.FindOrAdd(Bases[i]).Add(State->PersistentReferences[i]);
		if (IsActor[i]) State->PersistentActors.Add(State->PersistentReferences[i]);
		for (const FFormKey& T : Links[i]) if (!T.IsNull()) State->PersistentLinkedTo.FindOrAdd(T).AddUnique(State->PersistentReferences[i]);
	}
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: indexed %d persistent references (%d actors, %d bases, %d link targets) in %.2f s"), State->PersistentReferences.Num(),
		State->PersistentActors.Num(), State->PersistentByBase.Num(), State->PersistentLinkedTo.Num(), FPlatformTime::Seconds() - Start);
}
