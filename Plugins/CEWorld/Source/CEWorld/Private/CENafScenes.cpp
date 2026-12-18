// SPDX-License-Identifier: MIT
#include "CEWorld/CENafScenes.h"
#include "CEWorld/CEWorldLog.h"

namespace
{
	/** NAF clip paths are written from Meshes/ ("Actors\Character\Animations\x.hkx"); data paths are lower case with /. */
	FString ClipPath(const FString& File)
	{
		FString P = File.Replace(TEXT("\\"), TEXT("/")).ToLower();
		while (P.StartsWith(TEXT("/"))) P.RightChopInline(1);
		if (P.StartsWith(TEXT("data/"))) P.RightChopInline(5);
		if (!P.StartsWith(TEXT("meshes/"))) P = TEXT("meshes/") + P;
		return P;
	}
}

uint32 FCENafScenes::SceneOf(const FFormKey& Actor) const
{
	for (const TPair<uint32, FScene>& S : Scenes) if (S.Value.Actors.Contains(Actor)) return S.Key;
	return 0;
}

FString FCENafScenes::Validate(TConstArrayView<FFormKey> Actors, const FSettings& Settings, TArray<CENaf::FData::FMatch>* OutMatches) const
{
	if (!Data) return TEXT("NAF data isn't loaded.");
	if (Actors.Num() == 0) return TEXT("No actors were provided.");
	TArray<CENaf::FActorTraits> Traits;
	for (int32 i = 0; i < Actors.Num(); ++i)
	{
		const FFormKey& A = Actors[i];
		for (int32 j = 0; j < i; ++j) if (Actors[j] == A) return TEXT("The same actor was provided more than once.");
		FActor Info;
		if (A.IsNull() || !Host.Describe || !Host.Describe(A, Info)) return FString::Printf(TEXT("Actor %s isn't loaded."), *A.ToString());
		if (Info.bDead) return FString::Printf(TEXT("Actor %s is dead."), *A.ToString());
		if (Info.bInCombat && !Settings.bIgnoreCombat) return FString::Printf(TEXT("Actor %s is in combat."), *A.ToString());
		if (SceneOf(A)) return FString::Printf(TEXT("Actor %s is already in a scene."), *A.ToString());
		CENaf::FActorTraits T;
		T.bFemale = Info.bFemale;
		T.Skeleton = Data->SkeletonOf(Info.Race);
		Traits.Add(T);
	}
	CENaf::FQuery Query = Settings.Query;
	FVector3f Where;
	float Heading;
	FFormKey Base;
	if (!Settings.PositionReference.IsNull() && Host.Placement && Host.Placement(Settings.PositionReference, Where, Heading, Base)) Query.Furniture = Base;
	// Positions whose first animation names a clip that isn't in the data are left out: mods' data can give a slot the
	// wrong skeleton (CreaturePack's Alienstage01 has an alien's clip for a "Bloatfly" slot), and such a scene has its
	// creature stand still while the other actors play their parts around it.
	auto Playable = [this](TArray<CENaf::FData::FMatch>& Found)
	{
		if (!Host.ClipExists) return;
		Found.RemoveAll([this](const CENaf::FData::FMatch& M)
		{
			const CENaf::FAnimation* A = Data->FirstAnimation(*M.Position);
			if (!A) return false;
			for (const CENaf::FSlot& S : A->Slots)
			{
				if (!Host.ClipExists(ClipPath(S.File)))
				{
					UE_LOG(LogCEWorld, Verbose, TEXT("NAF: position %s left out: clip %s isn't in the data"), *M.Position->Id, *S.File);
					return true;
				}
			}
			return false;
		});
	};
	TArray<CENaf::FData::FMatch> Matches = Data->FindPositions(Traits, Query);
	Playable(Matches);
	// A reference that's no furniture of any position's (a marker): positions made for no furniture.
	if (Matches.Num() == 0 && !Query.Furniture.IsNull() && Query.Position.IsEmpty())
	{
		Query.Furniture = FFormKey();
		Matches = Data->FindPositions(Traits, Query);
		Playable(Matches);
	}
	if (Matches.Num() == 0)
	{
		return Settings.Query.Position.IsEmpty() ? FString(TEXT("No positions fit the actors and tags."))
			: FString::Printf(TEXT("Position %s doesn't exist or doesn't fit the actors."), *Settings.Query.Position);
	}
	if (OutMatches) *OutMatches = MoveTemp(Matches);
	return FString();
}

FCENafScenes::FResult FCENafScenes::Start(TConstArrayView<FFormKey> Actors, const FSettings& Settings, double Now, FRandomStream& Random)
{
	FResult R;
	TArray<CENaf::FData::FMatch> Matches;
	R.Error = Validate(Actors, Settings, &Matches);
	if (!R.Error.IsEmpty())
	{
		UE_LOG(LogCEWorld, Log, TEXT("NAF: scene not started: %s"), *R.Error);
		return R;
	}
	const CENaf::FData::FMatch& Match = Matches[Random.RandHelper(Matches.Num())];
	FScene Scene;
	Scene.Id = NextId++;
	Scene.Actors = TArray<FFormKey>(Actors.GetData(), Actors.Num());
	Scene.Order = Match.Order;
	Scene.StartedAt = Now;
	Scene.Duration = Settings.Duration == 0.f ? DefaultDuration : Settings.Duration;
	Scene.EndsAt = Scene.Duration > 0.f ? Now + Scene.Duration : -1.0;
	FFormKey Base;
	if (!Settings.PositionReference.IsNull() && Host.Placement && Host.Placement(Settings.PositionReference, Scene.Place, Scene.Heading, Base))
	{
		Scene.LocationReference = Settings.PositionReference;
	}
	else
	{
		FActor First;
		Host.Describe(Actors[0], First);
		Scene.Place = First.Position;
		Scene.Heading = First.Heading;
	}
	FScene& Added = Scenes.Add(Scene.Id, MoveTemp(Scene));
	if (!EnterPosition(Added, *Match.Position, Now, false))
	{
		R.Error = FString::Printf(TEXT("Position %s has no animation that loads."), *Match.Position->Id);
		Scenes.Remove(Added.Id);
		return R;
	}
	ApplyEquipment(Added, true);
	UE_LOG(LogCEWorld, Log, TEXT("NAF: scene %u started: %s, %d actors, %s"), Added.Id, *Added.Position, Added.Actors.Num(),
		Added.Duration > 0.f ? *FString::Printf(TEXT("%.0f s"), Added.Duration) : TEXT("until stopped"));
	R.bOk = true;
	R.Scene = Added.Id;
	Emit(EEvent::Start, Added);
	return R;
}

bool FCENafScenes::EnterPosition(FScene& Scene, const CENaf::FPosition& Position, double Now, bool bFromTree)
{
	if (!bFromTree)
	{
		Scene.TreeId.Reset();
		Scene.Branch = INDEX_NONE;
	}
	Scene.GroupId.Reset();
	Scene.Stage = 0;
	Scene.StageEnds = -1.0;
	if (!Position.Tree.IsEmpty() && !bFromTree)
	{
		const CENaf::FTree* Tree = Data->Trees.Find(Position.Tree.ToLower());
		const CENaf::FPosition* Start = Tree && Tree->Branches.Num() ? Data->Positions.Find(Tree->Branches[0].Position.ToLower()) : nullptr;
		if (!Start || !Start->Tree.IsEmpty()) return false;
		Scene.TreeId = Tree->Id;
		Scene.Branch = 0;
		Scene.BranchStarted = Now;
		Scene.Position = Position.Id;
		return EnterPosition(Scene, *Start, Now, true);
	}
	if (!bFromTree) Scene.Position = Position.Id;
	if (!Position.AnimationGroup.IsEmpty())
	{
		const CENaf::FAnimationGroup* Group = Data->Groups.Find(Position.AnimationGroup.ToLower());
		if (!Group) return false;
		Scene.GroupId = Group->Id;
		return PlayAnimation(Scene, Group->Stages[0].Animation, Now, Group->Stages[0].Loops);
	}
	return PlayAnimation(Scene, Position.Animation, Now, 0);
}

bool FCENafScenes::PlayAnimation(FScene& Scene, const FString& AnimationId, double Now, int32 Loops)
{
	const CENaf::FAnimation* Animation = Data->Animations.Find(AnimationId.ToLower());
	if (!Animation || Animation->Slots.Num() != Scene.Actors.Num()) return false;
	// The stage's actors fill its slots as they did the first's when they can (stages keep who's who).
	TArray<CENaf::FActorTraits> Traits;
	for (const FFormKey& A : Scene.Actors)
	{
		FActor Info;
		Host.Describe(A, Info);
		CENaf::FActorTraits T;
		T.bFemale = Info.bFemale;
		T.Skeleton = Data->SkeletonOf(Info.Race);
		Traits.Add(T);
	}
	TArray<int32> Order;
	bool bKeep = Scene.Order.Num() == Animation->Slots.Num();
	for (int32 s = 0; bKeep && s < Animation->Slots.Num(); ++s)
	{
		bKeep = Scene.Order.IsValidIndex(s) && Traits.IsValidIndex(Scene.Order[s])
			&& Animation->Slots[s].Skeleton.Equals(Traits[Scene.Order[s]].Skeleton, ESearchCase::IgnoreCase);
	}
	if (bKeep) Order = Scene.Order;
	else if (!CENaf::FData::FitActors(*Animation, Traits, true, Order) && !CENaf::FData::FitActors(*Animation, Traits, false, Order)) return false;
	Scene.Order = Order;
	Scene.Animation = Animation->Id;
	// Each actor's face from their slot's actions (faces stay neutral otherwise).
	if (Host.ApplyFace)
	{
		for (int32 s = 0; s < Animation->Slots.Num(); ++s)
		{
			const FFormKey& Actor = Scene.Actors[Order[s]];
			if (const CENaf::FMfgSet* Face = Data->SlotFace(Animation->Slots[s]))
			{
				Host.ApplyFace(Actor, Face);
				Scene.Faces.Add(Actor);
			}
			else if (Scene.Faces.Remove(Actor))
			{
				Host.ApplyFace(Actor, nullptr);
			}
		}
	}
	Scene.AnimationStart = Now;
	const CENaf::FPosition* Position = Data->Positions.Find(Scene.Position.ToLower());
	float Longest = 0.f;
	for (int32 s = 0; s < Animation->Slots.Num(); ++s)
	{
		const CENaf::FSlot& Slot = Animation->Slots[s];
		FVector4f Offset = Animation->Offsets.IsValidIndex(s) ? Animation->Offsets[s] : FVector4f(0.f, 0.f, 0.f, 0.f);
		if (Position && Position->Offsets.IsValidIndex(s)) Offset += Position->Offsets[s];
		// Offsets are in the scene's own frame (x right, y ahead), the turn in degrees clockwise.
		const float C = FMath::Cos(Scene.Heading), S = FMath::Sin(Scene.Heading);
		FCENafPlay Play;
		Play.File = ClipPath(Slot.File);
		Play.Position = Scene.Place + FVector3f(Offset.X * C + Offset.Y * S, -Offset.X * S + Offset.Y * C, Offset.Z);
		Play.Heading = Scene.Heading + FMath::DegreesToRadians(Offset.W);
		FActor Info;
		Host.Describe(Scene.Actors[Order[s]], Info);
		const CENaf::FRace* Race = Data->Races.Find(Info.Race);
		Play.StartEvent = Race && !Race->StartEvent.IsEmpty() ? Race->StartEvent : FString(TEXT("dyn_ActivationLoop"));
		Play.StopEvent = Race && !Race->StopEvent.IsEmpty() ? Race->StopEvent : FString(TEXT("IdleForceDefaultState"));
		Play.StartTime = Now;
		Play.Speed = Scene.Speed;
		if (Host.ClipDuration) Longest = FMath::Max(Longest, Host.ClipDuration(Play.File));
		if (Host.Play) Host.Play(Scene.Actors[Order[s]], &Play);
	}
	// A stage plays its loops (at least once), then the next comes.
	Scene.StageEnds = Scene.GroupId.IsEmpty() || Longest <= 0.f ? -1.0 : Now + FMath::Max(1, Loops) * Longest / FMath::Max(Scene.Speed, 0.05f);
	return true;
}

void FCENafScenes::ApplyEquipment(const FScene& Scene, bool bStart)
{
	if (!Host.ApplyEquipmentSet) return;
	const CENaf::FPosition* Position = Data->Positions.Find(Scene.Position.ToLower());
	const CENaf::FAnimation* Animation = Data->Animations.Find(Scene.Animation.ToLower());
	for (int32 s = 0; s < Scene.Order.Num(); ++s)
	{
		const FFormKey& Actor = Scene.Actors[Scene.Order[s]];
		TArray<FString> Sets;
		if (Position) Sets.Add(bStart ? Position->StartEquipmentSet : Position->StopEquipmentSet);
		if (Animation && Animation->Slots.IsValidIndex(s))
		{
			Sets.Add(bStart ? Animation->Slots[s].StartEquipmentSet : Animation->Slots[s].StopEquipmentSet);
			// And its actions' (a tongue put in and taken out, say).
			for (const FString& ActionId : Animation->Slots[s].Actions)
			{
				if (const CENaf::FAction* Action = Data->Actions.Find(ActionId.ToLower())) Sets.Add(bStart ? Action->StartEquipmentSet : Action->StopEquipmentSet);
			}
		}
		for (const FString& Id : Sets)
		{
			if (const CENaf::FEquipmentSet* Set = Id.IsEmpty() ? nullptr : Data->EquipmentSets.Find(Id.ToLower())) Host.ApplyEquipmentSet(Actor, *Set);
		}
	}
}

void FCENafScenes::Stop(uint32 Scene, double Now)
{
	if (Scenes.Contains(Scene)) End(Scene, Now);
}

void FCENafScenes::End(uint32 Id, double Now)
{
	FScene Scene;
	if (!Scenes.RemoveAndCopyValue(Id, Scene)) return;
	ApplyEquipment(Scene, false);
	if (Host.ApplyFace) for (const FFormKey& A : Scene.Faces) Host.ApplyFace(A, nullptr);
	for (const FFormKey& A : Scene.Actors) if (Host.Play) Host.Play(A, nullptr);
	UE_LOG(LogCEWorld, Log, TEXT("NAF: scene %u ended after %.0f s"), Id, Now - Scene.StartedAt);
	Emit(EEvent::End, Scene);
}

void FCENafScenes::StopAll(double Now)
{
	TArray<uint32> Ids;
	Scenes.GetKeys(Ids);
	for (uint32 Id : Ids) End(Id, Now);
}

bool FCENafScenes::SetPosition(uint32 Id, const FString& PositionId, double Now)
{
	FScene* Scene = Scenes.Find(Id);
	const CENaf::FPosition* Position = Scene && Data ? Data->Positions.Find(PositionId.ToLower()) : nullptr;
	if (!Position) return false;
	const CENaf::FAnimation* First = Data->FirstAnimation(*Position);
	if (!First || First->Slots.Num() != Scene->Actors.Num()) return false;
	// Within the running tree: one of its branches.
	if (!Scene->TreeId.IsEmpty() && Position->Tree.IsEmpty())
	{
		if (const CENaf::FTree* Tree = Data->Trees.Find(Scene->TreeId.ToLower()))
		{
			const int32 Branch = Tree->Branches.IndexOfByPredicate([&](const CENaf::FBranch& B) { return B.Position.Equals(PositionId, ESearchCase::IgnoreCase); });
			if (Branch != INDEX_NONE)
			{
				Scene->Branch = Branch;
				Scene->BranchStarted = Now;
				if (!EnterPosition(*Scene, *Position, Now, true)) return false;
				Emit(EEvent::TreePositionChange, *Scene, Position->Id);
				return true;
			}
		}
	}
	ApplyEquipment(*Scene, false);
	if (!EnterPosition(*Scene, *Position, Now, false)) return false;
	ApplyEquipment(*Scene, true);
	Emit(EEvent::PositionChange, *Scene);
	return true;
}

void FCENafScenes::SetSpeed(uint32 Id, float Speed, double Now)
{
	FScene* Scene = Scenes.Find(Id);
	if (!Scene || Speed <= 0.f) return;
	// The clips carry on from where they are, at the new rate.
	const double Played = (Now - Scene->AnimationStart) * Scene->Speed;
	Scene->Speed = Speed;
	const double Start = Now - Played / Speed;
	const int32 Loops = 0;
	const double StageLeft = Scene->StageEnds > 0.0 ? Scene->StageEnds - Now : -1.0;
	PlayAnimation(*Scene, Scene->Animation, Start, Loops);
	if (StageLeft > 0.0) Scene->StageEnds = Now + StageLeft;
	else Scene->StageEnds = -1.0;
}

void FCENafScenes::Tick(double Now, FRandomStream& Random)
{
	TArray<uint32> Ending;
	for (TPair<uint32, FScene>& Pair : Scenes)
	{
		FScene& Scene = Pair.Value;
		bool bGone = false;
		for (const FFormKey& A : Scene.Actors)
		{
			FActor Info;
			if (!Host.Describe || !Host.Describe(A, Info) || Info.bDead) bGone = true;
		}
		if (bGone || (Scene.EndsAt > 0.0 && Now >= Scene.EndsAt))
		{
			Ending.Add(Pair.Key);
			continue;
		}
		// A tree's timed branch moves on to (one of) its children.
		if (!Scene.TreeId.IsEmpty())
		{
			const CENaf::FTree* Tree = Data->Trees.Find(Scene.TreeId.ToLower());
			const CENaf::FBranch* Branch = Tree && Tree->Branches.IsValidIndex(Scene.Branch) ? &Tree->Branches[Scene.Branch] : nullptr;
			if (Branch && Branch->Time > 0.f && Branch->Children.Num() && Now - Scene.BranchStarted >= Branch->Time)
			{
				const int32 Next = Branch->Children[Random.RandHelper(Branch->Children.Num())];
				if (const CENaf::FPosition* P = Data->Positions.Find(Tree->Branches[Next].Position.ToLower()))
				{
					Scene.Branch = Next;
					Scene.BranchStarted = Now;
					if (EnterPosition(Scene, *P, Now, true)) Emit(EEvent::TreePositionChange, Scene, P->Id);
				}
				continue;
			}
		}
		// A group's stage that has played its loops: the next (sequential: in order, staying on the last; else by weight).
		if (!Scene.GroupId.IsEmpty() && Scene.StageEnds > 0.0 && Now >= Scene.StageEnds)
		{
			const CENaf::FAnimationGroup* Group = Data->Groups.Find(Scene.GroupId.ToLower());
			if (!Group) continue;
			int32 Next = Scene.Stage;
			if (Group->bSequential) Next = FMath::Min(Scene.Stage + 1, Group->Stages.Num() - 1);
			else
			{
				float Total = 0.f;
				for (const CENaf::FStage& S : Group->Stages) Total += FMath::Max(S.Weight, 0.f);
				float Pick = Random.FRand() * Total;
				for (int32 k = 0; k < Group->Stages.Num(); ++k)
				{
					Pick -= FMath::Max(Group->Stages[k].Weight, 0.f);
					if (Pick <= 0.f) { Next = k; break; }
				}
			}
			if (Next == Scene.Stage && Group->bSequential)
			{
				Scene.StageEnds = -1.0; // the last stage plays on
				continue;
			}
			Scene.Stage = Next;
			PlayAnimation(Scene, Group->Stages[Next].Animation, Now, Group->Stages[Next].Loops);
		}
	}
	for (uint32 Id : Ending) End(Id, Now);
}

bool FCENafScenes::GetInfo(uint32 Id, FInfo& Out) const
{
	const FScene* Scene = Scenes.Find(Id);
	if (!Scene) return false;
	Out = FInfo();
	Out.Actors = Scene->Actors;
	Out.Position = Scene->Position;
	Out.Animation = Scene->Animation;
	Out.LocationReference = Scene->LocationReference;
	Out.StartedAt = Scene->StartedAt;
	Out.EndsAt = Scene->EndsAt;
	Out.AnimationStart = Scene->AnimationStart;
	Out.Duration = Scene->Duration;
	Out.Speed = Scene->Speed;
	if (Data)
	{
		if (const CENaf::FTree* Tree = Scene->TreeId.IsEmpty() ? nullptr : Data->Trees.Find(Scene->TreeId.ToLower()))
		{
			if (Tree->Branches.IsValidIndex(Scene->Branch)) Out.TreePosition = Tree->Branches[Scene->Branch].Position;
		}
		if (const CENaf::FAnimation* A = Data->Animations.Find(Scene->Animation.ToLower()))
		{
			for (const CENaf::FSlot& S : A->Slots) Out.Files.Add(ClipPath(S.File));
		}
		if (const CENaf::FPosition* P = Data->Positions.Find(Scene->Position.ToLower())) Out.Tags = P->Tags;
	}
	return true;
}

void FCENafScenes::Emit(EEvent Event, const FScene& Scene, const FString& TreePosition)
{
	if (OnEvent) OnEvent(Event, Scene.Id, Scene.Actors, Scene.Position, TreePosition);
}
