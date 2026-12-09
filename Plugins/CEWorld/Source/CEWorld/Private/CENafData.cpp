// SPDX-License-Identifier: MIT
#include "CEWorld/CENafData.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/DataVfs.h"
#include "HAL/CriticalSection.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"

namespace
{
	/** An XML element: its name, attributes (names as written) and children. Enough of XML for NAF's files. */
	struct FElement
	{
		FString Name;
		TArray<TPair<FString, FString>> Attributes;
		TArray<FElement> Children;

		const FString* Find(const TCHAR* Attribute) const
		{
			for (const TPair<FString, FString>& A : Attributes) if (A.Key.Equals(Attribute, ESearchCase::IgnoreCase)) return &A.Value;
			return nullptr;
		}
		FString Get(const TCHAR* Attribute, const FString& Default = FString()) const
		{
			const FString* V = Find(Attribute);
			return V ? *V : Default;
		}
		float GetFloat(const TCHAR* Attribute, float Default) const
		{
			const FString* V = Find(Attribute);
			return V && !V->IsEmpty() ? FCString::Atof(**V) : Default;
		}
		bool GetBool(const TCHAR* Attribute, bool Default) const
		{
			const FString* V = Find(Attribute);
			if (!V || V->IsEmpty()) return Default;
			return V->Equals(TEXT("true"), ESearchCase::IgnoreCase) || *V == TEXT("1");
		}
	};

	FString Unescape(FString S)
	{
		if (!S.Contains(TEXT("&"))) return S;
		S.ReplaceInline(TEXT("&lt;"), TEXT("<"));
		S.ReplaceInline(TEXT("&gt;"), TEXT(">"));
		S.ReplaceInline(TEXT("&quot;"), TEXT("\""));
		S.ReplaceInline(TEXT("&apos;"), TEXT("'"));
		S.ReplaceInline(TEXT("&amp;"), TEXT("&"));
		return S;
	}

	/**
	 * A forgiving reader: comments, declarations and text are skipped; an unclosed element closes with its parent; a
	 * stray closing tag is ignored (hand-made data files have both).
	 */
	void ParseXml(const FString& Text, FElement& Root)
	{
		TArray<FElement*> Stack{ &Root };
		const TCHAR* S = *Text;
		const int32 N = Text.Len();
		int32 i = 0;
		auto SkipTo = [&](const TCHAR* End)
		{
			const int32 At = Text.Find(End, ESearchCase::CaseSensitive, ESearchDir::FromStart, i);
			i = At == INDEX_NONE ? N : At + FCString::Strlen(End);
		};
		while (i < N)
		{
			if (S[i] != '<') { ++i; continue; }
			if (Text.Mid(i, 4) == TEXT("<!--")) { i += 4; SkipTo(TEXT("-->")); continue; }
			if (Text.Mid(i, 9) == TEXT("<![CDATA[")) { i += 9; SkipTo(TEXT("]]>")); continue; }
			if (i + 1 < N && (S[i + 1] == '?' || S[i + 1] == '!')) { SkipTo(TEXT(">")); continue; }
			if (i + 1 < N && S[i + 1] == '/')
			{
				int32 j = i + 2;
				while (j < N && S[j] != '>') ++j;
				const FString Name = Text.Mid(i + 2, j - i - 2).TrimStartAndEnd();
				i = j + 1;
				// Close up to the matching open element, if there is one.
				for (int32 k = Stack.Num() - 1; k > 0; --k)
				{
					if (Stack[k]->Name.Equals(Name, ESearchCase::IgnoreCase))
					{
						Stack.SetNum(k);
						break;
					}
				}
				continue;
			}
			// An opening tag: name, then attributes (quoted with " or '), then > or />.
			int32 j = i + 1;
			while (j < N && !FChar::IsWhitespace(S[j]) && S[j] != '>' && S[j] != '/') ++j;
			FElement E;
			E.Name = Text.Mid(i + 1, j - i - 1);
			bool bSelfClosing = false;
			while (j < N)
			{
				while (j < N && FChar::IsWhitespace(S[j])) ++j;
				if (j >= N) break;
				if (S[j] == '>') { ++j; break; }
				if (S[j] == '/') { bSelfClosing = true; ++j; continue; }
				const int32 NameStart = j;
				while (j < N && S[j] != '=' && S[j] != '>' && S[j] != '/' && !FChar::IsWhitespace(S[j])) ++j;
				const FString Key = Text.Mid(NameStart, j - NameStart);
				while (j < N && FChar::IsWhitespace(S[j])) ++j;
				FString Value;
				if (j < N && S[j] == '=')
				{
					++j;
					while (j < N && FChar::IsWhitespace(S[j])) ++j;
					if (j < N && (S[j] == '"' || S[j] == '\''))
					{
						const TCHAR Quote = S[j++];
						const int32 ValueStart = j;
						while (j < N && S[j] != Quote) ++j;
						Value = Unescape(Text.Mid(ValueStart, j - ValueStart));
						if (j < N) ++j;
					}
					else
					{
						const int32 ValueStart = j;
						while (j < N && !FChar::IsWhitespace(S[j]) && S[j] != '>' && S[j] != '/') ++j;
						Value = Unescape(Text.Mid(ValueStart, j - ValueStart));
					}
				}
				if (!Key.IsEmpty()) E.Attributes.Emplace(Key, Value);
				else if (j < N) ++j; // junk: step over it
			}
			i = j;
			FElement& Added = Stack.Last()->Children.Add_GetRef(MoveTemp(E));
			if (!bSelfClosing) Stack.Add(&Added);
		}
	}

	/** form="13746" / "0x4d1cc" with source="Fallout4.esm" (or the defaults' source). */
	FFormKey FormOf(const FElement& E, const FString& DefaultSource)
	{
		FString Form = E.Get(TEXT("form")).TrimStartAndEnd();
		const FString Source = E.Get(TEXT("source"), DefaultSource).TrimStartAndEnd();
		if (Form.IsEmpty() || Source.IsEmpty()) return FFormKey();
		if (Form.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) Form.RightChopInline(2);
		const uint32 Id = uint32(FCString::Strtoui64(*Form, nullptr, 16));
		return FFormKey(FName(*Source), Id);
	}

	/** An equipment set's condition (isFemale, skeleton; name and race conditions aren't checked) and what it does. */
	void ReadEquipmentRule(const FElement& Condition, const FString& Source, CENaf::FEquipmentSet& Set)
	{
		CENaf::FEquipmentRule Rule;
		if (const FString* F = Condition.Find(TEXT("isFemale"))) Rule.Female = F->Equals(TEXT("true"), ESearchCase::IgnoreCase) || *F == TEXT("1") ? 1 : 0;
		Rule.Skeleton = Condition.Get(TEXT("skeleton"));
		for (const FElement& C : Condition.Children)
		{
			if (C.Name.Equals(TEXT("unEquip"), ESearchCase::IgnoreCase))
			{
				const int32 Slot = CENaf::BipedSlot(C.Get(TEXT("bipedSlot")));
				if (Slot >= 0) Rule.UnEquipSlots.AddUnique(Slot);
			}
			else if (C.Name.Equals(TEXT("reEquip"), ESearchCase::IgnoreCase))
			{
				if (C.GetBool(TEXT("resetAll"), false)) Rule.bReEquipAll = true;
				const int32 Slot = CENaf::BipedSlot(C.Get(TEXT("bipedSlot")));
				if (Slot >= 0) Rule.ReEquipSlots.AddUnique(Slot);
			}
			else if (C.Name.Equals(TEXT("addEquipment"), ESearchCase::IgnoreCase))
			{
				const FFormKey K = FormOf(C, Source);
				if (!K.IsNull()) Rule.Add.Add(K);
			}
			else if (C.Name.Equals(TEXT("removeEquipment"), ESearchCase::IgnoreCase))
			{
				const FFormKey K = FormOf(C, Source);
				if (!K.IsNull()) Rule.Remove.Add(K);
			}
		}
		Set.Rules.Add(MoveTemp(Rule));
	}

	void ReadBranches(const FElement& E, int32 Parent, CENaf::FTree& Tree)
	{
		for (const FElement& C : E.Children)
		{
			if (!C.Name.Equals(TEXT("branch"), ESearchCase::IgnoreCase)) continue;
			CENaf::FBranch B;
			B.Id = C.Get(TEXT("id"));
			B.Position = C.Get(TEXT("positionID"));
			B.Time = C.GetFloat(TEXT("time"), 0.f);
			B.Parent = Parent;
			const int32 Index = Tree.Branches.Add(MoveTemp(B));
			if (Parent != INDEX_NONE) Tree.Branches[Parent].Children.Add(Index);
			ReadBranches(C, Index, Tree);
		}
	}

	bool HasTag(const TArray<FString>& Tags, const FString& Tag)
	{
		for (const FString& T : Tags) if (T.Equals(Tag, ESearchCase::IgnoreCase)) return true;
		return false;
	}
}

TArray<FString> CENaf::SplitList(const FString& Text)
{
	TArray<FString> Parts;
	Text.ParseIntoArray(Parts, TEXT(","));
	TArray<FString> Out;
	for (FString& P : Parts)
	{
		P.TrimStartAndEndInline();
		if (!P.IsEmpty()) Out.Add(P);
	}
	return Out;
}

TArray<FVector4f> CENaf::ParseOffsets(const FString& Text)
{
	TArray<FVector4f> Out;
	TArray<FString> Slots;
	Text.ParseIntoArray(Slots, TEXT(":"), false);
	for (const FString& Slot : Slots)
	{
		TArray<FString> V;
		Slot.ParseIntoArray(V, TEXT(","), false);
		FVector4f O(0.f, 0.f, 0.f, 0.f);
		for (int32 k = 0; k < FMath::Min(4, V.Num()); ++k) O[k] = FCString::Atof(*V[k].TrimStartAndEnd());
		Out.Add(O);
	}
	return Out;
}

int32 CENaf::BipedSlot(const FString& Name)
{
	static const TCHAR* Names[] = { TEXT("Hair Top"), TEXT("Hair Long"), TEXT("FaceGen Head"), TEXT("BODY"), TEXT("L Hand"), TEXT("R Hand"),
		TEXT("[U] Torso"), TEXT("[U] L Arm"), TEXT("[U] R Arm"), TEXT("[U] L Leg"), TEXT("[U] R Leg"), TEXT("[A] Torso"), TEXT("[A] L Arm"),
		TEXT("[A] R Arm"), TEXT("[A] L Leg"), TEXT("[A] R Leg"), TEXT("Headband"), TEXT("Eyes"), TEXT("Beard"), TEXT("Mouth"), TEXT("Neck"),
		TEXT("Ring"), TEXT("Scalp"), TEXT("Decapitation"), TEXT("Unnamed1"), TEXT("Unnamed2"), TEXT("Unnamed3"), TEXT("Unnamed4"),
		TEXT("Unnamed5"), TEXT("Shield"), TEXT("Pipboy"), TEXT("FX") };
	const FString Trimmed = Name.TrimStartAndEnd();
	if (Trimmed.IsNumeric())
	{
		const int32 Slot = FCString::Atoi(*Trimmed);
		return Slot >= 30 && Slot <= 61 ? Slot : -1;
	}
	for (int32 k = 0; k < UE_ARRAY_COUNT(Names); ++k) if (Trimmed.Equals(Names[k], ESearchCase::IgnoreCase)) return 30 + k;
	return -1;
}

void CENaf::FData::AddFile(const FString& Text, const FString& Name)
{
	FElement Root;
	ParseXml(Text, Root);
	++Files;
	for (const FElement& Top : Root.Children)
	{
		FString Source;
		for (const FElement& E : Top.Children)
		{
			if (E.Name.Equals(TEXT("defaults"), ESearchCase::IgnoreCase))
			{
				Source = E.Get(TEXT("source"), Source);
				continue;
			}
			const FString Id = E.Get(TEXT("id"));
			if (E.Name.Equals(TEXT("animation"), ESearchCase::IgnoreCase) && !Id.IsEmpty())
			{
				FAnimation A;
				A.Id = Id;
				A.Offsets = ParseOffsets(E.Get(TEXT("offset")));
				for (const FElement& C : E.Children)
				{
					if (!C.Name.Equals(TEXT("actor"), ESearchCase::IgnoreCase)) continue;
					FSlot S;
					S.File = C.Get(TEXT("file"));
					S.Gender = C.Get(TEXT("gender")).TrimStartAndEnd().ToUpper();
					S.Skeleton = C.Get(TEXT("skeleton"), TEXT("Human"));
					S.StartEquipmentSet = C.Get(TEXT("startEquipmentSet"));
					S.StopEquipmentSet = C.Get(TEXT("stopEquipmentSet"));
					for (const FElement& Action : C.Children)
					{
						if (Action.Name.Equals(TEXT("action"), ESearchCase::IgnoreCase)) S.Actions.Add(Action.Get(TEXT("id")));
					}
					A.Slots.Add(MoveTemp(S));
				}
				if (A.Slots.Num()) Animations.Add(Id.ToLower(), MoveTemp(A));
			}
			else if (E.Name.Equals(TEXT("animationGroup"), ESearchCase::IgnoreCase) && !Id.IsEmpty())
			{
				FAnimationGroup G;
				G.Id = Id;
				G.bSequential = E.GetBool(TEXT("sequential"), true);
				for (const FElement& C : E.Children)
				{
					if (!C.Name.Equals(TEXT("stage"), ESearchCase::IgnoreCase)) continue;
					FStage S;
					S.Animation = C.Get(TEXT("animation"));
					S.Weight = C.GetFloat(TEXT("weight"), 1.f);
					S.Loops = FMath::Max(0, int32(C.GetFloat(TEXT("loops"), 0.f)));
					if (!S.Animation.IsEmpty()) G.Stages.Add(MoveTemp(S));
				}
				if (G.Stages.Num()) Groups.Add(Id.ToLower(), MoveTemp(G));
			}
			else if (E.Name.Equals(TEXT("tree"), ESearchCase::IgnoreCase) && !Id.IsEmpty())
			{
				FTree T;
				T.Id = Id;
				T.bStrictExiting = E.GetBool(TEXT("strictExiting"), false);
				ReadBranches(E, INDEX_NONE, T);
				if (T.Branches.Num()) Trees.Add(Id.ToLower(), MoveTemp(T));
			}
			else if (E.Name.Equals(TEXT("position"), ESearchCase::IgnoreCase) && !Id.IsEmpty())
			{
				FPosition P;
				P.Id = Id;
				P.Animation = E.Get(TEXT("animation"));
				P.AnimationGroup = E.Get(TEXT("animationGroup"));
				P.Tree = E.Get(TEXT("positionTree"));
				P.Tags = SplitList(E.Get(TEXT("tags")));
				P.Location = E.Get(TEXT("location")).TrimStartAndEnd();
				P.bHidden = E.GetBool(TEXT("isHidden"), false);
				P.StartMorphSet = E.Get(TEXT("startMorphSet"));
				P.StopMorphSet = E.Get(TEXT("stopMorphSet"));
				P.StartEquipmentSet = E.Get(TEXT("startEquipmentSet"));
				P.StopEquipmentSet = E.Get(TEXT("stopEquipmentSet"));
				P.Offsets = ParseOffsets(E.Get(TEXT("offset")));
				Positions.Add(Id.ToLower(), MoveTemp(P));
			}
			else if (E.Name.Equals(TEXT("race"), ESearchCase::IgnoreCase))
			{
				FRace R;
				R.Race = FormOf(E, Source);
				R.Skeleton = E.Get(TEXT("skeleton"));
				R.StartEvent = E.Get(TEXT("startEvent"));
				R.StopEvent = E.Get(TEXT("stopEvent"));
				R.Graph = E.Get(TEXT("graph"), E.Get(TEXT("grpah"))); // a known misspelling in the data
				R.bRequiresReset = E.GetBool(TEXT("requiresReset"), false);
				if (!R.Race.IsNull() && !R.Skeleton.IsEmpty()) Races.Add(R.Race, MoveTemp(R));
			}
			else if (E.Name.Equals(TEXT("group"), ESearchCase::IgnoreCase) && !Id.IsEmpty())
			{
				FFurnitureGroup G;
				G.Id = Id;
				for (const FElement& C : E.Children)
				{
					const FFormKey K = FormOf(C, Source);
					if (!K.IsNull()) G.Forms.Add(K);
				}
				FFurnitureGroup& Existing = Furniture.FindOrAdd(Id.ToLower());
				if (Existing.Id.IsEmpty()) Existing.Id = Id;
				Existing.Forms.Append(G.Forms);
			}
			else if (E.Name.Equals(TEXT("action"), ESearchCase::IgnoreCase) && !Id.IsEmpty())
			{
				FAction Action;
				Action.Id = Id;
				for (const FElement& C : E.Children)
				{
					if (!C.Name.Equals(TEXT("self"), ESearchCase::IgnoreCase)) continue;
					Action.MfgSet = C.Get(TEXT("mfgSet"));
					Action.StartEquipmentSet = C.Get(TEXT("startEquipmentSet"));
					Action.StopEquipmentSet = C.Get(TEXT("stopEquipmentSet"));
				}
				Actions.Add(Id.ToLower(), MoveTemp(Action));
			}
			else if (E.Name.Equals(TEXT("mfgSet"), ESearchCase::IgnoreCase) && !Id.IsEmpty())
			{
				FMfgSet Set;
				Set.Id = Id;
				for (const FElement& C : E.Children)
				{
					if (!C.Name.Equals(TEXT("setting"), ESearchCase::IgnoreCase)) continue;
					const int32 Morph = int32(C.GetFloat(TEXT("morphID"), -1.f));
					const float Intensity = C.GetFloat(TEXT("intensity"), 0.f);
					if (Morph >= 0) Set.Settings.Emplace(Morph, uint8(FMath::Clamp(FMath::RoundToInt(Intensity), 0, 100)));
				}
				MfgSets.Add(Id.ToLower(), MoveTemp(Set));
			}
			else if (E.Name.Equals(TEXT("equipmentSet"), ESearchCase::IgnoreCase) && !Id.IsEmpty())
			{
				FEquipmentSet Set;
				Set.Id = Id;
				for (const FElement& C : E.Children)
				{
					if (C.Name.Equals(TEXT("condition"), ESearchCase::IgnoreCase)) ReadEquipmentRule(C, Source, Set);
				}
				EquipmentSets.Add(Id.ToLower(), MoveTemp(Set));
			}
			else if (E.Name.Equals(TEXT("condition"), ESearchCase::IgnoreCase))
			{
				// Protected equipment: keywords that keep an item on through undressing.
				for (const FElement& C : E.Children)
				{
					if (!C.Name.Equals(TEXT("protectKeyword"), ESearchCase::IgnoreCase)) continue;
					const FFormKey K = FormOf(C, Source);
					if (!K.IsNull()) ProtectedKeywords.AddUnique(K);
				}
			}
		}
	}
}

FString CENaf::FData::SkeletonOf(const FFormKey& Race) const
{
	const FRace* R = Races.Find(Race);
	return R ? R->Skeleton : FString(TEXT("Human"));
}

const CENaf::FAnimation* CENaf::FData::FirstAnimation(const FPosition& Position) const
{
	if (!Position.Animation.IsEmpty()) return Animations.Find(Position.Animation.ToLower());
	if (!Position.AnimationGroup.IsEmpty())
	{
		const FAnimationGroup* G = Groups.Find(Position.AnimationGroup.ToLower());
		return G && G->Stages.Num() ? Animations.Find(G->Stages[0].Animation.ToLower()) : nullptr;
	}
	if (!Position.Tree.IsEmpty())
	{
		const FTree* T = Trees.Find(Position.Tree.ToLower());
		const FPosition* Root = T && T->Branches.Num() ? Positions.Find(T->Branches[0].Position.ToLower()) : nullptr;
		return Root && Root != &Position && Root->Tree.IsEmpty() ? FirstAnimation(*Root) : nullptr;
	}
	return nullptr;
}

bool CENaf::FData::FitActors(const FAnimation& Animation, TConstArrayView<FActorTraits> Actors, bool bStrictGender, TArray<int32>& OutOrder)
{
	const int32 N = Animation.Slots.Num();
	if (N != Actors.Num() || N == 0 || N > 8) return false;
	OutOrder.Init(INDEX_NONE, N);
	TArray<bool> Used;
	Used.Init(false, N);
	// Slots in order, each taking the first unused actor that fits (backtracking: a few actors at most).
	TFunction<bool(int32)> Fill = [&](int32 Slot) -> bool
	{
		if (Slot == N) return true;
		const FSlot& S = Animation.Slots[Slot];
		for (int32 a = 0; a < N; ++a)
		{
			if (Used[a]) continue;
			const FActorTraits& T = Actors[a];
			if (!S.Skeleton.Equals(T.Skeleton, ESearchCase::IgnoreCase)) continue;
			if (bStrictGender && S.Skeleton.Equals(TEXT("Human"), ESearchCase::IgnoreCase))
			{
				if (S.Gender == TEXT("F") && !T.bFemale) continue;
				if (S.Gender == TEXT("M") && T.bFemale) continue;
			}
			Used[a] = true;
			OutOrder[Slot] = a;
			if (Fill(Slot + 1)) return true;
			Used[a] = false;
		}
		return false;
	};
	return Fill(0);
}

TArray<CENaf::FData::FMatch> CENaf::FData::FindPositions(TConstArrayView<FActorTraits> Actors, const FQuery& Query) const
{
	TArray<FMatch> Out;
	const TArray<FString> Include = SplitList(Query.IncludeTags), Exclude = SplitList(Query.ExcludeTags), Require = SplitList(Query.RequireTags);
	auto Consider = [&](const FPosition& P, bool bNamed)
	{
		if (!bNamed)
		{
			if (P.bHidden) return;
			if (Include.Num() && !Include.ContainsByPredicate([&](const FString& T) { return HasTag(P.Tags, T); })) return;
			if (Exclude.ContainsByPredicate([&](const FString& T) { return HasTag(P.Tags, T); })) return;
			for (const FString& T : Require) if (!HasTag(P.Tags, T)) return;
			// Furniture: with a furniture, only positions made for its group; without one, only positions made for none.
			if (P.Location.IsEmpty() != Query.Furniture.IsNull()) return;
			if (!Query.Furniture.IsNull())
			{
				bool bFits = false;
				for (const FString& L : SplitList(P.Location))
				{
					const FFurnitureGroup* G = Furniture.Find(L.ToLower());
					if (G && G->Forms.Contains(Query.Furniture)) { bFits = true; break; }
				}
				if (!bFits) return;
			}
		}
		const FAnimation* A = FirstAnimation(P);
		FMatch M;
		M.Position = &P;
		if (A && (FitActors(*A, Actors, true, M.Order) || (bNamed && FitActors(*A, Actors, false, M.Order)))) Out.Add(MoveTemp(M));
	};
	if (!Query.Position.IsEmpty())
	{
		if (const FPosition* P = Positions.Find(Query.Position.ToLower())) Consider(*P, true);
		return Out;
	}
	for (const TPair<FString, FPosition>& P : Positions) Consider(P.Value, false);
	Out.Sort([](const FMatch& A, const FMatch& B) { return A.Position->Id < B.Position->Id; });
	return Out;
}

TSharedRef<const CENaf::FData> CENaf::LoadData(const FCEGameData& GameData)
{
	static FCriticalSection Lock;
	static TMap<const FCEGameData*, TSharedRef<const FData>> ByData;
	FScopeLock Guard(&Lock);
	if (const TSharedRef<const FData>* Found = ByData.Find(&GameData)) return *Found;
	TSharedRef<FData> Data = MakeShared<FData>();
	const FDataVfs& Vfs = GameData.GetVfs();
	TArray<FString> Paths = Vfs.FindPaths(TEXT("naf/"), TEXT(".xml"));
	Paths.Sort(); // the same order every run; NAF's own load priority isn't modelled
	for (const FString& Path : Paths)
	{
		if (Path.Mid(4).Contains(TEXT("/"))) continue; // Data/NAF/ itself, not its subfolders
		TArray64<uint8> Bytes;
		FString Error, Text;
		if (!Vfs.ReadFile(Path, Bytes, Error)) continue;
		FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
		Data->AddFile(Text, Path);
	}
	UE_LOG(LogCEWorld, Log, TEXT("NAF: %d files: %d positions, %d animations, %d groups, %d trees, %d races, %d furniture groups, %d equipment sets, %d actions, %d face sets"),
		Data->Files, Data->Positions.Num(), Data->Animations.Num(), Data->Groups.Num(), Data->Trees.Num(), Data->Races.Num(), Data->Furniture.Num(), Data->EquipmentSets.Num(),
		Data->Actions.Num(), Data->MfgSets.Num());
	ByData.Add(&GameData, Data);
	return Data;
}

const CENaf::FMfgSet* CENaf::FData::SlotFace(const FSlot& Slot) const
{
	for (const FString& Id : Slot.Actions)
	{
		const FAction* Action = Actions.Find(Id.ToLower());
		if (const FMfgSet* Set = Action && !Action->MfgSet.IsEmpty() ? MfgSets.Find(Action->MfgSet.ToLower()) : nullptr) return Set;
	}
	return nullptr;
}
