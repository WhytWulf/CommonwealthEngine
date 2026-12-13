// SPDX-License-Identifier: MIT
#include "CEWorld/CEActorBehavior.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
#include "CEData/RenderRecords.h"
#include "Algo/AllOf.h"
#include "HAL/CriticalSection.h"
#include "Misc/ScopeLock.h"

namespace
{
	FString DataFolder(const FString& Path)
	{
		FString Out = CEData::MeshDataPath(Path);
		if (!Out.EndsWith(TEXT("/"))) Out += TEXT("/");
		return Out;
	}

	/**
	 * Additive subgraph races by the race they add to (their SADD): mods give a race new weapon animations this way
	 * without editing it (Combined Arms' HumanRaceSubgraphDataAdditiveAKM adds to HumanRaceSubGraphData). Once per
	 * load order.
	 */
	const TArray<FFormKey>& AdditiveRacesFor(const FFormDatabase& Db, const FFormKey& Target)
	{
		static FCriticalSection Lock;
		static TMap<const FFormDatabase*, TMap<FFormKey, TArray<FFormKey>>> ByDatabase;
		FScopeLock Guard(&Lock);
		TMap<FFormKey, TArray<FFormKey>>* Index = ByDatabase.Find(&Db);
		if (!Index)
		{
			Index = &ByDatabase.Add(&Db);
			int32 Count = 0;
			for (const FFormKey& Race : Db.GetFormsOfType(CEData::MakeTag("RACE")))
			{
				FRecordData Record;
				FString Error;
				if (!Db.Read(Race, Record, Error)) continue;
				const FFormKey Adds = Record.GetFormKey(CEData::MakeTag("SADD"));
				if (Adds.IsNull()) continue;
				Index->FindOrAdd(Adds).Add(Race);
				++Count;
			}
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour: %d additive subgraph races"), Count);
		}
		static const TArray<FFormKey> None;
		const TArray<FFormKey>* Found = Index->Find(Target);
		return Found ? *Found : None;
	}

	/** A race's behaviour as ResolveBehavior needs it: its projects and every subgraph it and its additive races give
	 *  (decoding a human race's hundreds of subgraphs took 30 ms, for each actor built). */
	struct FRaceGraphs
	{
		bool bRead = false;
		FString EditorId, MaleGraph, FemaleGraph;
		TArray<FRaceSubgraph> Subgraphs;
	};

	TSharedRef<const FRaceGraphs> RaceGraphsOf(const FFormDatabase& Db, const FFormKey& BodyRace)
	{
		static FCriticalSection Lock;
		static TMap<const FFormDatabase*, TMap<FFormKey, TSharedRef<const FRaceGraphs>>> ByDatabase;
		{
			FScopeLock Guard(&Lock);
			if (const TSharedRef<const FRaceGraphs>* Found = ByDatabase.FindOrAdd(&Db).Find(BodyRace)) return *Found;
		}
		auto ReadRace = [&](const FFormKey& Key, FRaceInfo& Race)
		{
			FRecordData Record;
			FString Error;
			return !Key.IsNull() && Db.Read(Key, Record, Error) && CEData::DecodeRace(Record, Race);
		};
		TSharedRef<FRaceGraphs> Out = MakeShared<FRaceGraphs>();
		FRaceInfo Race;
		if (ReadRace(BodyRace, Race))
		{
			Out->bRead = true;
			Out->EditorId = Race.EditorId;
			Out->MaleGraph = Race.MaleBehaviorGraph;
			Out->FemaleGraph = Race.FemaleBehaviorGraph;
			FRaceInfo Template;
			Out->Subgraphs = !Race.SubgraphTemplateRace.IsNull() && ReadRace(Race.SubgraphTemplateRace, Template) ? Template.Subgraphs : Race.Subgraphs;
			// Then what additive races add to the race holding them (the template, else the race itself).
			const FFormKey Holder = !Race.SubgraphTemplateRace.IsNull() ? Race.SubgraphTemplateRace : BodyRace;
			for (const FFormKey& AdditiveKey : AdditiveRacesFor(Db, Holder))
			{
				FRaceInfo Additive;
				if (ReadRace(AdditiveKey, Additive)) Out->Subgraphs.Append(Additive.Subgraphs);
			}
		}
		FScopeLock Guard(&Lock);
		return ByDatabase.FindOrAdd(&Db).Add(BodyRace, Out);
	}

	/** Keywords' editor ids, as subgraphs ask for them. */
	FString KeywordNameOf(const FFormDatabase& Db, const FFormKey& Key)
	{
		static FCriticalSection Lock;
		static TMap<const FFormDatabase*, TMap<FFormKey, FString>> ByDatabase;
		{
			FScopeLock Guard(&Lock);
			if (const FString* Found = ByDatabase.FindOrAdd(&Db).Find(Key)) return *Found;
		}
		FRecordData Record;
		FString Error;
		const FString Name = Db.Read(Key, Record, Error) ? Record.GetString(CEData::MakeTag("EDID")) : FString();
		FScopeLock Guard(&Lock);
		ByDatabase.FindOrAdd(&Db).Add(Key, Name);
		return Name;
	}

	FString Normalise(FString Path)
	{
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		Path.ToLowerInline();
		FPaths::CollapseRelativeDirectories(Path);
		return Path;
	}
}

bool CEWorld::ResolveBehavior(const FCEGameData& Data, const FCEAppearance& Appearance, const TArray<FString>& ActorKeywords,
	const TArray<FString>& TargetKeywords, FRaceSubgraph::ERole Role, bool bFirstPerson, FCEActorBehavior& Out, FString& OutError)
{
	Out = FCEActorBehavior();
	const FFormDatabase& Db = Data.GetDatabase();
	// In power armour, the frame's race's graphs (BodyRaceOf).
	const FFormKey BodyRace = BodyRaceOf(Data, Appearance);
	const TSharedRef<const FRaceGraphs> RaceGraphs = BodyRace.IsNull() ? MakeShared<FRaceGraphs>() : RaceGraphsOf(Db, BodyRace);
	const FRaceGraphs& Race = *RaceGraphs;
	if (!Race.bRead)
	{
		OutError = TEXT("race can't be read");
		return false;
	}
	const FString& Project = Appearance.bFemale && !Race.FemaleGraph.IsEmpty() ? Race.FemaleGraph : Race.MaleGraph;
	if (Project.IsEmpty())
	{
		OutError = FString::Printf(TEXT("race %s has no behaviour project"), *Race.EditorId);
		return false;
	}
	Out.Project = CEData::MeshDataPath(Project);
	Out.ProjectFolder = FPaths::GetPath(Out.Project) + TEXT("/");

	const TArray<FRaceSubgraph>& Subgraphs = Race.Subgraphs;
	TMap<FFormKey, FString> KeywordNames;
	auto KeywordName = [&](const FFormKey& Key) -> const FString&
	{
		if (const FString* Found = KeywordNames.Find(Key)) return *Found;
		return KeywordNames.Add(Key, KeywordNameOf(Db, Key));
	};
	auto Has = [&](const TArray<FFormKey>& Needed, const TArray<FString>& Own)
	{
		return Algo::AllOf(Needed, [&](const FFormKey& K)
		{
			const FString& Name = KeywordName(K);
			return Own.ContainsByPredicate([&](const FString& Keyword) { return Keyword.Equals(Name, ESearchCase::IgnoreCase); });
		});
	};
	auto HasRole = [&](FRaceSubgraph::ERole R)
	{
		return Subgraphs.ContainsByPredicate([&](const FRaceSubgraph& S) { return S.Role == R && S.bFirstPerson == bFirstPerson && !S.BehaviorGraph.IsEmpty(); });
	};
	// Creatures with no movement-type subgraph (radroaches) keep their whole behaviour, at rest and fighting, in the
	// weapon role's graph ("RadroachSharedCoreWrappingBehavior"): without it the root graph holds its bind pose.
	if (Role == FRaceSubgraph::ERole::MT && !HasRole(Role) && HasRole(FRaceSubgraph::ERole::Weapon))
	{
		Role = FRaceSubgraph::ERole::Weapon;
	}
	// Others (brahmin, dogs, deathclaws...) have no subgraphs: their project's root graph is the whole behaviour, with
	// clips in the project's own folders.
	if (!HasRole(Role))
	{
		UE_LOG(LogCEWorld, Verbose, TEXT("Behaviour: race %s has %d subgraphs, none for role %d: its project's root graph alone"), *Race.EditorId, Subgraphs.Num(), int32(Role));
		return true;
	}
	const FRaceSubgraph* Best = nullptr;
	for (const FRaceSubgraph& S : Subgraphs)
	{
		if (S.Role != Role || S.bFirstPerson != bFirstPerson || S.BehaviorGraph.IsEmpty()) continue;
		if (!Has(S.ActorKeywords, ActorKeywords) || !Has(S.TargetKeywords, TargetKeywords)) continue;
		const int32 Score = S.ActorKeywords.Num() + S.TargetKeywords.Num();
		const int32 BestScore = Best ? Best->ActorKeywords.Num() + Best->TargetKeywords.Num() : -1;
		// Movement types are listed general to specific ({Female}, an archetype and Female, then flavors such as
		// AnimFlavorHoldingBaby and Female): of two as specific, the later one (the spouse carrying Shaun, MQ101).
		if (!Best || Score > BestScore || (Score == BestScore && Role == FRaceSubgraph::ERole::MT)) Best = &S;
	}
	// A weapon none is made for (a mod's gun its race edits only gave third-person animations): the nearest, the one sharing
	// the most of its keywords and missing the fewest (a pistol grip's arms, not fists).
	// (The catch-all with no keywords - fists' melee graph - doesn't count as made for it.)
	const bool bUnarmed = TargetKeywords.ContainsByPredicate([](const FString& K) { return K.Equals(TEXT("WeaponTypeUnarmed"), ESearchCase::IgnoreCase); });
	if ((!Best || Best->TargetKeywords.IsEmpty()) && Role == FRaceSubgraph::ERole::Weapon && TargetKeywords.Num() && !bUnarmed)
	{
		const FRaceSubgraph* CatchAll = Best;
		Best = nullptr;
		int32 BestShared = 0, BestMissing = 0;
		for (const FRaceSubgraph& S : Subgraphs)
		{
			if (S.Role != Role || S.bFirstPerson != bFirstPerson || S.BehaviorGraph.IsEmpty() || !Has(S.ActorKeywords, ActorKeywords)) continue;
			int32 Shared = 0;
			for (const FFormKey& K : S.TargetKeywords) Shared += Has({ K }, TargetKeywords) ? 1 : 0;
			const int32 Missing = S.TargetKeywords.Num() - Shared;
			if (Shared > BestShared || (Shared == BestShared && Shared > 0 && Missing < BestMissing))
			{
				Best = &S;
				BestShared = Shared;
				BestMissing = Missing;
			}
		}
		if (Best)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Behaviour: race %s: nearest %s-person subgraph %s (%d keywords shared, %d missing)"), *Race.EditorId,
				bFirstPerson ? TEXT("1st") : TEXT("3rd"), *Best->BehaviorGraph, BestShared, BestMissing);
		}
		else
		{
			Best = CatchAll;
		}
	}
	if (!Best)
	{
		OutError = FString::Printf(TEXT("race %s has no subgraph for role %d (%s person)"), *Race.EditorId, int32(Role), bFirstPerson ? TEXT("1st") : TEXT("3rd"));
		return false;
	}
	Out.Subgraph = CEData::MeshDataPath(Best->BehaviorGraph);
	for (const FString& Folder : Best->AnimationPaths) Out.AnimationFolders.Add(DataFolder(Folder));
	return true;
}

TArray<FString> CEWorld::ResolveIdleAnimation(const FString& AnimationFile, const TArray<FString>& SubgraphFolders,
	TFunctionRef<TArray<FString>(const FString& Prefix, const FString& Suffix)> Find, TFunctionRef<bool(const FString&)> Exists)
{
	const FString Path = Normalise(AnimationFile);
	const FString Variable = TEXT("$(subgraph)/");
	const int32 At = Path.Find(Variable);
	TArray<FString> Candidates;
	if (At == INDEX_NONE) Candidates.Add(Path);
	else
	{
		const FString Rest = Path.Mid(At + Variable.Len());
		for (const FString& Folder : SubgraphFolders) Candidates.Add(Normalise(Folder) + (Normalise(Folder).EndsWith(TEXT("/")) ? TEXT("") : TEXT("/")) + Rest);
	}
	for (const FString& Candidate : Candidates)
	{
		TArray<FString> Out;
		const int32 Star = Candidate.Find(TEXT("*"));
		if (Star == INDEX_NONE)
		{
			if (Exists(Candidate)) Out.Add(Candidate);
		}
		else
		{
			const int32 LastStar = Candidate.Find(TEXT("*"), ESearchCase::IgnoreCase, ESearchDir::FromEnd);
			for (const FString& Found : Find(Candidate.Left(Star), Candidate.Mid(LastStar + 1)))
			{
				if (Found.MatchesWildcard(Candidate)) Out.Add(Found);
			}
		}
		if (Out.Num())
		{
			Out.Sort();
			return Out;
		}
	}
	return {};
}

FString CEWorld::ResolveClip(const FString& ClipName, const FString& ProjectFolder, const TArray<FString>& Folders, TFunctionRef<bool(const FString&)> Exists)
{
	const FString File = FPaths::GetBaseFilename(Normalise(ClipName)) + TEXT(".hkx");
	for (const FString& Folder : Folders)
	{
		const FString Candidate = Folder + File;
		if (Exists(Candidate)) return Candidate;
	}
	FString Folder = Normalise(ProjectFolder);
	if (!Folder.IsEmpty() && !Folder.EndsWith(TEXT("/"))) Folder += TEXT("/");
	const FString Literal = Normalise(FPaths::ChangeExtension(Folder + ClipName, TEXT("hkx")));
	return Exists(Literal) ? Literal : FString();
}
