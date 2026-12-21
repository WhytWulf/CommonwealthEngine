// SPDX-License-Identifier: MIT
// Breakable props: see UCEDestructionSystem::DamageProp.
#include "CEDestruction.h"
#include "CEGameState.h"
#include "CESettings.h"
#include "CommonwealthEngine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "KismetProceduralMeshLibrary.h"
#include "ProceduralMeshComponent.h"
#include "StaticMeshResources.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<float> CVarPropHealth(TEXT("ce.Destructo.HealthMult"), 1.f, TEXT("Breakable props' health, times this."));
	TAutoConsoleVariable<float> CVarPropMaxSize(TEXT("ce.Destructo.MaxSize"), 600.f, TEXT("Breakable props: the largest (longest side, cm) that can break."));
	TAutoConsoleVariable<float> CVarPropSettle(TEXT("ce.Destructo.SettleSeconds"), 20.f, TEXT("Breakable props: seconds the pieces fall and tumble before they lie still for good."));
	TAutoConsoleVariable<int32> CVarPropMaxVertices(TEXT("ce.Destructo.MaxVertices"), 40000, TEXT("Breakable props: models with more vertices than this don't break."));
	TAutoConsoleVariable<bool> CVarPropLog(TEXT("ce.Destructo.Log"), false, TEXT("Log breakable props taking damage and breaking."));

	/** Mesh folders whose things stand on their own (gone, they leave the floor or ground beneath). */
	const TCHAR* const PropFolders[] = { TEXT("setdressing"), TEXT("furniture"), TEXT("clutter"), TEXT("props"), TEXT("junk"), TEXT("vehicles") };
	/** Words that mark a mesh as part of a building, the ground, or something the game needs whole. */
	const TCHAR* const NeverWords[] = { TEXT("architecture"), TEXT("landscape"), TEXT("interiors/"), TEXT("building"), TEXT("wall"), TEXT("floor"),
		TEXT("ceiling"), TEXT("stair"), TEXT("roof"), TEXT("bridge"), TEXT("road"), TEXT("rock"), TEXT("cliff"), TEXT("terrain"), TEXT("door"),
		TEXT("elevator"), TEXT("workshop"), TEXT("workbench"), TEXT("plants"), TEXT("trees"), TEXT("effects"), TEXT("marker"), TEXT("/fx"),
		TEXT("pipe"), TEXT("rubble"), TEXT("debris"), TEXT("trash"), TEXT("consoles"), TEXT("greeb"), TEXT("catwalk"), TEXT("scaffold"), TEXT("tunnel"), TEXT("sewer"), TEXT("ramp"), TEXT("platform"), TEXT("terminal") };

	TSharedPtr<const FCEGameData> DataOf(const UWorld* World)
	{
		UCEWorldSubsystem* W = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return W && W->IsGameDataReady() ? W->GetGameData(Error) : nullptr;
	}

	bool HasScripts(const FCEGameData& Data, const FFormKey& Form)
	{
		FRecordData R;
		FString Error;
		return !Form.IsNull() && Data.GetDatabase().Read(Form, R, Error) && R.Has(CEData::MakeTag("VMAD"));
	}

	/** The pieces of a mesh's first LOD, as a procedural mesh where the reference stands. */
	UProceduralMeshComponent* MakeWhole(ACECellActor& Cell, UStaticMesh& Mesh, const FTransform& World)
	{
		UProceduralMeshComponent* P = NewObject<UProceduralMeshComponent>(&Cell);
		P->bUseComplexAsSimpleCollision = false;
		P->SetMobility(EComponentMobility::Movable);
		P->SetupAttachment(Cell.GetRootComponent());
		P->SetWorldTransform(World);
		const FStaticMeshRenderData* Render = Mesh.GetRenderData();
		if (!Render || Render->LODResources.IsEmpty()) return nullptr;
		const FStaticMeshLODResources& Lod = Render->LODResources[0];
		TArray<FVector> Hull;
		for (int32 s = 0; s < Lod.Sections.Num(); ++s)
		{
			TArray<FVector> Vertices, Normals;
			TArray<int32> Triangles;
			TArray<FVector2D> UVs;
			TArray<FProcMeshTangent> Tangents;
			UKismetProceduralMeshLibrary::GetSectionFromStaticMesh(&Mesh, 0, s, Vertices, Triangles, Normals, UVs, Tangents);
			if (Triangles.IsEmpty()) continue;
			P->CreateMeshSection(s, Vertices, Triangles, Normals, UVs, TArray<FColor>(), Tangents, false);
			P->SetMaterial(s, Mesh.GetMaterial(Lod.Sections[s].MaterialIndex));
			// (Enough of its points for a hull.)
			const int32 Step = FMath::Max(1, Vertices.Num() / 400);
			for (int32 v = 0; v < Vertices.Num(); v += Step) Hull.Add(Vertices[v]);
		}
		if (P->GetNumSections() == 0 || Hull.Num() < 4) return nullptr;
		P->AddCollisionConvexMesh(Hull);
		P->RegisterComponent();
		return P;
	}

	int32 VertexCount(const UProceduralMeshComponent& P)
	{
		int32 N = 0;
		for (int32 s = 0; s < P.GetNumSections(); ++s) if (const FProcMeshSection* S = const_cast<UProceduralMeshComponent&>(P).GetProcMeshSection(s)) N += S->ProcVertexBuffer.Num();
		return N;
	}

	/** A piece left to fall: solid to shots and other pieces, not to walkers (no tripping over rubble). */
	void LetFall(UProceduralMeshComponent& P, const FVector& Push)
	{
		P.SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
		P.SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
		P.SetCollisionResponseToChannel(ECC_Camera, ECR_Ignore);
		P.SetSimulatePhysics(true);
		P.AddImpulse(Push, NAME_None, true);
	}
}

bool UCEDestructionSystem::IsPropBreakable(const ACECellActor::FPlacedObject& O)
{
	if (const bool* Known = PropEligible.Find(O.Reference)) return *Known;
	bool bOk = false;
	ON_SCOPE_EXIT { PropEligible.Add(O.Reference, bOk); };
	const TSharedPtr<const FCEGameData> Data = DataOf(GetWorld());
	if (!Data || O.MeshPath.IsEmpty() || InfoOf(O.Base)) return false; // (destruction data: the game's own breaking)
	// What it is: statics and movable statics, furniture nobody scripted.
	using CEData::MakeTag;
	if (O.BaseType != MakeTag("STAT") && O.BaseType != MakeTag("MSTT") && O.BaseType != MakeTag("FURN")) return false;
	FString Path = O.MeshPath.ToLower();
	Path.ReplaceCharInline(TEXT('\\'), TEXT('/'));
	bool bFolder = false;
	for (const TCHAR* Folder : PropFolders) bFolder |= Path.Contains(Folder);
	if (!bFolder) return false;
	for (const TCHAR* Word : NeverWords) if (Path.Contains(Word)) return false;
	// Not too small to matter, not big enough to be part of the place.
	const FVector Size = O.Box.IsValid ? O.Box.GetSize() : FVector::ZeroVector;
	if (Size.GetMax() < 15.0 || Size.GetMax() > CVarPropMaxSize.GetValueOnGameThread()) return false;
	if (HasScripts(*Data, O.Base) || HasScripts(*Data, O.Reference)) return false;
	// Persistent references are the ones quests and scripts keep hold of.
	{
		FRecordData R;
		FString Error;
		if (Data->GetDatabase().Read(O.Reference, R, Error) && (R.Flags & 0x400)) return false;
	}
	// Its model kept on the CPU (solid things are) and not too heavy to cut.
	UCEWorldSubsystem* W = GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	UCEAssetCache* Cache = W ? W->GetAssetCache() : nullptr;
	UStaticMesh* Mesh = Cache ? Cache->FindMesh(O.MeshPath) : nullptr;
	if (!Mesh || !Mesh->bAllowCPUAccess || !Mesh->GetRenderData() || Mesh->GetRenderData()->LODResources.IsEmpty()) return false;
	if (Mesh->GetRenderData()->LODResources[0].GetNumVertices() > CVarPropMaxVertices.GetValueOnGameThread()) return false;
	bOk = true;
	return true;
}

float UCEDestructionSystem::PropHealth(const ACECellActor::FPlacedObject& O) const
{
	// By its size: a chair a few shots, a sofa a magazine, a heavy cabinet a grenade or two.
	const double CubicMetres = O.Box.IsValid ? O.Box.GetVolume() / 1.0e6 : 0.1;
	return FMath::Clamp(float(30.0 + 220.0 * CubicMetres), 30.f, 600.f) * CVarPropHealth.GetValueOnGameThread();
}

const TArray<ACECellActor::FPlacedObject>& UCEDestructionSystem::PropsOf(ACECellActor& Cell)
{
	if (const TArray<ACECellActor::FPlacedObject>* Found = PropsByCell.Find(&Cell)) return *Found;
	TArray<ACECellActor::FPlacedObject> List = Cell.GetPlacedObjects();
	const int32 All = List.Num();
	List.RemoveAll([this](const ACECellActor::FPlacedObject& O) { return !IsPropBreakable(O); });
	if (CVarPropLog.GetValueOnGameThread())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Destructo: %s: %d of %d placed objects breakable"), *Cell.GetCell().ToString(), List.Num(), All);
		for (const ACECellActor::FPlacedObject& O : List) UE_LOG(LogCommonwealth, Verbose, TEXT("Destructo:   %s %s"), *O.Reference.ToString(), *O.MeshPath);
	}
	return PropsByCell.Add(&Cell, MoveTemp(List));
}

bool UCEDestructionSystem::DamageProp(const FFormKey& Reference, float Amount, const FVector& At, const FVector& Direction)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client || Amount <= 0.f || !FCEGameModifiers::Of(World).bBreakableProps) return false;
	ACECellActor* Cell = nullptr;
	ACECellActor::FPlacedObject Placed;
	if (!Find(Reference, Cell, Placed) || !IsPropBreakable(Placed)) return false;
	ACEGameState* State = World->GetGameState<ACEGameState>();
	if (!State) return false;
	const FCEBrokenProp* Was = State->GetBrokenProps().FindByPredicate([&](const FCEBrokenProp& P) { return P.Reference == FCENetForm(Reference); });
	const uint8 OldStage = Was ? Was->Stage : 0;
	if (OldStage >= 2) return true;
	const float Health = PropHealth(Placed);
	float& Taken = PropDamage.FindOrAdd(Reference);
	Taken = FMath::Min(Health, Taken + Amount);
	const uint8 Stage = Taken >= Health ? 2 : Taken >= Health * 0.5f ? 1 : 0;
	if (CVarPropLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Destructo: %s (%s) %.0f/%.0f damage, stage %d"), *Reference.ToString(), *Placed.MeshPath, Taken, Health, Stage);
	if (Stage <= OldStage) return true;
	FCEBrokenProp Prop;
	Prop.Reference = FCENetForm(Reference);
	Prop.Stage = Stage;
	Prop.Impact = At;
	Prop.Direction = Direction.GetSafeNormal().IsNearlyZero() ? FVector::DownVector : Direction.GetSafeNormal();
	Prop.Seed = int32(GetTypeHash(Reference) ^ (uint32(Stage) * 2654435761u) ^ uint32(FMath::RoundToInt(At.X + At.Y * 7.0)));
	State->SetBrokenProp(Prop);
	return true;
}

void UCEDestructionSystem::ApplyProps(const TArray<FCEBrokenProp>& Props)
{
	PropList = Props;
	if (CVarPropLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Destructo: %d broken props (%s)"), Props.Num(), GetWorld()->GetNetMode() == NM_Client ? TEXT("from the host") : TEXT("here"));
	TSet<FFormKey> Listed;
	for (const FCEBrokenProp& P : Props)
	{
		const FFormKey Reference = P.Reference.ToFormKey();
		Listed.Add(Reference);
		FPropLook& Look = PropLooks.FindOrAdd(Reference);
		if (Look.bShown && Look.Stage == P.Stage)
		{
			if (!Look.bRested && P.RestAt.Num() > 0) ApplyPropRest(P, Look);
			continue;
		}
		Look.bShown = ShowProp(P, Look);
	}
	// Whole again.
	for (auto It = PropLooks.CreateIterator(); It; ++It)
	{
		if (Listed.Contains(It.Key())) continue;
		ClearPropLook(It.Key(), It.Value(), true);
		It.RemoveCurrent();
	}
}

void UCEDestructionSystem::ClearPropLook(const FFormKey& Reference, FPropLook& Look, bool bRestore)
{
	for (const TWeakObjectPtr<UProceduralMeshComponent>& P : Look.Pieces) if (P.IsValid()) P->DestroyComponent();
	Look.Pieces.Reset();
	Look.bShown = false;
	if (bRestore && Look.Cell.IsValid()) Look.Cell->SetReferenceModel(Reference, FString(), true);
}

bool UCEDestructionSystem::ShowProp(const FCEBrokenProp& Prop, FPropLook& Look)
{
	const FFormKey Reference = Prop.Reference.ToFormKey();
	ACECellActor* Cell = nullptr;
	ACECellActor::FPlacedObject Placed;
	if (!Find(Reference, Cell, Placed)) return false; // (its cell isn't loaded here: drawn when it is)
	UCEWorldSubsystem* W = GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	UCEAssetCache* Cache = W ? W->GetAssetCache() : nullptr;
	UStaticMesh* Mesh = Cache ? Cache->FindMesh(Placed.MeshPath) : nullptr;
	// A new stage starts from the whole model again (a knocked-off piece already lying about stays).
	TWeakObjectPtr<UProceduralMeshComponent> Fallen = Look.Stage == 1 && Look.Pieces.Num() > 1 ? Look.Pieces[1] : nullptr;
	for (const TWeakObjectPtr<UProceduralMeshComponent>& P : Look.Pieces) if (P.IsValid() && P != Fallen) P->DestroyComponent();
	Look.Pieces.Reset();
	if (Fallen.IsValid()) Look.Pieces.Add(Fallen);
	Look.Falling.Reset();
	Look.bRested = false;
	Look.ShownAt = GetWorld()->GetTimeSeconds();
	Look.Stage = Prop.Stage;
	Look.Cell = Cell;
	Cell->SetReferenceModel(Reference, FString()); // the instance hidden: the pieces stand for it
	UProceduralMeshComponent* Whole = Mesh && Mesh->bAllowCPUAccess ? MakeWhole(*Cell, *Mesh, Placed.World) : nullptr;
	if (!Whole) return true; // (gone without pieces)
	FRandomStream Random(Prop.Seed);
	const FVector Dir = Prop.Direction;
	const double Extent = Placed.Box.IsValid ? Placed.Box.GetExtent().GetMax() : 50.0;
	UMaterialInterface* Cap = Whole->GetMaterial(0);
	auto RandomNormal = [&Random](const FVector& Bias, float Spread)
	{
		return (Bias + Random.GetUnitVector() * Spread).GetSafeNormal();
	};
	if (Prop.Stage == 1)
	{
		// A piece knocked off where it was hit: cut a little way in, across the shot.
		const FVector Cut = FVector(Prop.Impact) + Dir * (Extent * 0.3);
		UProceduralMeshComponent* Chip = nullptr;
		UKismetProceduralMeshLibrary::SliceProceduralMesh(Whole, Cut, RandomNormal(Dir, 0.5f), true, Chip, EProcMeshSliceCapOption::CreateNewSectionForCap, Cap);
		// What stands: still the prop (shots on it break it further), solid as before.
		Whole->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		Cell->AddReferenceComponent(Whole, Reference);
		Look.Pieces.Insert(Whole, 0);
		if (Chip && VertexCount(*Chip) > 0)
		{
			LetFall(*Chip, Dir * 250.f + FVector(0, 0, 120));
			Look.Pieces.Add(Chip);
			Look.Falling.Add(Chip);
		}
		else if (Chip) Chip->DestroyComponent();
	}
	else
	{
		// Broken apart: cut in turn through each piece's middle (smaller things in fewer pieces).
		TArray<UProceduralMeshComponent*> Pieces = { Whole };
		const int32 Rounds = Extent > 120.0 ? 3 : Extent > 40.0 ? 2 : 1;
		for (int32 r = 0; r < Rounds; ++r)
		{
			TArray<UProceduralMeshComponent*> Next;
			for (UProceduralMeshComponent* P : Pieces)
			{
				const FBoxSphereBounds B = P->Bounds;
				const FVector Through = B.Origin + Random.GetUnitVector() * B.BoxExtent * 0.25;
				UProceduralMeshComponent* Other = nullptr;
				UKismetProceduralMeshLibrary::SliceProceduralMesh(P, Through, Random.GetUnitVector(), true, Other, EProcMeshSliceCapOption::CreateNewSectionForCap, Cap);
				for (UProceduralMeshComponent* Half : { P, Other })
				{
					if (!Half) continue;
					if (VertexCount(*Half) > 0) Next.Add(Half); else Half->DestroyComponent();
				}
			}
			Pieces = MoveTemp(Next);
		}
		for (UProceduralMeshComponent* P : Pieces)
		{
			// Thrown away from the blow, more the nearer the piece was to it.
			const FVector Away = (P->Bounds.Origin - FVector(Prop.Impact)).GetSafeNormal();
			LetFall(*P, Dir * 220.f + Away * 160.f + FVector(0, 0, 150) + Random.GetUnitVector() * 60.f);
			Look.Pieces.Add(P);
			Look.Falling.Add(P);
		}
	}
	Look.SettleAt = GetWorld()->GetTimeSeconds() + CVarPropSettle.GetValueOnGameThread();
	// Already at rest on the host (a late joiner, its cell loaded again): lying there at once.
	if (Prop.RestAt.Num() > 0) ApplyPropRest(Prop, Look);
	return true;
}

bool UCEDestructionSystem::ApplyPropRest(const FCEBrokenProp& Prop, FPropLook& Look)
{
	if (Look.Falling.Num() != Prop.RestAt.Num() || Prop.RestTurn.Num() != Prop.RestAt.Num())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Destructo: %s: %d pieces here, the host's %d; left as they fell"), *Prop.Reference.ToFormKey().ToString(), Look.Falling.Num(), Prop.RestAt.Num());
		Look.bRested = true; // (don't try again)
		return false;
	}
	for (int32 i = 0; i < Look.Falling.Num(); ++i)
	{
		UProceduralMeshComponent* P = Look.Falling[i].Get();
		if (!P) continue;
		if (P->IsSimulatingPhysics()) P->SetSimulatePhysics(false);
		P->SetWorldTransform(FTransform(Prop.RestTurn[i], FVector(Prop.RestAt[i]), P->GetComponentScale()), false, nullptr, ETeleportType::TeleportPhysics);
	}
	Look.bRested = true;
	Look.SettleAt = 0.0;
	return true;
}

bool UCEDestructionSystem::ArePropPiecesAtHostRest(const FFormKey& Reference, float Tolerance) const
{
	const FPropLook* Look = PropLooks.Find(Reference);
	const FCEBrokenProp* Prop = PropList.FindByPredicate([&](const FCEBrokenProp& P) { return P.Reference.ToFormKey() == Reference; });
	if (!Look || !Prop || Prop->RestAt.IsEmpty() || Look->Falling.Num() != Prop->RestAt.Num()) return false;
	for (int32 i = 0; i < Look->Falling.Num(); ++i)
	{
		const UProceduralMeshComponent* P = Look->Falling[i].Get();
		if (!P || P->IsSimulatingPhysics() || FVector::Dist(P->GetComponentLocation(), FVector(Prop->RestAt[i])) > Tolerance) return false;
	}
	return true;
}

void UCEDestructionSystem::TickProps(double Now)
{
	for (auto It = PropsByCell.CreateIterator(); It; ++It) if (!It.Key().IsValid()) It.RemoveCurrent();
	// Pieces that have fallen lie still for good: on the host once they've all stopped (or in time), and where they
	// lie goes to everyone; on clients in time, unless the host's places come first.
	const bool bHost = GetWorld()->GetNetMode() != NM_Client;
	TArray<FCEBrokenProp> Rested;
	for (TPair<FFormKey, FPropLook>& L : PropLooks)
	{
		if (L.Value.SettleAt <= 0.0) continue;
		bool bStill = bHost && Now - L.Value.ShownAt > 1.0;
		for (const TWeakObjectPtr<UProceduralMeshComponent>& P : L.Value.Falling) if (P.IsValid() && P->IsSimulatingPhysics() && P->IsAnyRigidBodyAwake()) bStill = false;
		if (Now < L.Value.SettleAt && !bStill) continue;
		L.Value.SettleAt = 0.0;
		for (const TWeakObjectPtr<UProceduralMeshComponent>& P : L.Value.Pieces)
		{
			if (P.IsValid() && P->IsSimulatingPhysics()) P->SetSimulatePhysics(false);
		}
		if (!bHost) continue;
		const FCEBrokenProp* Listed = PropList.FindByPredicate([&](const FCEBrokenProp& P) { return P.Reference.ToFormKey() == L.Key; });
		if (!Listed || Listed->Stage != L.Value.Stage) continue;
		FCEBrokenProp& R = Rested.Add_GetRef(*Listed);
		R.RestAt.Reset();
		R.RestTurn.Reset();
		for (const TWeakObjectPtr<UProceduralMeshComponent>& P : L.Value.Falling)
		{
			R.RestAt.Add(P.IsValid() ? P->GetComponentLocation() : FVector::ZeroVector);
			R.RestTurn.Add(P.IsValid() ? P->GetComponentRotation() : FRotator::ZeroRotator);
		}
		L.Value.bRested = true;
	}
	if (ACEGameState* State = Rested.Num() ? GetWorld()->GetGameState<ACEGameState>() : nullptr)
	{
		for (const FCEBrokenProp& R : Rested) State->SetBrokenProp(R);
	}
	if (Now < NextPropCheck) return;
	NextPropCheck = Now + 1.0;
	// Drawn pieces gone with their cell: drawn again if it loads again; not drawn yet: when their cell is here.
	for (TPair<FFormKey, FPropLook>& L : PropLooks)
	{
		if (L.Value.bShown && !L.Value.Cell.IsValid()) { L.Value.bShown = false; L.Value.Pieces.Reset(); L.Value.Stage = 0; }
	}
	for (const FCEBrokenProp& P : PropList)
	{
		FPropLook* Look = PropLooks.Find(P.Reference.ToFormKey());
		if (Look && !Look->bShown) Look->bShown = ShowProp(P, *Look);
	}
	// The server: props no player is near any more (their cells unloaded) are whole again.
	UWorld* World = GetWorld();
	if (World->GetNetMode() == NM_Client) return;
	TSet<FFormKey> Whole;
	ACECellActor* Cell = nullptr;
	ACECellActor::FPlacedObject Placed;
	for (const TPair<FFormKey, float>& D : PropDamage) if (!Find(D.Key, Cell, Placed)) Whole.Add(D.Key);
	if (ACEGameState* State = World->GetGameState<ACEGameState>())
	{
		for (const FCEBrokenProp& P : State->GetBrokenProps()) if (!Find(P.Reference.ToFormKey(), Cell, Placed)) Whole.Add(P.Reference.ToFormKey());
		if (Whole.Num())
		{
			if (CVarPropLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Destructo: %d props whole again (their cells unloaded)"), Whole.Num());
			for (const FFormKey& K : Whole) PropDamage.Remove(K);
			State->RemoveBrokenProps(Whole);
		}
	}
}
