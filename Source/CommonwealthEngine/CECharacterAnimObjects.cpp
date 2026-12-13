// SPDX-License-Identifier: MIT
// Animation objects (ANIO): what an animation puts in a character's hands for as long as it plays — the Pip-Boy's
// data cord at Vault 111's door, a cigarette, a fruit. The graph says when: "AnimObjDraw.<ANIO>" (or
// "AnimObjLoad.<ANIO>") brings one out, and the record's unequip event (BNAM, "AnimObjUnequip") puts it away.
#include "CECharacter.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEActorBehavior.h"
#include "CEWorld/CEAnimInstance.h"

namespace
{
	const FString DrawPrefix(TEXT("AnimObjDraw."));
	const FString LoadPrefix(TEXT("AnimObjLoad."));
}

void ACECharacter::HandleAnimObjectEvents(const TArray<FName>& Raised, bool bFirstPersonRig)
{
	for (const FName& Event : Raised)
	{
		const FString Name = Event.ToString();
		if (Name.StartsWith(DrawPrefix) || Name.StartsWith(LoadPrefix))
		{
			DrawAnimObject(Name.Mid(Name.StartsWith(DrawPrefix) ? DrawPrefix.Len() : LoadPrefix.Len()), bFirstPersonRig);
			continue;
		}
		// Put away: those this event unequips, on this rig.
		for (int32 i = AnimObjects.Num() - 1; i >= 0; --i)
		{
			if (AnimObjects[i].bFirstPerson != bFirstPersonRig || AnimObjects[i].Unequip != Event) continue;
			UE_LOG(LogCEWorld, Log, TEXT("Anim object %s on %s put away (%s)"), *AnimObjects[i].EditorId, *GetName(), *Event.ToString());
			for (UPrimitiveComponent* Part : AnimObjects[i].Parts)
			{
				AnimObjectComponents.Remove(Part);
				if (Part) Part->DestroyComponent();
			}
			AnimObjects.RemoveAt(i);
		}
	}
}

void ACECharacter::OnRep_AnimFlavor()
{
	// Out of the last flavor: what it brought out goes (its "To_Normal" clip puts it away in the game).
	for (const FString& Name : FlavorAnimObjects)
	{
		for (int32 i = AnimObjects.Num() - 1; i >= 0; --i)
		{
			if (AnimObjects[i].bFirstPerson || AnimObjects[i].EditorId != Name) continue;
			UE_LOG(LogCEWorld, Log, TEXT("Anim object %s on %s put away (animation flavor ends)"), *Name, *GetName());
			for (UPrimitiveComponent* Part : AnimObjects[i].Parts)
			{
				AnimObjectComponents.Remove(Part);
				if (Part) Part->DestroyComponent();
			}
			AnimObjects.RemoveAt(i);
		}
	}
	FlavorAnimObjects.Reset();
	bFlavorObjectsOut = false;
	BringOutFlavorObjects();
	if (Behavior.IsValid()) BuildBehavior();
}

void ACECharacter::BringOutFlavorObjects()
{
	if (bFlavorObjectsOut || StanceFolders.IsEmpty()) return;
	// Into the new one: the game plays the stance's "To_<flavor>" transition (MT\Friendly\To_ClipboardSalesman), which
	// brings out what the flavor holds. Its anim objects, through the folders of the graph before the change.
	const FFormKey Flavor = AnimFlavor.ToKey();
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Flavor.IsNull() && Cache && Data && !BodySkeleton.IsEmpty())
	{
		bFlavorObjectsOut = true;
		FString Name = EditorIdOf(Flavor);
		Name.RemoveFromStart(TEXT("AnimFlavor"));
		const FDataVfs& Vfs = Data->GetVfs();
		const FString Path = Name.IsEmpty() ? FString() : CEWorld::ResolveClip(TEXT("To_") + Name, BehaviorProjectFolder, StanceFolders, [&Vfs](const FString& P) { return Vfs.Exists(P); });
		const TSharedPtr<const FCEAnimClip> Clip = Path.IsEmpty() ? nullptr : Cache->GetAnimation(Path, BodySkeleton);
		if (Clip)
		{
			for (const TPair<float, FName>& A : Clip->Annotations)
			{
				const FString Event = A.Value.ToString();
				if (!Event.StartsWith(DrawPrefix) && !Event.StartsWith(LoadPrefix)) continue;
				const FString Object = Event.Mid(Event.StartsWith(DrawPrefix) ? DrawPrefix.Len() : LoadPrefix.Len());
				if (FlavorAnimObjects.Contains(Object)) continue;
				DrawAnimObject(Object, false);
				FlavorAnimObjects.Add(Object);
			}
		}
		UE_LOG(LogCEWorld, Log, TEXT("%s: into animation flavor %s (%s): %s"), *GetName(), *Name, Path.IsEmpty() ? TEXT("no transition clip") : *Path,
			FlavorAnimObjects.Num() ? *FString::Join(FlavorAnimObjects, TEXT(", ")) : TEXT("nothing to hold"));
	}
}

void ACECharacter::BuildArtObjects(const FCEActorLook& Look, UCEAssetCache& Cache)
{
	for (UPrimitiveComponent* C : ArtObjectComponents) if (C) C->DestroyComponent();
	ArtObjectComponents.Reset();
	bArtObjectsShown = true;
	USkeletalMeshComponent* Rig = GetMesh();
	static IConsoleVariable* Enabled = IConsoleManager::Get().RegisterConsoleVariable(TEXT("ce.Actor.ArtObjects"), 1,
		TEXT("Show the art objects worn armour adds to bodies (Mr. Handy's thruster flame)."));
	if (!Rig || !Rig->GetSkeletalMeshAsset() || Look.ArtObjects.IsEmpty() || !Enabled->GetInt()) return;
	TArray<FString> Paths;
	for (const FString& Model : Look.ArtObjects) Paths.Add(CEData::MeshDataPath(Model));
	FCEAssetLoadStats Stats;
	Cache.LoadMeshes(Paths, Stats);
	for (const FString& Path : Paths)
	{
		const FCEAnimatedModel* Animated = Cache.FindAnimated(Path);
		int32 Made = 0;
		for (int32 p = 0; Animated && p < Animated->Parts.Num() && p < Animated->PartMeshes.Num(); ++p)
		{
			if (!Animated->PartMeshes[p] || (Animated->HiddenParts.IsValidIndex(p) && Animated->HiddenParts[p])) continue;
			// The attach point it's under (itself, or a part enclosing it), and its place in that point's frame.
			int32 Attach = p;
			while (Animated->Parts.IsValidIndex(Attach) && Animated->Parts[Attach].AttachTo.IsEmpty()) Attach = Animated->Parts[Attach].Parent;
			if (!Animated->Parts.IsValidIndex(Attach)) continue;
			const FName Bone(*Animated->Parts[Attach].AttachTo);
			if (Rig->GetBoneIndex(Bone) == INDEX_NONE) continue;
			const FNifTransform InAttach = Animated->PartToMesh(Attach, nullptr, 0.f).Inverse().Then(Animated->PartToMesh(p, nullptr, 0.f));
			UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
			C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			C->SetCastShadow(false);
			C->SetStaticMesh(Animated->PartMeshes[p]);
			C->SetupAttachment(Rig, Bone);
			C->SetRelativeTransform(CEWorld::ToUnrealTransform(InAttach.Rotation, InAttach.Translation, InAttach.Scale));
			C->RegisterComponent();
			ArtObjectComponents.Add(C);
			++Made;
		}
		// No rigid parts but a bone it hangs from (AttachT): the whole model, rigid there, as anim objects held on a
		// bone are. The spouse's bundled baby (BabyBundledAO, skinned to its own bones) on LArm_ForeArm1.
		if (Made == 0 && !BodySkeleton.IsEmpty())
		{
			Cache.LoadActorModels({ Path, BodySkeleton }, Stats);
			const FCEActorModel* Actor = Cache.FindActorModel(Path);
			const FNifNode* Held = Actor ? Actor->Nodes.FindByPredicate([Rig](const FNifNode& N) { return !N.AttachTo.IsEmpty() && Rig->DoesSocketExist(FName(*N.AttachTo)); }) : nullptr;
			// Its skin as the file has it (the rest pose), when it isn't a plain model.
			UStaticMesh* Whole = !Held ? nullptr : Cache.FindMesh(Path) ? Cache.FindMesh(Path) : Cache.BuildRestMesh(Path);
			if (Whole)
			{
				UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
				C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				C->SetStaticMesh(Whole);
				C->SetupAttachment(Rig, FName(*Held->AttachTo));
				C->RegisterComponent();
				ArtObjectComponents.Add(C);
				++Made;
			}
		}
		UE_LOG(LogCEWorld, Log, TEXT("Art object %s on %s: %d parts"), *Path, *GetName(), Made);
	}
}

void ACECharacter::ClearAnimObjects()
{
	for (FCEHeldAnimObject& Held : AnimObjects)
	{
		for (UPrimitiveComponent* Part : Held.Parts) if (Part) Part->DestroyComponent();
	}
	AnimObjects.Reset();
	AnimObjectComponents.Reset();
}

void ACECharacter::ShowAnimObjects()
{
	for (FCEHeldAnimObject& Held : AnimObjects)
	{
		for (UPrimitiveComponent* Part : Held.Parts)
		{
			if (!Part) continue;
			if (Held.bFirstPerson) Part->SetHiddenInGame(!bFirstPersonShown);
			else Part->SetOwnerNoSee(bFirstPersonShown);
		}
	}
}

void ACECharacter::DrawAnimObject(const FString& EditorId, bool bFirstPersonRig)
{
	if (AnimObjects.ContainsByPredicate([&](const FCEHeldAnimObject& H) { return H.bFirstPerson == bFirstPersonRig && H.EditorId == EditorId; })) return;
	USkeletalMeshComponent* Rig = bFirstPersonRig ? (FirstPersonParts.Num() ? FirstPersonParts[0].Get() : nullptr) : GetMesh();
	const FString& Skeleton = bFirstPersonRig ? FirstPersonMeshSkeleton : MeshSkeleton;
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Rig || !Rig->GetSkeletalMeshAsset() || Skeleton.IsEmpty() || !Cache || !Data) return;
	const FFormDatabase& Db = Data->GetDatabase();
	const FFormKey Key = Db.FindByEditorId(CEData::MakeTag("ANIO"), EditorId);
	FRecordData Record;
	if (Key.IsNull() || !Db.Read(Key, Record, Error))
	{
		UE_LOG(LogCEWorld, Log, TEXT("Anim object %s: no such ANIO"), *EditorId);
		return;
	}
	const FString Model = Record.GetString(CEData::MakeTag("MODL"));
	if (Model.IsEmpty()) return;
	const FString Path = CEData::MeshDataPath(Model);
	FCEHeldAnimObject Held;
	Held.EditorId = EditorId;
	Held.bFirstPerson = bFirstPersonRig;
	const FString Unequip = Record.GetString(CEData::MakeTag("BNAM"));
	Held.Unequip = FName(Unequip.IsEmpty() ? TEXT("AnimObjUnequip") : *Unequip);
	auto Dress = [&](UPrimitiveComponent* C)
	{
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		if (bFirstPersonRig)
		{
			C->SetCastShadow(false);
			C->SetOnlyOwnerSee(true);
			// (ce.Camera.FirstPersonDebug bit 16: drawn as anything else is, to look at it.)
			static IConsoleVariable* Debug = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Camera.FirstPersonDebug"));
			C->SetFirstPersonPrimitiveType(Debug && (Debug->GetInt() & 16) ? EFirstPersonPrimitiveType::None : EFirstPersonPrimitiveType::FirstPerson);
			C->SetHiddenInGame(!bFirstPersonShown);
		}
		else
		{
			C->bCastHiddenShadow = true;
			C->SetOwnerNoSee(bFirstPersonShown);
		}
	};
	FCEAssetLoadStats Stats;
	Cache->LoadActorModels({ Model.IsEmpty() ? FString() : Path, Skeleton }, Stats);
	const FCEActorModel* Actor = Cache->FindActorModel(Path);
	// A model naming the bone it hangs from ("Prn") is rigid, held there, whatever its shapes are.
	const bool bHeldOnBone = Actor && Actor->Nodes.ContainsByPredicate([&](const FNifNode& N) { return !N.AttachTo.IsEmpty() && Rig->DoesSocketExist(FName(*N.AttachTo)); });
	if (USkeletalMesh* ObjectMesh = Actor && Actor->Sections.Num() && !bHeldOnBone ? Cache->GetSkeletalMesh(Path, Skeleton) : nullptr)
	{
		// Skinned to the skeleton's AnimObject bones (the cord), which the animation moves.
		USkeletalMeshComponent* C = NewObject<USkeletalMeshComponent>(this);
		Dress(C);
		C->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		C->SetupAttachment(Rig);
		C->SetSkeletalMeshAsset(ObjectMesh);
		C->SetLeaderPoseComponent(Rig);
		C->RegisterComponent();
		Held.Parts.Add(C);
	}
	else
	{
		// Rigid: on the bone its root names ("Prn": Mr Handy's food on ArmPalm|0), else the skeleton's bone of its node's
		// name (AnimObjectR1...), else the right hand's.
		TArray<TPair<UStaticMesh*, FTransform>> Pieces;
		FName Socket = Rig->DoesSocketExist(TEXT("AnimObjectR1")) ? FName(TEXT("AnimObjectR1")) : FName(TEXT("RArm_Hand"));
		if (Actor)
		{
			bool bNamed = false;
			for (const FNifNode& Node : Actor->Nodes)
			{
				if (!Node.AttachTo.IsEmpty() && Rig->DoesSocketExist(FName(*Node.AttachTo)))
				{
					Socket = FName(*Node.AttachTo);
					bNamed = true;
					break;
				}
			}
			for (const FNifNode& Node : Actor->Nodes)
			{
				if (bNamed) break;
				if (Node.Name.StartsWith(TEXT("AnimObject")) && Rig->DoesSocketExist(FName(*Node.Name)))
				{
					Socket = FName(*Node.Name);
					break;
				}
			}
		}
		if (!Rig->DoesSocketExist(Socket)) UE_LOG(LogCEWorld, Log, TEXT("Anim object %s: %s has no bone %s"), *EditorId, *Skeleton, *Socket.ToString());
		if (UStaticMesh* Whole = Cache->FindMesh(Path)) Pieces.Emplace(Whole, FTransform::Identity);
		if (const FCEAnimatedModel* Animated = Cache->FindAnimated(Path))
		{
			for (int32 p = 0; p < Animated->Parts.Num() && p < Animated->PartMeshes.Num(); ++p)
			{
				if (!Animated->PartMeshes[p] || (Animated->HiddenParts.IsValidIndex(p) && Animated->HiddenParts[p])) continue;
				const FNifTransform Rest = Animated->PartToMesh(p, nullptr, 0.f);
				Pieces.Emplace(Animated->PartMeshes[p], CEWorld::ToUnrealTransform(Rest.Rotation, Rest.Translation, Rest.Scale));
			}
		}
		for (const TPair<UStaticMesh*, FTransform>& Piece : Pieces)
		{
			UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
			Dress(C);
			C->SetStaticMesh(Piece.Key);
			C->SetupAttachment(Rig, Socket);
			C->SetRelativeTransform(Piece.Value);
			C->RegisterComponent();
			UE_LOG(LogCEWorld, Log, TEXT("Anim object %s: %s on %s at %s"), *EditorId, *GetNameSafe(Piece.Key), *Socket.ToString(), *C->GetComponentLocation().ToCompactString());
			Held.Parts.Add(C);
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Anim object %s on %s (%s): %s, %d parts, put away on %s"), *EditorId, *GetName(), bFirstPersonRig ? TEXT("first person") : TEXT("body"),
		*Path, Held.Parts.Num(), *Held.Unequip.ToString());
	if (Held.Parts.Num())
	{
		for (UPrimitiveComponent* Part : Held.Parts) AnimObjectComponents.Add(Part);
		AnimObjects.Add(MoveTemp(Held));
	}
}
