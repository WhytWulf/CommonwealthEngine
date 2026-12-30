// SPDX-License-Identifier: MIT
// Skeletal meshes for actors, built at runtime from the game's skinned models and skeletons: the render data is
// filled in directly (no editor build step), so it works the same in a packaged game.
#include "Animation/MorphTarget.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEAnimInstance.h"
#include "CEWorld/CEGameData.h"
#include "CEData/HavokAnimation.h"
#include "CEData/HavokBehavior.h"
#include "CEData/DataVfs.h"
#include "CEData/TriFile.h"
#include "Misc/Paths.h"
#include "Animation/Skeleton.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkinnedAssetCommon.h"
#include "ReferenceSkeleton.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"

namespace
{
	/** A NIF transform as an Unreal one (mirrored in Y like positions; composes the same way as the NIF's). */
	FTransform ToUnreal(const FNifTransform& T)
	{
		return CEWorld::ToUnrealTransform(T.Rotation, T.Translation, T.Scale);
	}

	/**
	 * The skeleton's bones, then any bone the model adds (its own nodes not in the skeleton, under their nearest
	 * ancestor that is in it). Rest pose: the skeleton's local transforms; added bones keep the model's.
	 */
	void BuildRefSkeleton(const FCEActorModel& Skeleton, const FCEActorModel& Model, FReferenceSkeleton& Out)
	{
		FReferenceSkeletonModifier Modifier(Out, nullptr);
		TMap<FString, int32> Index;
		for (const FNifNode& Node : Skeleton.Nodes)
		{
			const int32 Parent = Skeleton.Nodes.IsValidIndex(Node.Parent) ? Index.FindRef(Skeleton.Nodes[Node.Parent].Name, INDEX_NONE) : INDEX_NONE;
			if (Index.Contains(Node.Name) || (Parent == INDEX_NONE && Index.Num() > 0)) // duplicate name, second root
			{
				UE_LOG(LogCEWorld, Verbose, TEXT("Skeleton: skipping node %s (parent %d %s)"), *Node.Name, Node.Parent,
					Skeleton.Nodes.IsValidIndex(Node.Parent) ? *Skeleton.Nodes[Node.Parent].Name : TEXT("-"));
				continue;
			}
			const FName Name(*Node.Name);
			Modifier.Add(FMeshBoneInfo(Name, Node.Name, Parent), ToUnreal(Node.Local));
			Index.Add(Node.Name, Out.GetRawBoneNum() - 1);
		}
		// Bones the model adds with no ancestor the skeleton has (hair cloth bones, which the game's cloth simulation
		// moves, sit straight under the file's root): they follow the skeleton bone they share the most vertex weight
		// with (directly, or through other such bones), else the nearest one. Without that they'd hang off the root.
		TMap<FString, FString> Adopted;
		{
			TMap<FString, TMap<FString, float>> Shared; // added bone -> other bone -> weight shared
			for (const FCEActorSection& S : Model.Sections)
			{
				for (const FCEBoneWeights& W : S.Weights)
				{
					for (int32 a = 0; a < 4; ++a)
					{
						if (W.Weights[a] <= 0.f || !Model.Bones.IsValidIndex(W.Bones[a])) continue;
						for (int32 b = 0; b < 4; ++b)
						{
							if (a == b || W.Weights[b] <= 0.f || !Model.Bones.IsValidIndex(W.Bones[b])) continue;
							Shared.FindOrAdd(Model.Bones[W.Bones[a]]).FindOrAdd(Model.Bones[W.Bones[b]]) += W.Weights[a] * W.Weights[b];
						}
					}
				}
			}
			auto IsFree = [&](const FNifNode& Node)
			{
				if (Index.Contains(Node.Name) || !Model.Bones.Contains(Node.Name)) return false;
				int32 Up = Node.Parent;
				while (Model.Nodes.IsValidIndex(Up) && !Index.Contains(Model.Nodes[Up].Name)) Up = Model.Nodes[Up].Parent;
				return !Model.Nodes.IsValidIndex(Up);
			};
			TArray<const FNifNode*> Free;
			for (const FNifNode& Node : Model.Nodes) if (IsFree(Node)) Free.Add(&Node);
			// Settle the ones sharing weight with a skeleton bone first, then those sharing with settled ones.
			for (int32 Pass = 0; Pass < 8 && Adopted.Num() < Free.Num(); ++Pass)
			{
				for (const FNifNode* Node : Free)
				{
					if (Adopted.Contains(Node->Name)) continue;
					FString Best;
					float BestWeight = 0.f;
					if (const TMap<FString, float>* With = Shared.Find(Node->Name))
					{
						for (const TPair<FString, float>& P : *With)
						{
							const FString* Through = Adopted.Find(P.Key);
							const FString Target = Index.Contains(P.Key) ? P.Key : Through ? *Through : FString();
							if (!Target.IsEmpty() && P.Value > BestWeight) { Best = Target; BestWeight = P.Value; }
						}
					}
					if (!Best.IsEmpty()) Adopted.Add(Node->Name, Best);
				}
			}
			for (const FNifNode* Node : Free)
			{
				if (Adopted.Contains(Node->Name)) continue;
				float BestDistance = TNumericLimits<float>::Max();
				for (const FNifNode& Other : Model.Nodes)
				{
					if (!Index.Contains(Other.Name) || !Model.Bones.Contains(Other.Name)) continue;
					const float Distance = FVector3f::DistSquared(Other.World.Translation, Node->World.Translation);
					if (Distance < BestDistance) { BestDistance = Distance; Adopted.Add(Node->Name, Other.Name); }
				}
			}
		}
		auto WorldOf = [&](const FString& Name) -> const FNifNode*
		{
			return Model.Nodes.FindByPredicate([&](const FNifNode& N) { return N.Name == Name; });
		};
		for (const FNifNode& Node : Model.Nodes)
		{
			if (Index.Contains(Node.Name) || !Model.Bones.Contains(Node.Name)) continue;
			// Nearest ancestor the skeleton has, and this node's transform relative to it (in the model's pose).
			int32 Up = Node.Parent;
			while (Model.Nodes.IsValidIndex(Up) && !Index.Contains(Model.Nodes[Up].Name)) Up = Model.Nodes[Up].Parent;
			const FNifNode* ParentNode = Model.Nodes.IsValidIndex(Up) ? &Model.Nodes[Up] : nullptr;
			if (!ParentNode)
			{
				if (const FString* To = Adopted.Find(Node.Name)) ParentNode = WorldOf(*To);
			}
			const int32 Parent = ParentNode ? Index[ParentNode->Name] : 0;
			const FTransform ParentWorld = ParentNode ? ToUnreal(ParentNode->World) : FTransform::Identity;
			const FTransform Rest = ToUnreal(Node.World).GetRelativeTransform(ParentWorld);
			UE_LOG(LogCEWorld, Verbose, TEXT("Skeleton: model bone %s under %s at %s (world %s, parent world %s)"), *Node.Name,
				ParentNode ? *ParentNode->Name : TEXT("root"), *Rest.GetLocation().ToString(), *ToUnreal(Node.World).GetLocation().ToString(), *ParentWorld.GetLocation().ToString());
			Modifier.Add(FMeshBoneInfo(FName(*Node.Name), Node.Name, Parent), Rest);
			Index.Add(Node.Name, Out.GetRawBoneNum() - 1);
		}
	}
}

namespace
{
	FNifTransform Inverse(const FNifTransform& T)
	{
		FNifTransform Out;
		Out.Scale = T.Scale != 0.f ? 1.f / T.Scale : 1.f;
		Out.Rotation = T.Rotation.Inverse();
		Out.Translation = -(Out.Rotation.RotateVector(T.Translation) * Out.Scale);
		return Out;
	}

	/** "C-ModSlotB|0" / "P-ModSlotB|2" -> "ModSlotB". */
	FString ConnectBase(const FString& Name)
	{
		FString Base = Name.Len() > 2 && Name[1] == TEXT('-') ? Name.Mid(2) : Name;
		int32 Bar = INDEX_NONE;
		if (Base.FindLastChar(TEXT('|'), Bar)) Base.LeftInline(Bar);
		return Base;
	}

	/** The "|k" a name ends with ("" if none). */
	FString SlotOf(const FString& Name)
	{
		int32 Bar = INDEX_NONE;
		return Name.FindLastChar(TEXT('|'), Bar) ? Name.Mid(Bar + 1) : FString();
	}

	/**
	 * A section's texel density for the texture streamer (world size per UV unit), measured as the editor measures a
	 * static mesh's: per triangle sqrt(area / UV area), weighted by sqrt(area), the lowest and highest tenth left out.
	 * 0 when nothing can be measured. The editor measures it too (USkinnedAsset::InitResources, from the render data),
	 * a packaged game doesn't: there it was set to 1, and the streamer then wanted people's textures at their smallest
	 * mips however close they were.
	 */
	float SectionUVDensity(const FCEActorSection& S)
	{
		TArray<TPair<float, float>> Tris; // density, weight
		Tris.Reserve(S.Triangles.Num() / 3);
		for (int32 t = 0; t + 2 < S.Triangles.Num(); t += 3)
		{
			const int32 A = S.Triangles[t], B = S.Triangles[t + 1], C = S.Triangles[t + 2];
			if (!S.Positions.IsValidIndex(A) || !S.Positions.IsValidIndex(B) || !S.Positions.IsValidIndex(C)) continue;
			if (!S.UVs.IsValidIndex(A) || !S.UVs.IsValidIndex(B) || !S.UVs.IsValidIndex(C)) continue;
			const float Area = FVector3f::CrossProduct(S.Positions[B] - S.Positions[A], S.Positions[C] - S.Positions[A]).Size();
			const FVector2f U = S.UVs[B] - S.UVs[A], V = S.UVs[C] - S.UVs[A];
			const float UVArea = FMath::Abs(U.X * V.Y - U.Y * V.X);
			if (Area > UE_SMALL_NUMBER && UVArea > UE_SMALL_NUMBER) Tris.Emplace(FMath::Sqrt(Area / UVArea), FMath::Sqrt(Area));
		}
		Tris.Sort([](const TPair<float, float>& L, const TPair<float, float>& R) { return L.Key < R.Key; });
		const int32 Skip = FMath::FloorToInt(0.1f * float(Tris.Num()));
		double Sum = 0.0, Weight = 0.0;
		for (int32 i = Skip; i < Tris.Num() - Skip; ++i)
		{
			Sum += double(Tris[i].Key) * Tris[i].Value;
			Weight += Tris[i].Value;
		}
		return Weight > UE_SMALL_NUMBER ? float(Sum / Weight) : 0.f;
	}
}

FString UCEAssetCache::AssembleActorParts(const FString& SkeletonPath, TArray<FString>& Parts)
{
	const FCEActorModel* Skeleton = FindActorModel(SkeletonPath);
	if (!Skeleton || !Parts.ContainsByPredicate([&](const FString& P) { const FCEActorModel* M = FindActorModel(P); return M && M->ConnectChildren.Num(); }))
	{
		return SkeletonPath;
	}
	FString Key = TEXT("assembled:") + SkeletonPath;
	for (const FString& P : Parts) Key += TEXT("+") + P;
	if (const TArray<FString>* Done = AssembledParts.Find(Key))
	{
		Parts = *Done;
		return Key;
	}

	TUniquePtr<FCEActorModel> Out = MakeUnique<FCEActorModel>();
	Out->Nodes = Skeleton->Nodes;
	TMap<FString, int32> Index;
	for (int32 i = 0; i < Out->Nodes.Num(); ++i) Index.FindOrAdd(Out->Nodes[i].Name, i);
	struct FOpen { FString Name; int32 Node = 0; FNifTransform Local; bool bTaken = false; };
	TArray<FOpen> Open;
	auto Offer = [&](const FNifConnectPoint& P, const FString& NodeName, const FNifTransform& NodeFileWorld)
	{
		FOpen& O = Open.AddDefaulted_GetRef();
		O.Name = P.Name;
		const int32* At = NodeName.IsEmpty() ? nullptr : Index.Find(NodeName);
		O.Node = At ? *At : 0;
		O.Local = At ? Inverse(NodeFileWorld).Then(P.Transform) : P.Transform;
	};
	for (const FNifConnectPoint& P : Skeleton->ConnectParents)
	{
		const FNifNode* On = Skeleton->Nodes.FindByPredicate([&](const FNifNode& N) { return N.Name == P.Node; });
		Offer(P, On ? P.Node : FString(), On ? On->World : FNifTransform());
	}
	// What anyone offers: a part asking for nothing offered stands on the skeleton's origin, as the torso does.
	TSet<FString> Offered;
	for (const FNifConnectPoint& P : Skeleton->ConnectParents) Offered.Add(ConnectBase(P.Name));
	for (const FString& Path : Parts)
	{
		if (const FCEActorModel* M = FindActorModel(Path)) for (const FNifConnectPoint& P : M->ConnectParents) Offered.Add(ConnectBase(P.Name));
	}

	TArray<FString> Placed = Parts;
	TArray<TPair<FString, FString>> PartSlots;
	TArray<bool> bDone;
	bDone.SetNumZeroed(Parts.Num());
	for (int32 Pass = 0; Pass < 8; ++Pass)
	{
		bool bProgress = false;
		for (int32 i = 0; i < Parts.Num(); ++i)
		{
			const FCEActorModel* M = bDone[i] ? nullptr : FindActorModel(Parts[i]);
			if (!M) continue;
			const FString Child = M->ConnectChildren.Num() ? M->ConnectChildren[0] : FString();
			const FString Base = ConnectBase(Child);
			FOpen* Point = nullptr;
			if (!Child.IsEmpty() && Offered.Contains(Base))
			{
				Point = Open.FindByPredicate([&](const FOpen& O) { return !O.bTaken && ConnectBase(O.Name) == Base; });
				if (!Point) continue; // its host isn't placed yet
			}
			bDone[i] = true;
			bProgress = true;
			// Its slot: the point's ("P-ModSlotB|2"), else the node the point's on ("Arm1|1").
			FString Slot;
			if (Point)
			{
				Point->bTaken = true;
				Slot = SlotOf(Point->Name);
				if (Slot.IsEmpty()) Slot = SlotOf(Out->Nodes[Point->Node].Name);
			}
			auto Rename = [&](const FString& Name) { return !Slot.IsEmpty() && Name.EndsWith(TEXT("|0")) ? Name.LeftChop(1) + Slot : Name; };

			// Where it goes: its connect node onto the point; else the first bone it shares with what's placed.
			FNifTransform Placement;
			const FNifNode* ChildNode = Child.IsEmpty() ? nullptr : M->Nodes.FindByPredicate([&](const FNifNode& N) { return N.Name == Child; });
			if (Point && ChildNode)
			{
				const FNifTransform PointWorld = Out->Nodes[Point->Node].World.Then(Point->Local);
				Placement = PointWorld.Then(Inverse(ChildNode->World));
			}
			else
			{
				for (int32 n = 1; n < M->Nodes.Num(); ++n)
				{
					if (const int32* Have = Index.Find(Rename(M->Nodes[n].Name)))
					{
						Placement = Out->Nodes[*Have].World.Then(Inverse(M->Nodes[n].World));
						break;
					}
				}
			}
			// Its new bones, placed.
			for (int32 n = 1; n < M->Nodes.Num(); ++n)
			{
				const FNifNode& N = M->Nodes[n];
				const FString Name = Rename(N.Name);
				if (Index.Contains(Name)) continue;
				int32 Parent = 0;
				if (M->Nodes.IsValidIndex(N.Parent) && N.Parent > 0)
				{
					if (const int32* P = Index.Find(Rename(M->Nodes[N.Parent].Name))) Parent = *P;
				}
				else if (Point && &N == ChildNode)
				{
					Parent = Point->Node;
				}
				FNifNode& Added = Out->Nodes.AddDefaulted_GetRef();
				Added.Name = Name;
				Added.Parent = Parent;
				Added.World = Placement.Then(N.World);
				Added.Local = Inverse(Out->Nodes[Parent].World).Then(Added.World);
				Index.Add(Name, Out->Nodes.Num() - 1);
			}
			// (Offering points can move the list Point is in.)
			const FString PointName = Point ? Point->Name : FString(TEXT("the origin"));
			Point = nullptr;
			// The points it offers.
			for (const FNifConnectPoint& P : M->ConnectParents)
			{
				const FNifNode* On = M->Nodes.FindByPredicate([&](const FNifNode& N) { return N.Name == P.Node; });
				FNifConnectPoint Renamed = P;
				Renamed.Transform = Placement.Then(P.Transform);
				Offer(Renamed, On ? Rename(P.Node) : FString(), On ? Placement.Then(On->World) : FNifTransform());
			}
			// Its copy, renamed and moved where it goes.
			TUniquePtr<FCEActorModel> Copy = MakeUnique<FCEActorModel>(*M);
			// Its bones move with it (skinning compares them with the assembled skeleton's: left where the file had
			// them, the part would be moved a second time - Codsworth's shell floated above him, his eyes off to the side).
			for (FNifNode& N : Copy->Nodes)
			{
				N.Name = Rename(N.Name);
				N.World = Placement.Then(N.World);
			}
			for (FString& B : Copy->Bones) B = Rename(B);
			const FTransform Move = ToUnreal(Placement);
			for (FCEActorSection& S : Copy->Sections)
			{
				for (FVector3f& V : S.Positions) V = FVector3f(Move.TransformPosition(FVector(V)));
				for (FVector3f& V : S.Normals) V = FVector3f(Move.TransformVectorNoScale(FVector(V)));
				for (FVector4f& T : S.Tangents)
				{
					const FVector3f X(Move.TransformVectorNoScale(FVector(T.X, T.Y, T.Z)));
					T = FVector4f(X, T.W);
				}
			}
			Placed[i] = FString::Printf(TEXT("%s#%d@%s"), *Parts[i], i, *Key);
			PartSlots.Emplace(Parts[i], Slot);
			ActorModels.Add(Placed[i], MoveTemp(Copy));
			FBox3f Bounds(ForceInit);
			for (const FCEActorSection& S : ActorModels[Placed[i]]->Sections) for (const FVector3f& V : S.Positions) Bounds += V;
			UE_LOG(LogCEWorld, Verbose, TEXT("Assembly: %s on %s (slot %s), placed %s, bounds %s"), *Parts[i], *PointName, Slot.IsEmpty() ? TEXT("-") : *Slot,
				*ToUnreal(Placement).GetLocation().ToString(), *Bounds.ToString());
		}
		if (!bProgress) break;
	}
	for (int32 i = 0; i < Parts.Num(); ++i)
	{
		if (!bDone[i] && FindActorModel(Parts[i])) UE_LOG(LogCEWorld, Log, TEXT("Assembly: nowhere for %s to go"), *Parts[i]);
	}
	// The animation skeleton's bones no part brought (Mr Handy's palms: his hands are weapons, not parts), at rest under
	// their parents, so the animation moves them and what hangs from them (a held anim object's "Prn") has a place.
	// Havok's bone-local transforms are in the NIF's convention (both go through CEWorld::ToUnrealTransform).
	const FHavokSkeleton& Animation = AnimationSkeleton(SkeletonPath);
	int32 Added = 0;
	for (int32 Pass = 0; Pass < 4; ++Pass)
	{
		bool bMore = false;
		for (int32 b = 0; b < Animation.Bones.Num() && b < Animation.Parents.Num() && b < Animation.ReferencePose.Num(); ++b)
		{
			if (Index.Contains(Animation.Bones[b])) continue;
			const int32 HavokParent = Animation.Parents[b];
			const int32* Parent = Animation.Bones.IsValidIndex(HavokParent) ? Index.Find(Animation.Bones[HavokParent]) : nullptr;
			if (!Parent)
			{
				bMore = true;
				continue;
			}
			const FTransform3f& Rest = Animation.ReferencePose[b];
			FNifNode& Node = Out->Nodes.AddDefaulted_GetRef();
			Node.Name = Animation.Bones[b];
			Node.Parent = *Parent;
			Node.Local.Rotation = Rest.GetRotation();
			Node.Local.Translation = Rest.GetTranslation();
			Node.Local.Scale = Rest.GetScale3D().X;
			Node.World = Out->Nodes[*Parent].World.Then(Node.Local);
			Index.Add(Node.Name, Out->Nodes.Num() - 1);
			++Added;
		}
		if (!bMore) break;
	}
	if (Added) UE_LOG(LogCEWorld, Log, TEXT("Assembly: %s gains %d bones of its animation skeleton no part has"), *SkeletonPath, Added);
	ActorModels.Add(Key, MoveTemp(Out));
	AssembledParts.Add(Key, Placed);
	AssembledPartSlots.Add(Key, MoveTemp(PartSlots));
	Parts = Placed;
	return Key;
}

static TAutoConsoleVariable<bool> CVarBodyMorphLog(TEXT("ce.Body.MorphLog"), false,
	TEXT("Log each body morph (body slider) applied to a mesh: the morphs, vertices moved and how far, and in-place re-shapes."));

USkeletalMesh* UCEAssetCache::GetSkeletalMesh(const FString& ModelPath, const FString& SkeletonPath, const FString& ExpressionFile)
{
	check(IsInGameThread());
	const TSharedPtr<const FTriMorphs> Expressions = ExpressionFile.IsEmpty() ? nullptr : GetTriMorphs(ExpressionFile);
	const FString Key = ModelPath + TEXT("|") + SkeletonPath + (Expressions ? TEXT("|x:") + ExpressionFile : FString());
	if (const TObjectPtr<USkeletalMesh>* Found = SkeletalMeshes.Find(Key))
	{
		return *Found;
	}
	const FCEActorModel* Model = FindActorModel(ModelPath);
	const FCEActorModel* SkeletonModel = FindActorModel(SkeletonPath);
	if (!Model || !SkeletonModel || Model->Sections.Num() == 0 || SkeletonModel->Nodes.Num() == 0)
	{
		return nullptr;
	}
	if (UE_LOG_ACTIVE(LogCEWorld, VeryVerbose))
	{
		FString Names;
		for (const FNifNode& N : SkeletonModel->Nodes) Names += FString::Printf(TEXT(" %s<%d"), *N.Name, N.Parent);
		FString Own;
		for (const FNifNode& N : Model->Nodes) Own += FString::Printf(TEXT(" %s<%d%s"), *N.Name, N.Parent, Model->Bones.Contains(N.Name) ? TEXT("*") : TEXT(""));
		for (const FNifConnectPoint& P : Model->ConnectParents) Own += FString::Printf(TEXT(" [%s on %s at %s]"), *P.Name, *P.Node, *FVector(P.Transform.Translation).ToString());
		for (const FString& C : Model->ConnectChildren) Own += TEXT(" [child ") + C + TEXT("]");
		for (const FNifConnectPoint& P : SkeletonModel->ConnectParents) Names += FString::Printf(TEXT(" [%s on %s]"), *P.Name, *P.Node);
		UE_LOG(LogCEWorld, VeryVerbose, TEXT("Skeleton %s:%s | model %s:%s"), *SkeletonPath, *Names, *ModelPath, *Own);
	}
	USkeletalMesh* Mesh = BuildSkeletalMesh(*Model, *SkeletonModel, SkeletonPath, Expressions.Get());
	SkeletalMeshes.Add(Key, Mesh);
	NoteSkeletalMeshSource(Mesh, ModelPath, SkeletonPath, FString(), {}, ExpressionFile);
	UE_LOG(LogCEWorld, Log, TEXT("Skeletal mesh %s on %s: %d bones, %d sections"), *ModelPath, *SkeletonPath, Mesh->GetRefSkeleton().GetRawBoneNum(), Model->Sections.Num());
	return Mesh;
}

TSharedPtr<const FTriMorphs> UCEAssetCache::GetTriMorphs(const FString& DataPath)
{
	check(IsInGameThread());
	if (const TSharedPtr<const FTriMorphs>* Found = TriFiles.Find(DataPath)) return *Found;
	TSharedPtr<const FTriMorphs>& Slot = TriFiles.Add(DataPath);
	TArray64<uint8> Bytes;
	FString Error;
	TSharedPtr<FTriMorphs> Tri = MakeShared<FTriMorphs>();
	if (!GameData || !GameData->GetVfs().ReadFile(DataPath, Bytes, Error) || !CEData::ReadTri(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), *Tri, Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Morphs %s: %s"), *DataPath, *Error);
		return nullptr;
	}
	Slot = Tri;
	return Slot;
}

TSharedPtr<const FBodyTriMorphs> UCEAssetCache::GetBodyTriMorphs(const FString& DataPath)
{
	check(IsInGameThread());
	if (const TSharedPtr<const FBodyTriMorphs>* Found = BodyTriFiles.Find(DataPath)) return *Found;
	TSharedPtr<const FBodyTriMorphs>& Slot = BodyTriFiles.Add(DataPath);
	TArray64<uint8> Bytes;
	FString Error;
	TSharedPtr<FBodyTriMorphs> Tri = MakeShared<FBodyTriMorphs>();
	if (!GameData || !GameData->GetVfs().ReadFile(DataPath, Bytes, Error) || !CEData::ReadBodyTri(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), *Tri, Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Body morphs %s: %s"), *DataPath, *Error);
		return nullptr;
	}
	Slot = Tri;
	return Slot;
}

USkeletalMesh* UCEAssetCache::GetMorphedSkeletalMesh(const FString& ModelPath, const FString& SkeletonPath, const FString& MorphFile,
	TConstArrayView<TPair<FString, float>> Morphs, TConstArrayView<TPair<FString, float>> BodyMorphs, const FString& ExpressionFile)
{
	check(IsInGameThread());
	const FCEActorModel* Model = FindActorModel(ModelPath);
	const FCEActorModel* SkeletonModel = FindActorModel(SkeletonPath);
	if (!Model || !SkeletonModel || Model->Sections.Num() == 0 || SkeletonModel->Nodes.Num() == 0)
	{
		return GetSkeletalMesh(ModelPath, SkeletonPath, ExpressionFile);
	}
	const TSharedPtr<const FTriMorphs> Tri = MorphFile.IsEmpty() || Morphs.Num() == 0 ? nullptr : GetTriMorphs(MorphFile);
	const TSharedPtr<const FBodyTriMorphs> BodyTri = Model->BodyTri.IsEmpty() || BodyMorphs.Num() == 0 ? nullptr : GetBodyTriMorphs(Model->BodyTri);
	// Only morphs the files have, at a weight that shows.
	TArray<TPair<const TArray<FVector3f>*, float>> Apply;
	const TSharedPtr<const FTriMorphs> Expressions = ExpressionFile.IsEmpty() ? nullptr : GetTriMorphs(ExpressionFile);
	FString Key = ModelPath + TEXT("|") + SkeletonPath + (Expressions ? TEXT("|x:") + ExpressionFile : FString());
	if (Tri)
	{
		for (const TPair<FString, float>& M : Morphs)
		{
			const TArray<FVector3f>* Deltas = Tri->Morphs.Find(M.Key);
			if (!Deltas || FMath::Abs(M.Value) < 0.005f) continue;
			Apply.Emplace(Deltas, M.Value);
			Key += FString::Printf(TEXT("|%s=%.2f"), *M.Key, M.Value);
		}
	}
	// Body morphs, per shape (by its NIF name).
	TArray<TArray<TPair<const FBodyTriMorph*, float>>> BodyApply;
	BodyApply.SetNum(Model->Sections.Num());
	int32 NumBody = 0;
	if (BodyTri)
	{
		for (int32 i = 0; i < Model->Sections.Num(); ++i)
		{
			const TMap<FString, FBodyTriMorph>* Shape = BodyTri->Shapes.Find(Model->Sections[i].Shape);
			if (!Shape) continue;
			for (const TPair<FString, float>& M : BodyMorphs)
			{
				const FBodyTriMorph* Found = Shape->Find(M.Key);
				if (Found && FMath::Abs(M.Value) >= 0.005f) { BodyApply[i].Emplace(Found, M.Value); ++NumBody; }
			}
		}
		if (NumBody)
		{
			for (const TPair<FString, float>& M : BodyMorphs) Key += FString::Printf(TEXT("|b:%s=%.2f"), *M.Key, M.Value);
		}
	}
	if (Apply.Num() == 0 && NumBody == 0)
	{
		return GetSkeletalMesh(ModelPath, SkeletonPath, ExpressionFile);
	}
	if (const TObjectPtr<USkeletalMesh>* Found = MorphedMeshes.Find(Key))
	{
		USkeletalMesh* Mesh = *Found;
		MorphedMeshes.Remove(Key);
		MorphedMeshes.Add(Key, Mesh); // most recently used last
		return Mesh;
	}
	FCEActorModel Morphed = *Model;
	int32 Moved = 0, MovedVertices = 0;
	float Furthest = 0.f;
	for (int32 i = 0; i < Morphed.Sections.Num(); ++i)
	{
		FCEActorSection& S = Morphed.Sections[i];
		if (S.SourceVertex.Num() != S.Positions.Num()) continue;
		// Offsets per NIF vertex, game units.
		TArray<FVector3f> Offsets;
		Offsets.SetNumZeroed(S.ShapeVertices);
		bool bAny = false;
		// Face morphs move the shape the file was made for (same vertex count).
		if (Tri && Apply.Num() && S.ShapeVertices == Tri->NumVertices)
		{
			bAny = true;
			for (const TPair<const TArray<FVector3f>*, float>& A : Apply)
			{
				for (int32 v = 0; v < S.ShapeVertices && v < A.Key->Num(); ++v) Offsets[v] += (*A.Key)[v] * A.Value;
			}
		}
		for (const TPair<const FBodyTriMorph*, float>& A : BodyApply[i])
		{
			bAny = true;
			for (int32 k = 0; k < A.Key->Vertices.Num(); ++k)
			{
				if (Offsets.IsValidIndex(A.Key->Vertices[k])) Offsets[A.Key->Vertices[k]] += A.Key->Offsets[k] * A.Value;
			}
		}
		if (!bAny) continue;
		++Moved;
		for (int32 v = 0; v < S.Positions.Num(); ++v)
		{
			if (!Offsets.IsValidIndex(S.SourceVertex[v])) continue;
			const FVector3f Cm = CEWorld::ToUnrealDirection(Offsets[S.SourceVertex[v]]) * float(CEWorld::UnitsToCm);
			Furthest = FMath::Max(Furthest, Cm.Size());
			MovedVertices += Cm.SizeSquared() > 1e-8f;
			S.Positions[v] += Cm;
		}
	}
	if (CVarBodyMorphLog.GetValueOnGameThread() && NumBody)
	{
		FString Weights;
		for (int32 i = 0; i < BodyApply.Num(); ++i)
		{
			for (const TPair<const FBodyTriMorph*, float>& A : BodyApply[i]) Weights += FString::Printf(TEXT(" %s:%d verts x %.2f"), *Model->Sections[i].Shape, A.Key->Vertices.Num(), A.Value);
		}
		UE_LOG(LogCEWorld, Log, TEXT("Body morphs on %s (%s): %d applied, %d shapes and %d vertices moved, up to %.2f cm:%s"), *ModelPath, *Model->BodyTri, NumBody, Moved,
			MovedVertices, Furthest, *Weights);
	}
	else if (CVarBodyMorphLog.GetValueOnGameThread() && BodyMorphs.Num())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Body morphs on %s: none apply (body morph file: %s)"), *ModelPath, Model->BodyTri.IsEmpty() ? TEXT("none") : *Model->BodyTri);
	}
	UE_LOG(LogCEWorld, Verbose, TEXT("Morphs on %s: %d face, %d body, %d shapes moved, up to %.2f cm"), *ModelPath, Apply.Num(), NumBody, Moved, Furthest);
	if (Moved == 0)
	{
		return GetSkeletalMesh(ModelPath, SkeletonPath, ExpressionFile);
	}
	USkeletalMesh* Mesh = BuildSkeletalMesh(Morphed, *SkeletonModel, SkeletonPath, Expressions.Get());
	while (MorphedMeshes.Num() >= 96)
	{
		auto It = MorphedMeshes.CreateIterator();
		It.RemoveCurrent();
	}
	MorphedMeshes.Add(Key, Mesh);
	NoteSkeletalMeshSource(Mesh, ModelPath, SkeletonPath, MorphFile, Morphs, ExpressionFile);
	return Mesh;
}

void UCEAssetCache::NoteSkeletalMeshSource(USkeletalMesh* Mesh, const FString& Model, const FString& Skeleton, const FString& MorphFile,
	TConstArrayView<TPair<FString, float>> FaceMorphs, const FString& ExpressionFile)
{
	if (!Mesh) return;
	// (Morphed meshes come and go while sliders move: the entries of collected ones are dropped now and then.)
	if (SkeletalMeshSources.Num() >= 1024 && (SkeletalMeshSources.Num() & 255) == 0)
	{
		for (auto It = SkeletalMeshSources.CreateIterator(); It; ++It) if (!It->Key.ResolveObjectPtr()) It.RemoveCurrent();
	}
	FSkeletalMeshSource& Source = SkeletalMeshSources.FindOrAdd(TObjectKey<USkeletalMesh>(Mesh));
	Source.Model = Model;
	Source.Skeleton = Skeleton;
	Source.MorphFile = MorphFile;
	Source.ExpressionFile = ExpressionFile;
	Source.FaceMorphs = TArray<TPair<FString, float>>(FaceMorphs);
}

int32 UCEAssetCache::ReshapeBodyMorphs(AActor& Actor, TConstArrayView<FString> BodyModels, TConstArrayView<TPair<FString, float>> BodyMorphs)
{
	check(IsInGameThread());
	const double Start = FPlatformTime::Seconds();
	TMap<USkeletalMesh*, USkeletalMesh*> Swaps;
	TInlineComponentArray<USkeletalMeshComponent*> Parts(&Actor);
	int32 Changed = 0;
	for (USkeletalMeshComponent* Part : Parts)
	{
		USkeletalMesh* Old = Part ? Part->GetSkeletalMeshAsset() : nullptr;
		if (!Old) continue;
		USkeletalMesh** New = Swaps.Find(Old);
		if (!New)
		{
			USkeletalMesh* Shaped = Old;
			const FSkeletalMeshSource* Found = SkeletalMeshSources.Find(TObjectKey<USkeletalMesh>(Old));
			const FCEActorModel* Model = Found && BodyModels.Contains(Found->Model) ? FindActorModel(Found->Model) : nullptr;
			if (Model && !Model->BodyTri.IsEmpty())
			{
				const FSkeletalMeshSource Source = *Found; // (the map grows as meshes are made)
				if (USkeletalMesh* Made = GetMorphedSkeletalMesh(Source.Model, Source.Skeleton, Source.MorphFile, Source.FaceMorphs, BodyMorphs, Source.ExpressionFile)) Shaped = Made;
			}
			New = &Swaps.Add(Old, Shaped);
		}
		if (*New == Old) continue;
		// (Not re-posed: the pose, the animation instance and the part's materials stay; the same skeleton.)
		Part->SetSkeletalMeshAsset(*New);
		++Changed;
	}
	if (CVarBodyMorphLog.GetValueOnGameThread())
	{
		FString Values;
		for (const TPair<FString, float>& M : BodyMorphs) Values += FString::Printf(TEXT(" %s=%.2f"), *M.Key, M.Value);
		UE_LOG(LogCEWorld, Log, TEXT("Body morphs: %s re-shaped in place, %d of %d parts changed mesh (%.1f ms):%s"), *Actor.GetName(), Changed, Parts.Num(),
			(FPlatformTime::Seconds() - Start) * 1000.0, Values.IsEmpty() ? TEXT(" none") : *Values);
	}
	return Changed;
}

USkeletalMesh* UCEAssetCache::BuildSkeletalMesh(const FCEActorModel& ModelRef, const FCEActorModel& SkeletonModelRef, const FString& SkeletonPath,
	const FTriMorphs* Expressions)
{
	const FCEActorModel* Model = &ModelRef;
	const FCEActorModel* SkeletonModel = &SkeletonModelRef;
	USkeletalMesh* Mesh = NewObject<USkeletalMesh>(this, NAME_None, RF_Transient);
	FReferenceSkeleton RefSkeleton;
	BuildRefSkeleton(*SkeletonModel, *Model, RefSkeleton);
	Mesh->SetRefSkeleton(RefSkeleton);
	const int32 NumBones = RefSkeleton.GetRawBoneNum();

	TObjectPtr<USkeleton>& Skeleton = Skeletons.FindOrAdd(SkeletonPath);
	if (!Skeleton)
	{
		Skeleton = NewObject<USkeleton>(this, NAME_None, RF_Transient);
	}
	Skeleton->MergeAllBonesToBoneTree(Mesh, false);
	Mesh->SetSkeleton(Skeleton);
	Mesh->CalculateInvRefMatrices();

	// Model bone -> ref skeleton index (bones the skeleton lacks and nothing placed fall back to the root).
	TArray<FBoneIndexType> BoneOf;
	for (const FString& Bone : Model->Bones)
	{
		const int32 Found = RefSkeleton.FindRawBoneIndex(FName(*Bone));
		BoneOf.Add(FBoneIndexType(Found == INDEX_NONE ? 0 : Found));
	}

	// A model made away from the skeleton (an animation object: the Pip-Boy's data cord has AnimObjectR1 12 units out
	// from its root, not at the hand) is bound as the game binds it: each vertex goes with its bones from where the
	// model has them to where the skeleton does at rest. Without this it's drawn bunched round the skeleton's root.
	// Only when most of its bones are elsewhere: clothes and bodies are made on the skeleton, and the few bones they
	// place a little differently (physics bones) stay as drawn.
	TArray<FTransform> Rebind;
	Rebind.Init(FTransform::Identity, Model->Bones.Num());
	int32 Rebound = 0;
	{
		TArray<FTransform> RefSpace;
		const TArray<FTransform>& Pose = RefSkeleton.GetRawRefBonePose();
		RefSpace.SetNum(NumBones);
		for (int32 b = 0; b < NumBones; ++b)
		{
			const int32 Parent = RefSkeleton.GetRawParentIndex(b);
			RefSpace[b] = Parent == INDEX_NONE ? Pose[b] : Pose[b] * RefSpace[Parent];
		}
		int32 Candidates = 0;
		TSet<FString> SkeletonBones;
		for (const FNifNode& Node : SkeletonModel->Nodes) SkeletonBones.Add(Node.Name);
		for (int32 mb = 0; mb < Model->Bones.Num(); ++mb)
		{
			const FString& Name = Model->Bones[mb];
			if (!SkeletonBones.Contains(Name) || !RefSpace.IsValidIndex(BoneOf[mb])) continue;
			const FNifNode* Node = Model->Nodes.FindByPredicate([&](const FNifNode& N) { return N.Name == Name; });
			if (!Node) continue;
			++Candidates;
			const FTransform Delta = ToUnreal(Node->World).Inverse() * RefSpace[BoneOf[mb]];
			if (Delta.GetLocation().Size() < 0.5 && Delta.GetRotation().AngularDistance(FQuat::Identity) < FMath::DegreesToRadians(1.0)) continue;
			Rebind[mb] = Delta;
			++Rebound;
		}
		if (Rebound * 2 <= Candidates)
		{
			Rebound = 0;
			Rebind.Init(FTransform::Identity, Model->Bones.Num());
		}
	}
	if (Rebound) UE_LOG(LogCEWorld, Log, TEXT("Skeletal mesh on %s: %d of its %d bones placed elsewhere in the model than on the skeleton; bound to the skeleton's"), *SkeletonPath, Rebound, Model->Bones.Num());

	Mesh->AllocateResourceForRendering();
	FSkeletalMeshRenderData* RenderData = Mesh->GetResourceForRendering();
	FSkeletalMeshLODRenderData* Lod = new FSkeletalMeshLODRenderData();
	RenderData->LODRenderData.Add(Lod);

	int32 NumVertices = 0;
	for (const FCEActorSection& S : Model->Sections) NumVertices += S.Positions.Num();
	Lod->StaticVertexBuffers.PositionVertexBuffer.Init(NumVertices);
	Lod->StaticVertexBuffers.StaticMeshVertexBuffer.Init(NumVertices, 1);
	TArray<FColor> Colors;
	TArray<FSkinWeightInfo> Weights;
	Weights.SetNumZeroed(NumVertices);
	TArray<uint32> Indices;
	TArray<FSkeletalMaterial> SlotMaterials;
	FBox3f Bounds(ForceInit);
	TArray<FBoneIndexType> AllBones;
	for (int32 b = 0; b < NumBones; ++b) AllBones.Add(FBoneIndexType(b));

	int32 Base = 0;
	for (int32 s = 0; s < Model->Sections.Num(); ++s)
	{
		const FCEActorSection& S = Model->Sections[s];
		FSkelMeshRenderSection& Section = Lod->RenderSections.AddDefaulted_GetRef();
		Section.MaterialIndex = uint16(s);
		Section.BaseIndex = uint32(Indices.Num());
		Section.NumTriangles = uint32(S.Triangles.Num() / 3);
		Section.BaseVertexIndex = uint32(Base);
		Section.NumVertices = uint32(S.Positions.Num());
		Section.MaxBoneInfluences = 4;
		// The section's bone map holds just the bones its vertices use (face-bone skeletons have over 256 bones, more
		// than one map can index with bytes); weights index into it.
		TMap<FBoneIndexType, uint16> LocalBone;
		auto Local = [&](FBoneIndexType Bone) -> uint16
		{
			if (const uint16* Found = LocalBone.Find(Bone)) return *Found;
			const uint16 Index = uint16(Section.BoneMap.Add(Bone));
			LocalBone.Add(Bone, Index);
			return Index;
		};
		Section.DuplicatedVerticesBuffer.Init(S.Positions.Num(), TMap<int32, TArray<int32>>());
		for (int32 v = 0; v < S.Positions.Num(); ++v)
		{
			const int32 V = Base + v;
			FVector3f Position = S.Positions[v];
			FVector3f Z = S.Normals[v];
			FVector3f X(S.Tangents[v]);
			if (Rebound)
			{
				const FCEBoneWeights& BW = S.Weights[v];
				FVector Moved = FVector::ZeroVector;
				float Total = 0.f;
				int32 Strong = 0;
				for (int32 k = 0; k < 4; ++k)
				{
					if (BW.Weights[k] <= 0.f) continue;
					const FTransform& D = Rebind.IsValidIndex(BW.Bones[k]) ? Rebind[BW.Bones[k]] : FTransform::Identity;
					Moved += D.TransformPosition(FVector(Position)) * BW.Weights[k];
					Total += BW.Weights[k];
					if (BW.Weights[k] > BW.Weights[Strong]) Strong = k;
				}
				if (Total > 0.f)
				{
					Position = FVector3f(Moved / Total);
					const FQuat Turn = Rebind.IsValidIndex(BW.Bones[Strong]) ? Rebind[BW.Bones[Strong]].GetRotation() : FQuat::Identity;
					Z = FVector3f(Turn.RotateVector(FVector(Z)));
					X = FVector3f(Turn.RotateVector(FVector(X)));
				}
			}
			Lod->StaticVertexBuffers.PositionVertexBuffer.VertexPosition(V) = Position;
			Bounds += Position;
			const FVector3f Y = FVector3f::CrossProduct(Z, X) * (S.Tangents[v].W < 0.f ? -1.f : 1.f);
			Lod->StaticVertexBuffers.StaticMeshVertexBuffer.SetVertexTangents(V, X, Y, Z);
			Lod->StaticVertexBuffers.StaticMeshVertexBuffer.SetVertexUV(V, 0, S.UVs[v]);
			Colors.Add(S.Colors[v]);
			// Weights as 16-bit fractions summing to exactly 65535.
			const FCEBoneWeights& W = S.Weights[v];
			FSkinWeightInfo& Info = Weights[V];
			int32 Left = 65535, Strongest = 0;
			for (int32 k = 0; k < 4; ++k)
			{
				Info.InfluenceBones[k] = W.Weights[k] > 0.f ? Local(BoneOf.IsValidIndex(W.Bones[k]) ? BoneOf[W.Bones[k]] : 0) : 0;
				Info.InfluenceWeights[k] = uint16(FMath::Clamp(FMath::RoundToInt(W.Weights[k] * 65535.f), 0, 65535));
				Left -= Info.InfluenceWeights[k];
				if (W.Weights[k] > W.Weights[Strongest]) Strongest = k;
			}
			if (W.Weights[Strongest] <= 0.f)
			{
				Info.InfluenceBones[0] = Local(0); // unskinned shape in a skinned model: on the root
				Info.InfluenceWeights[0] = 65535;
			}
			else
			{
				Info.InfluenceWeights[Strongest] = uint16(FMath::Clamp(int32(Info.InfluenceWeights[Strongest]) + Left, 0, 65535));
			}
		}
		for (const int32 T : S.Triangles) Indices.Add(uint32(Base + T));
		Base += S.Positions.Num();
		SlotMaterials.Add(FSkeletalMaterial(S.Material, FName(*FString::Printf(TEXT("%s_%d"), *S.Shape, s))));
		// (Needed set in a packaged game: the streamer's lookup ensures it is.)
		const float Density = SectionUVDensity(S);
		if (Density > 0.f || !FPlatformProperties::HasEditorOnlyData()) SlotMaterials.Last().UVChannelData = FMeshUVChannelInfo(Density > 0.f ? Density : 1.f);
	}
	Lod->StaticVertexBuffers.ColorVertexBuffer.InitFromColorArray(Colors);
	Lod->SkinWeightVertexBuffer.SetMaxBoneInfluences(4);
	int32 LargestMap = 0;
	for (const FSkelMeshRenderSection& Section : Lod->RenderSections) LargestMap = FMath::Max(LargestMap, Section.BoneMap.Num());
	Lod->SkinWeightVertexBuffer.SetUse16BitBoneIndex(LargestMap > 256);
	// Weights are 16-bit fractions (the buffer otherwise keeps 8 bits, which garbles blended weights).
	Lod->SkinWeightVertexBuffer.SetUse16BitBoneWeight(true);
	Lod->SkinWeightVertexBuffer = Weights;
	Lod->MultiSizeIndexContainer.RebuildIndexBuffer(sizeof(uint32), Indices);
	Lod->ActiveBoneIndices = AllBones;
	Lod->RequiredBones = AllBones;

	Mesh->ResetLODInfo();
	FSkeletalMeshLODInfo& Info = Mesh->AddLODInfo();
	Info.ScreenSize = 1.f;
	Info.LODHysteresis = 0.f;
	Info.bAllowCPUAccess = false;
	for (int32 s = 0; s < SlotMaterials.Num(); ++s) Info.LODMaterialMap.Add(s);
	Mesh->SetMaterials(SlotMaterials);
	Mesh->SetHasVertexColors(true);
	const FBox Box(Bounds);
	Mesh->SetImportedBounds(FBoxSphereBounds(Box.ExpandBy(10.0)));
	// Expression morphs as morph targets (before the render resources, which build their GPU data from them): each moves
	// the shapes its file was made for (same vertex count), per render vertex from its NIF vertex.
	if (Expressions)
	{
		int32 Targets = 0;
		for (const TPair<FString, TArray<FVector3f>>& Morph : Expressions->Morphs)
		{
			TArray<FMorphTargetDelta> Deltas;
			TArray<int32> Sections;
			int32 SectionBase = 0;
			for (int32 s = 0; s < Model->Sections.Num(); ++s)
			{
				const FCEActorSection& S = Model->Sections[s];
				const int32 Before = Deltas.Num();
				if (S.ShapeVertices == Expressions->NumVertices && S.SourceVertex.Num() == S.Positions.Num())
				{
					for (int32 v = 0; v < S.Positions.Num(); ++v)
					{
						const int32 Source = S.SourceVertex[v];
						if (!Morph.Value.IsValidIndex(Source)) continue;
						const FVector3f Cm = CEWorld::ToUnrealDirection(Morph.Value[Source]) * float(CEWorld::UnitsToCm);
						if (Cm.SizeSquared() < 1e-6f) continue;
						FMorphTargetDelta& D = Deltas.AddDefaulted_GetRef();
						D.PositionDelta = Cm;
						D.SourceIdx = uint32(SectionBase + v);
					}
				}
				if (Deltas.Num() > Before) Sections.Add(s);
				SectionBase += S.Positions.Num();
			}
			if (Deltas.Num() == 0) continue;
			UMorphTarget* Target = NewObject<UMorphTarget>(Mesh, FName(*Morph.Key));
			FMorphTargetLODModel& Lod0 = Target->GetMorphLODModels().AddDefaulted_GetRef();
			Lod0.NumBaseMeshVerts = NumVertices;
			Lod0.SectionIndices = MoveTemp(Sections);
			Lod0.NumVertices = Deltas.Num();
			Lod0.Vertices = MoveTemp(Deltas);
			Mesh->GetMorphTargets().Add(Target);
			++Targets;
		}
		Mesh->InitMorphTargets();
		UE_LOG(LogCEWorld, Verbose, TEXT("Skeletal mesh on %s: %d expression morph targets"), *SkeletonPath, Targets);
	}
	Mesh->InitResources();
	return Mesh;
}

static TAutoConsoleVariable<FString> CVarDumpClip(TEXT("ce.Anim.DumpClip"), TEXT(""), TEXT("Animations whose path contains this: log their first frame against the skeleton's rest pose."));

TSharedPtr<const FCEAnimClip> UCEAssetCache::GetAnimation(const FString& AnimationPath, const FString& SkeletonPath)
{
	check(IsInGameThread());
	const FString Key = AnimationPath + TEXT("|") + SkeletonPath;
	if (const TSharedPtr<const FCEAnimClip>* Found = Animations.Find(Key))
	{
		return *Found;
	}
	TSharedPtr<const FCEAnimClip>& Slot = Animations.Add(Key);
	const FDataVfs& Vfs = GameData->GetVfs();
	FString Error;

	TArray64<uint8> Bytes;
	FHavokAnimation Anim;
	const double Start = FPlatformTime::Seconds();
	if (!Vfs.ReadFile(AnimationPath, Bytes, Error) || !CEData::ReadHavokAnimation(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), Anim, Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Animation %s: %s"), *AnimationPath, *Error);
		return nullptr;
	}
	// The skeleton's bone names, from the skeleton.hkx next to skeleton.nif. A clip from another creature's folder (a
	// shared behaviour graph: the tentacle mod's runs the eyebot's, which plays the eyebot's clips) names its tracks by
	// that creature's skeleton; they then reach only the bones this one shares by name (by index they bent the tentacle
	// over: the eyebot's 13 tracks landed on its first 13 bones).
	const FHavokSkeleton* Skeleton = &AnimationSkeleton(SkeletonPath);
	const FHavokSkeleton* ActorSkeleton = Skeleton;
	{
		auto ActorFolder = [](const FString& Path) -> FString
		{
			FString P = Path.ToLower();
			P.ReplaceInline(TEXT("\\"), TEXT("/"));
			const int32 At = P.Find(TEXT("actors/"));
			if (At == INDEX_NONE) return FString();
			FString Rest = P.Mid(At + 7);
			int32 Slash;
			return Rest.FindChar(TEXT('/'), Slash) ? P.Left(At + 7 + Slash) : FString();
		};
		const FString ClipFolder = ActorFolder(AnimationPath), SkeletonFolder = ActorFolder(SkeletonPath);
		if (!ClipFolder.IsEmpty() && !SkeletonFolder.IsEmpty() && ClipFolder != SkeletonFolder && !ClipFolder.EndsWith(TEXT("/shared")))
		{
			const FString Own = ClipFolder + TEXT("/characterassets/skeleton.nif");
			if (GameData->GetVfs().Exists(FPaths::ChangeExtension(Own, TEXT("hkx"))))
			{
				// ... unless it fits this one's bones better: AAF packs keep creature clips under the human's folder
				// (actors/character/animations/<pack>/handyrobot: Codsworth's 106 tracks were named by the human's
				// bones and moved nothing). Bones keep their lengths, so the first frame's offsets tell whose it is.
				const FHavokSkeleton& ClipSkeleton = AnimationSkeleton(Own);
				auto Fit = [&Anim](const FHavokSkeleton& S)
				{
					int32 Matches = 0;
					for (int32 t = 0; t < Anim.NumTracks && Anim.NumFrames > 0; ++t)
					{
						const int32 Bone = Anim.TrackToBone.IsValidIndex(t) ? Anim.TrackToBone[t] : INDEX_NONE;
						if (!S.ReferencePose.IsValidIndex(Bone)) continue;
						const FVector3f Rest = S.ReferencePose[Bone].GetTranslation(), Now = Anim.Pose(0, t).GetTranslation();
						if (FVector3f::Dist(Rest, Now) <= FMath::Max(0.05f, 0.05f * Rest.Size())) ++Matches;
					}
					return Matches;
				};
				if (ClipSkeleton.Bones.Num() && Fit(ClipSkeleton) >= Fit(*ActorSkeleton)) Skeleton = &ClipSkeleton;
			}
		}
	}

	TSharedRef<FCEAnimClip> Clip = MakeShared<FCEAnimClip>();
	Clip->Path = AnimationPath;
	Clip->Duration = Anim.Duration;
	Clip->FrameDuration = Anim.FrameDuration;
	Clip->NumFrames = Anim.NumFrames;
	Clip->AdditiveMode = Anim.BlendHint;
	for (int32 t = 0; t < Anim.NumTracks; ++t)
	{
		const int32 Bone = Anim.TrackToBone[t];
		Clip->TrackBones.Add(Skeleton->Bones.IsValidIndex(Bone) ? FName(*Skeleton->Bones[Bone]) : NAME_None);
	}
	if (Skeleton != ActorSkeleton)
	{
		// Another creature's clip moves this one only if it's mostly made of bones this one has (the eyebot's hover, on
		// the tentacle, matched just its Root and COM and tipped it over); else it plays on nothing (timing, events).
		int32 Shared = 0;
		for (const FName& Name : Clip->TrackBones)
		{
			if (!Name.IsNone() && ActorSkeleton->Bones.ContainsByPredicate([&](const FString& B) { return Name == FName(*B); })) ++Shared;
		}
		if (Shared * 2 < Clip->TrackBones.Num())
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Animation %s: %d of %d tracks name bones of %s; not applied to it"), *AnimationPath, Shared, Clip->TrackBones.Num(), *SkeletonPath);
			for (FName& Name : Clip->TrackBones) Name = NAME_None;
		}
	}
	if (const FString Dump = CVarDumpClip.GetValueOnGameThread(); !Dump.IsEmpty() && AnimationPath.Contains(Dump))
	{
		// The first frame of each track against the skeleton's rest pose (game space, bone-local).
		// (The first dozen, the arms, and every helper bone: "_skin" ones a body's weighted to.)
		for (int32 t = 0; t < Anim.NumTracks; ++t)
		{
			const int32 Bone = Anim.TrackToBone[t];
			if (t >= 12 && !(Skeleton->Bones.IsValidIndex(Bone) && (Skeleton->Bones[Bone].EndsWith(TEXT("_skin")) || Skeleton->Bones[Bone].Contains(TEXT("Arm_"))))) continue;
			const FTransform3f& F = Anim.Pose(0, t);
			const FTransform3f Rest = Skeleton->ReferencePose.IsValidIndex(Bone) ? Skeleton->ReferencePose[Bone] : FTransform3f::Identity;
			const FTransform3f& Mid = Anim.Pose(Anim.NumFrames / 2, t);
			UE_LOG(LogCEWorld, Log, TEXT("Clip %s track %d bone %d %s: frame 0 at %s turn %s scale %s; mid at %s scale %s; rest at %s turn %s scale %s"), *FPaths::GetBaseFilename(AnimationPath), t, Bone,
				Skeleton->Bones.IsValidIndex(Bone) ? *Skeleton->Bones[Bone] : TEXT("?"), *F.GetTranslation().ToString(), *F.GetRotation().Rotator().ToString(), *F.GetScale3D().ToString(),
				*Mid.GetTranslation().ToString(), *Mid.GetScale3D().ToString(),
				*Rest.GetTranslation().ToString(), *Rest.GetRotation().Rotator().ToString(), *Rest.GetScale3D().ToString());
		}
	}
	Clip->Frames.Reserve(Anim.Frames.Num());
	for (const FTransform3f& T : Anim.Frames)
	{
		// Bone-local, game space -> Unreal space the way the reference skeleton was built (CEWorld::ToUnrealTransform).
		const FVector3f S = T.GetScale3D();
		FTransform U = CEWorld::ToUnrealTransform(T.GetRotation(), T.GetTranslation(), 1.f);
		U.SetScale3D(FVector(S));
		Clip->Frames.Add(U);
	}
	if (Anim.RootMotion.Num() >= 2 && Anim.Duration > 0.f)
	{
		const FVector4f Travel = Anim.RootMotion.Last() - Anim.RootMotion[0];
		Clip->Speed = float(FVector2D(Travel.X, Travel.Y).Size() * CEWorld::UnitsToCm / Anim.Duration);
		// Game space (Y forward, heading in radians) -> the actor's Unreal space (X forward, yaw in degrees), so a clip's
		// motion applies straight onto an actor transform.
		Clip->RootMotion.Reserve(Anim.RootMotion.Num());
		for (const FVector4f& M : Anim.RootMotion)
		{
			Clip->RootMotion.Emplace(float(M.Y * CEWorld::UnitsToCm), float(M.X * CEWorld::UnitsToCm), float(M.Z * CEWorld::UnitsToCm),
				-FMath::RadiansToDegrees(M.W));
		}
	}
	for (const TPair<float, FString>& A : Anim.Annotations) Clip->Annotations.Emplace(A.Key, FName(*A.Value));
	UE_LOG(LogCEWorld, Verbose, TEXT("Animation %s: %d tracks, %d frames, %.2f s, %.0f cm/s (decoded in %.1f ms)"), *AnimationPath, Anim.NumTracks, Anim.NumFrames,
		Anim.Duration, Clip->Speed, (FPlatformTime::Seconds() - Start) * 1000.0);
	Slot = Clip;
	return Slot;
}

const FHavokSkeleton& UCEAssetCache::AnimationSkeleton(const FString& SkeletonPath)
{
	FString HkxPath = FPaths::ChangeExtension(SkeletonPath, TEXT("hkx"));
	// A face-bones skeleton (skeleton_facebones.nif) animates as its plain one: only the NIF has the extra face bones.
	if (!GameData->GetVfs().Exists(HkxPath))
	{
		const FString Plain = HkxPath.Replace(TEXT("_female_facebones."), TEXT(".")).Replace(TEXT("_facebones."), TEXT("."));
		if (Plain != HkxPath && GameData->GetVfs().Exists(Plain)) HkxPath = Plain;
	}
	TSharedPtr<const FHavokSkeleton>& Skeleton = AnimationSkeletons.FindOrAdd(HkxPath);
	if (!Skeleton)
	{
		TArray64<uint8> Bytes;
		FString Error;
		TSharedRef<FHavokSkeleton> Read = MakeShared<FHavokSkeleton>();
		if (!GameData->GetVfs().ReadFile(HkxPath, Bytes, Error)
			|| !CEData::ReadHavokSkeleton(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), *Read, Error))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Animation skeleton %s: %s"), *HkxPath, *Error);
		}
		Skeleton = Read;
	}
	return *Skeleton;
}

TSharedPtr<const TArray<FName>> UCEAssetCache::GetAnimationBones(const FString& SkeletonPath)
{
	check(IsInGameThread());
	TSharedPtr<const TArray<FName>>& Bones = AnimationBones.FindOrAdd(SkeletonPath);
	if (!Bones)
	{
		TSharedRef<TArray<FName>> Names = MakeShared<TArray<FName>>();
		for (const FString& Bone : AnimationSkeleton(SkeletonPath).Bones) Names->Add(FName(*Bone));
		Bones = Names;
	}
	return Bones;
}

TSharedPtr<const FCEBoneChain> UCEAssetCache::GetBoneChain(const FString& SkeletonPath, FName Bone)
{
	check(IsInGameThread());
	const FString Key = SkeletonPath + TEXT("|") + Bone.ToString();
	if (const TSharedPtr<const FCEBoneChain>* Found = BoneChains.Find(Key)) return *Found;
	TSharedPtr<const FCEBoneChain>& Slot = BoneChains.Add(Key);
	const FHavokSkeleton& Skeleton = AnimationSkeleton(SkeletonPath);
	int32 At = Skeleton.Bones.IndexOfByKey(Bone.ToString());
	if (At == INDEX_NONE) return nullptr;
	TSharedRef<FCEBoneChain> Chain = MakeShared<FCEBoneChain>();
	for (int32 Guard = 0; At != INDEX_NONE && Guard < 256; ++Guard)
	{
		Chain->Names.Add(FName(*Skeleton.Bones[At]));
		const FTransform3f T = Skeleton.ReferencePose.IsValidIndex(At) ? Skeleton.ReferencePose[At] : FTransform3f::Identity;
		FTransform U = CEWorld::ToUnrealTransform(T.GetRotation(), T.GetTranslation(), 1.f);
		U.SetScale3D(FVector(T.GetScale3D()));
		Chain->Rest.Add(U);
		At = Skeleton.Parents.IsValidIndex(At) ? Skeleton.Parents[At] : INDEX_NONE;
	}
	Slot = Chain;
	return Slot;
}

TSharedPtr<const FHavokBehaviorGraph> UCEAssetCache::GetBehaviorGraph(const FString& DataPath)
{
	check(IsInGameThread());
	if (const TSharedPtr<const FHavokBehaviorGraph>* Found = BehaviorGraphs.Find(DataPath)) return *Found;
	TSharedPtr<const FHavokBehaviorGraph>& Slot = BehaviorGraphs.Add(DataPath);
	TArray64<uint8> Bytes;
	FString Error;
	TSharedRef<FHavokBehaviorGraph> Graph = MakeShared<FHavokBehaviorGraph>();
	if (!GameData->GetVfs().ReadFile(DataPath, Bytes, Error)
		|| !CEData::ReadHavokBehavior(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), *Graph, Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Behaviour %s: %s"), *DataPath, *Error);
		return nullptr;
	}
	for (const FString& Warning : Graph->Warnings) UE_LOG(LogCEWorld, Log, TEXT("Behaviour %s: %s"), *DataPath, *Warning);
	UE_LOG(LogCEWorld, Log, TEXT("Behaviour %s: %d nodes, %d events, %d variables"), *DataPath, Graph->Nodes.Num(), Graph->Events.Num(), Graph->Variables.Num());
	Slot = Graph;
	return Slot;
}

TSharedPtr<const FHavokCharacter> UCEAssetCache::GetBehaviorCharacter(const FString& ProjectPath)
{
	check(IsInGameThread());
	if (const TSharedPtr<const FHavokCharacter>* Found = BehaviorCharacters.Find(ProjectPath)) return *Found;
	TSharedPtr<const FHavokCharacter>& Slot = BehaviorCharacters.Add(ProjectPath);
	const FDataVfs& Vfs = GameData->GetVfs();
	TArray64<uint8> Bytes;
	FString Error;
	TArray<FString> Characters;
	TSharedRef<FHavokCharacter> Character = MakeShared<FHavokCharacter>();
	const FString Folder = FPaths::GetPath(ProjectPath) + TEXT("/");
	auto Path = [&](const FString& Relative)
	{
		FString P = (Folder + Relative).Replace(TEXT("\\"), TEXT("/")).ToLower();
		FPaths::CollapseRelativeDirectories(P);
		return P;
	};
	if (!Vfs.ReadFile(ProjectPath, Bytes, Error) || !CEData::ReadHavokProject(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), Characters, Error)
		|| (Characters.IsEmpty() && (Error = TEXT("project has no character"), true))
		|| !Vfs.ReadFile(Path(Characters[0]), Bytes, Error)
		|| !CEData::ReadHavokCharacter(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), *Character, Error))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("Behaviour project %s: %s"), *ProjectPath, *Error);
		return nullptr;
	}
	// Paths relative to the project's folder, as data paths.
	Character->BehaviorFilename = Path(Character->BehaviorFilename);
	Slot = Character;
	return Slot;
}
