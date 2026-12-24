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
#include "CEWorld/CEParticleComponent.h"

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
	static IConsoleVariable* Enabled = IConsoleManager::Get().RegisterConsoleVariable(TEXT("ce.Actor.ArtObjects"), 1,
		TEXT("Show the art objects worn armour adds to bodies (Mr. Handy's thruster flame) and those scripts and effects play."));
	// The rig is new: what scripts and effects play goes on it again.
	ShowPlayingArt(true);
	if (!GetMesh() || !GetMesh()->GetSkeletalMeshAsset() || Look.ArtObjects.IsEmpty() || !Enabled->GetInt()) return;
	TArray<FString> Paths;
	for (const FString& Model : Look.ArtObjects) Paths.Add(CEData::MeshDataPath(Model));
	FCEAssetLoadStats Stats;
	Cache.LoadMeshes(Paths, Stats);
	for (const FString& Path : Paths)
	{
		const int32 Made = AttachArtModel(Path, Cache, ArtObjectComponents, false);
		UE_LOG(LogCEWorld, Log, TEXT("Art object %s on %s: %d parts"), *Path, *GetName(), Made);
	}
}

int32 ACECharacter::AttachArtModel(const FString& Path, UCEAssetCache& Cache, TArray<TObjectPtr<UPrimitiveComponent>>& Out, bool bShadow, bool bLooseOnRoot)
{
	USkeletalMeshComponent* Rig = GetMesh();
	if (!Rig || !Rig->GetSkeletalMeshAsset()) return 0;
	const FCEAnimatedModel* Animated = Cache.FindAnimated(Path);
	int32 Made = 0;
	FName ModelBone = NAME_None;
	for (int32 p = 0; Animated && p < Animated->Parts.Num() && p < Animated->PartMeshes.Num(); ++p)
	{
		if (!Animated->PartMeshes[p] || (Animated->HiddenParts.IsValidIndex(p) && Animated->HiddenParts[p])) continue;
		// The attach point it's under (itself, or a part enclosing it), and its place in that point's frame.
		int32 Attach = p;
		while (Animated->Parts.IsValidIndex(Attach) && Animated->Parts[Attach].AttachTo.IsEmpty()) Attach = Animated->Parts[Attach].Parent;
		// None: (hit effects: a Stealth Boy's shimmer dome) the model's frame is the actor's, from its feet.
		if (!Animated->Parts.IsValidIndex(Attach) && !bLooseOnRoot) continue;
		const bool bLoose = !Animated->Parts.IsValidIndex(Attach);
		const FName Bone = bLoose ? NAME_None : FName(*Animated->Parts[Attach].AttachTo);
		if (!bLoose && Rig->GetBoneIndex(Bone) == INDEX_NONE) continue;
		if (!bLoose) ModelBone = Bone;
		const FNifTransform InAttach = bLoose ? Animated->PartToMesh(p, nullptr, 0.f)
			: Animated->PartToMesh(Attach, nullptr, 0.f).Inverse().Then(Animated->PartToMesh(p, nullptr, 0.f));
		UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->SetCastShadow(bShadow);
		C->SetStaticMesh(Animated->PartMeshes[p]);
		C->SetupAttachment(Rig, Bone);
		C->SetRelativeTransform(CEWorld::ToUnrealTransform(InAttach.Rotation, InAttach.Translation, InAttach.Scale));
		C->RegisterComponent();
		Out.Add(C);
		++Made;
	}
	// No rigid parts but a bone it hangs from (AttachT): the whole model, rigid there, as anim objects held on a
	// bone are. The spouse's bundled baby (BabyBundledAO, skinned to its own bones) on LArm_ForeArm1.
	if (Made == 0 && !BodySkeleton.IsEmpty())
	{
		FCEAssetLoadStats Stats;
		Cache.LoadActorModels({ Path, BodySkeleton }, Stats);
		const FCEActorModel* Actor = Cache.FindActorModel(Path);
		const FNifNode* Held = Actor ? Actor->Nodes.FindByPredicate([Rig](const FNifNode& N) { return !N.AttachTo.IsEmpty() && Rig->DoesSocketExist(FName(*N.AttachTo)); }) : nullptr;
		if (Held) ModelBone = FName(*Held->AttachTo);
		// Its skin as the file has it (the rest pose), when it isn't a plain model.
		UStaticMesh* Whole = !Held ? nullptr : Cache.FindMesh(Path) ? Cache.FindMesh(Path) : Cache.BuildRestMesh(Path);
		if (Whole)
		{
			UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
			C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			C->SetCastShadow(bShadow);
			C->SetStaticMesh(Whole);
			C->SetupAttachment(Rig, ModelBone);
			C->RegisterComponent();
			Out.Add(C);
			++Made;
		}
	}
	// Its particles (sprays, sparks, smoke): from the bone it hangs from, else the body's middle.
	if (const FCEParticleModel* Particles = Cache.FindParticles(Path); Particles && !Particles->Systems.IsEmpty())
	{
		if (ModelBone.IsNone())
		{
			static const FName Middle(TEXT("SPINE1"));
			if (Rig->GetBoneIndex(Middle) != INDEX_NONE) ModelBone = Middle;
		}
		UCEParticleComponent* P = NewObject<UCEParticleComponent>(this);
		P->SetMobility(EComponentMobility::Movable);
		P->SetupAttachment(Rig, ModelBone);
		P->RegisterComponent();
		P->SetModel(Particles);
		Out.Add(P);
		++Made;
	}
	return Made;
}

namespace
{
	/** A visual effect (RFCT: art, shader, flags) or a bare art object (ARTO): its art, shader, and whether it's on the camera. */
	bool ResolveVisualEffect(const FCEGameData& Data, const FFormKey& Form, FFormKey& Art, FFormKey& Shader, bool& bCamera, bool* bTurns = nullptr)
	{
		FRecordData R;
		FString Error;
		Art = Shader = FFormKey();
		bCamera = false;
		if (!Data.GetDatabase().Read(Form, R, Error)) return false;
		if (R.Type == CEData::MakeTag("ARTO")) { Art = Form; return true; }
		if (R.Type != CEData::MakeTag("RFCT")) return false;
		const uint32 D = CEData::MakeTag("DATA");
		Art = R.GetFormKey(D, 0);
		Shader = R.GetFormKey(D, 4);
		uint32 Flags = 0;
		R.Read(D, 8, Flags);
		// Flags: 1 rotate to face the target, 2 attach to the camera, 4 inherit rotation.
		bCamera = (Flags & 2) != 0;
		if (bTurns) *bTurns = (Flags & 4) != 0;
		return true;
	}
}

void ACECharacter::PlayArtObject(const FFormKey& Art, float Seconds)
{
	if (!HasAuthority() || Art.IsNull()) return;
	PlayingArt.RemoveAll([&](const FCEPlayingArt& P) { return P.Art.ToKey() == Art; });
	if (Seconds != 0.f)
	{
		FCEPlayingArt& P = PlayingArt.AddDefaulted_GetRef();
		P.Art = FCEFormRef(Art);
		P.EndTime = Seconds > 0.f ? float(GetWorld()->GetTimeSeconds() + Seconds) : -1.f;
	}
	ShowPlayingArt(false);
}

TArray<FFormKey> ACECharacter::GetPlayingArt() const
{
	TArray<FFormKey> Out;
	for (const FCEPlayingArt& P : PlayingArt) Out.Add(P.Art.ToKey());
	return Out;
}

void ACECharacter::ShowPlayingArt(bool bForce)
{
	static IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Actor.ArtObjects"));
	TArray<FFormKey> Want;
	if (!Enabled || Enabled->GetInt()) Want = GetPlayingArt();
	if (!bForce && Want == PlayingArtShown) return;
	PlayingArtShown = Want;
	for (UPrimitiveComponent* C : PlayingArtComponents) if (C) C->DestroyComponent();
	PlayingArtComponents.Reset();
	for (UPrimitiveComponent* C : CameraArtComponents) if (C) C->DestroyComponent();
	CameraArtComponents.Reset();
	CameraArtOffsets.Reset();
	CameraArtTurns.Reset();
	UWorld* W = GetWorld();
	UCEWorldSubsystem* World = W && W->GetGameInstance() ? W->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Cache || !Data || !GetMesh() || !GetMesh()->GetSkeletalMeshAsset()) return;
	// Shaders the visual effects carry play with them (the server's, replicated as its own shaders are).
	if (HasAuthority())
	{
		for (const FFormKey& Form : Want)
		{
			FFormKey Art, Shader;
			bool bCamera;
			if (ResolveVisualEffect(*Data, Form, Art, Shader, bCamera) && !Shader.IsNull() && !PlayingShaders.ContainsByPredicate([&](const FCEPlayingShader& P) { return P.Shader.ToKey() == Shader; }))
			{
				PlayEffectShader(Shader, -1.f);
				ArtShaders.Add(Shader);
			}
		}
		for (auto It = ArtShaders.CreateIterator(); It; ++It)
		{
			const bool bStill = Want.ContainsByPredicate([&](const FFormKey& Form) { FFormKey A, S; bool b; return ResolveVisualEffect(*Data, Form, A, S, b) && S == *It; });
			if (!bStill) { PlayEffectShader(*It, 0.f); It.RemoveCurrent(); }
		}
	}
	for (const FFormKey& Form : Want)
	{
		FFormKey Art, Shader;
		bool bCamera = false, bTurns = false;
		FRecordData Record;
		if (!ResolveVisualEffect(*Data, Form, Art, Shader, bCamera, &bTurns) || Art.IsNull() || !Data->GetDatabase().Read(Art, Record, Error)) continue;
		const FString Model = Record.GetString(CEData::MakeTag("MODL"));
		if (Model.IsEmpty()) continue;
		// Camera art is the viewer's own: only on the machine whose player this is.
		if (bCamera && !(IsLocallyControlled() && IsPlayerControlled())) continue;
		const FString Path = CEData::MeshDataPath(Model);
		FCEAssetLoadStats Stats;
		Cache->LoadMeshes({ Path }, Stats);
		int32 Made = 0;
		if (bCamera)
		{
			// In the game's camera frame (+Y ahead, Z up); the view's is +X ahead.
			const FTransform GameToView(FRotator(0.0, 90.0, 0.0));
			if (UStaticMesh* Whole = Cache->FindMesh(Path))
			{
				UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
				C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				C->SetCastShadow(false);
				C->SetUsingAbsoluteLocation(true);
				C->SetUsingAbsoluteRotation(true);
				C->SetStaticMesh(Whole);
				C->SetupAttachment(GetRootComponent());
				C->RegisterComponent();
				CameraArtComponents.Add(C);
				CameraArtOffsets.Add(GameToView);
				CameraArtTurns.Add(bTurns);
				++Made;
			}
			if (const FCEParticleModel* Particles = Cache->FindParticles(Path); Particles && !Particles->Systems.IsEmpty())
			{
				UCEParticleComponent* P = NewObject<UCEParticleComponent>(this);
				P->SetMobility(EComponentMobility::Movable);
				P->SetUsingAbsoluteLocation(true);
				P->SetUsingAbsoluteRotation(true);
				P->SetupAttachment(GetRootComponent());
				P->RegisterComponent();
				P->SetModel(Particles);
				CameraArtComponents.Add(P);
				CameraArtOffsets.Add(GameToView);
				CameraArtTurns.Add(bTurns);
				++Made;
			}
		}
		else
		{
			// Skinned (a fire shield's shell round the body): on the body's skeleton, following its pose as worn parts do.
			if (!BodySkeleton.IsEmpty())
			{
				Cache->LoadActorModels({ Path, BodySkeleton }, Stats);
				const FCEActorModel* Skinned = Cache->FindActorModel(Path);
				if (USkeletalMesh* SkinMesh = Skinned && Skinned->Sections.Num() ? Cache->GetSkeletalMesh(Path, BodySkeleton) : nullptr)
				{
					USkeletalMeshComponent* C = NewObject<USkeletalMeshComponent>(this);
					C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
					C->SetCastShadow(false);
					C->SetupAttachment(GetMesh());
					C->SetSkeletalMeshAsset(SkinMesh);
					C->SetLeaderPoseComponent(GetMesh());
					C->RegisterComponent();
					PlayingArtComponents.Add(C);
					++Made;
				}
			}
			if (Made == 0) Made = AttachArtModel(Path, *Cache, PlayingArtComponents, false, true);
			// A plain model with no attach point (no parts of its own): whole, in the actor's frame from its feet.
			if (Made == 0)
			{
				// (Skinned ones, a refraction shell round the body: as the file has them, rest pose.)
				if (UStaticMesh* Whole = Cache->FindMesh(Path) ? Cache->FindMesh(Path) : Cache->BuildRestMesh(Path))
				{
					UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
					C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
					C->SetCastShadow(false);
					C->SetStaticMesh(Whole);
					C->SetupAttachment(GetMesh());
					C->RegisterComponent();
					PlayingArtComponents.Add(C);
					++Made;
				}
			}
		}
		UE_LOG(LogCEWorld, Log, TEXT("Art object %s (%s%s) playing on %s: %d parts"), *Form.ToString(), *Path, bCamera ? TEXT(", on the camera") : TEXT(""), *GetName(), Made);
	}
	for (UPrimitiveComponent* C : PlayingArtComponents) if (C) C->SetVisibility(bArtObjectsShown);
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
