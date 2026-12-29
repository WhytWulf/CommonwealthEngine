// SPDX-License-Identifier: MIT
#include "CEWorld/CEShotEffects.h"
#include "CEWorld/CELocalLightFog.h"
#include "CEWorld/CEParticleComponent.h"
#include "CEData/MaterialFile.h"
#include "Components/DecalComponent.h"
#include "Components/PointLightComponent.h"
#include "Engine/HitResult.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "CEData/FormDatabase.h"
#include "CEData/NifFile.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "Materials/MaterialInterface.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Engine/GameInstance.h"
#include "HAL/IConsoleManager.h"

namespace
{
	/** How fast a tracer travels (slower than a real round, so it reads), and how long its streak is (cm). */
	TAutoConsoleVariable<float> CVarTracerSpeed(TEXT("ce.Fx.TracerSpeed"), 30000.f, TEXT("How fast shots' tracers streak (cm/s); low to look at them."));
	constexpr double TracerLength = 260.0;
	constexpr double FlashSeconds = 0.05;
	const TCHAR* const TracerMaterialPath = TEXT("/CEWorld/Materials/M_CE_Tracer.M_CE_Tracer");
	const TCHAR* const FlamerSystemPath = TEXT("/CEWorld/Effects/NS_CE_Flamer.NS_CE_Flamer");
	const TCHAR* const DecalMaterialPath = TEXT("/CEWorld/Materials/M_CE_Decal.M_CE_Decal");
	const TCHAR* const DustSystemPath = TEXT("/CEWorld/Effects/NS_CE_ImpactDust.NS_CE_ImpactDust");
	const TCHAR* const SparksSystemPath = TEXT("/CEWorld/Effects/NS_CE_ImpactSparks.NS_CE_ImpactSparks");
	TAutoConsoleVariable<int32> CVarImpactDecals(TEXT("ce.Fx.ImpactDecals"), 150, TEXT("Most bullet holes and other impact marks kept (the oldest go first; 0: none)."));
	TAutoConsoleVariable<float> CVarImpactDecalSeconds(TEXT("ce.Fx.ImpactDecalSeconds"), 300.f, TEXT("Seconds an impact mark stays before it fades."));
	TAutoConsoleVariable<float> CVarImpactDecalScale(TEXT("ce.Fx.ImpactDecalScale"), 1.f, TEXT("Impact marks' size, times the game's."));
	TAutoConsoleVariable<float> CVarImpactPuffScale(TEXT("ce.Fx.ImpactPuffScale"), 1.f, TEXT("Impact puffs' (dust, sparks) size."));
	TAutoConsoleVariable<float> CVarImpactPuffSeconds(TEXT("ce.Fx.ImpactPuffSeconds"), 0.06f, TEXT("How long an impact puff spawns for."));
	TAutoConsoleVariable<FString> CVarImpactPuffSystem(TEXT("ce.Fx.ImpactPuffSystem"), TEXT(""), TEXT("Debug: the Niagara system impacts puff instead (object path)."));
	TAutoConsoleVariable<float> CVarImpactBehind(TEXT("ce.Fx.ImpactBehind"), 300.f, TEXT("A round striking a character: how far behind it (cm) its splatter may land on a wall or the ground."));
	TAutoConsoleVariable<float> CVarImpactSplashScale(TEXT("ce.Fx.ImpactSplashScale"), 1.f, TEXT("Size of impacts' splash meshes (blood) over the game's."));
	TAutoConsoleVariable<bool> CVarImpactParticles(TEXT("ce.Fx.ImpactParticles"), true, TEXT("Impacts with particle models of their own (blood sprays) play them."));
	TAutoConsoleVariable<bool> CVarImpactLog(TEXT("ce.Fx.ImpactLog"), false, TEXT("Log each impact: the surface guessed, the impact chosen and what it shows."));
	TAutoConsoleVariable<FString> CVarImpactSurface(TEXT("ce.Fx.ImpactSurface"), TEXT(""), TEXT("Debug: every impact on this surface (a material editor ID part: Concrete, Metal, Wood, Dirt...)."));

	TSharedPtr<const FCEGameData> ShotData(const UWorld* World, UCEAssetCache** OutCache = nullptr)
	{
		UCEWorldSubsystem* WorldData = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		if (OutCache) *OutCache = WorldData ? WorldData->GetAssetCache() : nullptr;
		FString Error;
		return WorldData && WorldData->IsGameDataReady() ? WorldData->GetGameData(Error) : nullptr;
	}

	/**
	 * What a surface is, by the name of the texture it's drawn with: material editor ID parts to look for, best first
	 * (an impact set lists the game's root materials, material_stone, material_metal, material_wood, material_dirt..., and
	 * some of their kinds).
	 */
	TArray<FString> SurfaceGuess(const FString& TexturePath, bool bGround)
	{
		const FString T = TexturePath.ToLower();
		auto Any = [&T](std::initializer_list<const TCHAR*> Words) { for (const TCHAR* W : Words) if (T.Contains(W)) return true; return false; };
		if (Any({ TEXT("glass"), TEXT("window") })) return { TEXT("glass") };
		if (Any({ TEXT("water") })) return { TEXT("water") };
		if (Any({ TEXT("metal"), TEXT("steel"), TEXT("iron"), TEXT("rust"), TEXT("car"), TEXT("vehicle"), TEXT("pipe"), TEXT("girder"), TEXT("vault"),
			TEXT("tin"), TEXT("chrome"), TEXT("locker"), TEXT("container") }))
		{
			return { TEXT("metal") };
		}
		if (Any({ TEXT("wood"), TEXT("plank"), TEXT("board"), TEXT("bark"), TEXT("tree"), TEXT("log"), TEXT("crate"), TEXT("fence"), TEXT("furniture") }))
		{
			return { TEXT("wood") };
		}
		if (Any({ TEXT("fabric"), TEXT("cloth"), TEXT("carpet"), TEXT("rug"), TEXT("mattress"), TEXT("couch"), TEXT("sofa"), TEXT("curtain") })) return { TEXT("cloth"), TEXT("fabric") };
		if (Any({ TEXT("paper"), TEXT("cardboard"), TEXT("book") })) return { TEXT("paper"), TEXT("cloth") };
		if (Any({ TEXT("plastic") })) return { TEXT("plastic") };
		if (Any({ TEXT("brick") })) return { TEXT("brick"), TEXT("stone") };
		if (Any({ TEXT("tile") })) return { TEXT("tile"), TEXT("stone") };
		if (Any({ TEXT("rock"), TEXT("stone"), TEXT("cliff"), TEXT("boulder"), TEXT("marble") })) return { TEXT("stone") };
		if (Any({ TEXT("concrete"), TEXT("asphalt"), TEXT("road"), TEXT("sidewalk"), TEXT("pavement"), TEXT("curb"), TEXT("cinder") })) return { TEXT("concrete"), TEXT("stone") };
		if (Any({ TEXT("dirt"), TEXT("mud"), TEXT("ground"), TEXT("soil"), TEXT("sand"), TEXT("gravel"), TEXT("grass"), TEXT("leaf"), TEXT("leaves"),
			TEXT("moss"), TEXT("forest"), TEXT("earth"), TEXT("landscape") }))
		{
			return { TEXT("dirt") };
		}
		return bGround ? TArray<FString>{ TEXT("dirt"), TEXT("stone") } : TArray<FString>{ TEXT("stone") };
	}

	/** The diffuse texture a component draws with where Hit struck it (a land quad's base one), else none. */
	UTexture* StruckTexture(const FHitResult& Hit)
	{
		UPrimitiveComponent* C = Hit.GetComponent();
		if (!C) return nullptr;
		UMaterialInterface* M = nullptr;
		if (Hit.FaceIndex >= 0)
		{
			int32 Section = 0;
			M = C->GetMaterialFromCollisionFaceIndex(Hit.FaceIndex, Section);
		}
		if (!M) M = C->GetMaterial(0);
		UTexture* Texture = nullptr;
		if (M && !M->GetTextureParameterValue(FHashedMaterialParameterInfo(TEXT("Diffuse")), Texture)) M->GetTextureParameterValue(FHashedMaterialParameterInfo(TEXT("Diffuse0")), Texture);
		return Texture;
	}
}

namespace
{
	/** A weapon's impact data set (its INAM, else BulletImpactSet) as (material editor id, impact) pairs, cached. */
	const TArray<TPair<FString, FFormKey>>* ImpactSetOf(UCEShotEffects& Self, const FFormDatabase& Db, const FFormKey& Weapon, TMap<FFormKey, TArray<TPair<FString, FFormKey>>>& ImpactSets)
	{
		FRecordData R;
		FString Error;
		FFormKey Set = !Weapon.IsNull() && Db.Read(Weapon, R, Error) && R.Type == CEData::MakeTag("WEAP") ? R.GetFormKey(CEData::MakeTag("INAM")) : FFormKey();
		if (Set.IsNull())
		{
			static FFormKey Default;
			if (Default.IsNull()) Default = Db.FindByEditorId(CEData::MakeTag("IPDS"), TEXT("BulletImpactSet"));
			Set = Default;
		}
		if (Set.IsNull()) return nullptr;
		TArray<TPair<FString, FFormKey>>* Entries = ImpactSets.Find(Set);
		if (!Entries)
		{
			Entries = &ImpactSets.Add(Set);
			FRecordData S;
			if (Db.Read(Set, S, Error) && S.Type == CEData::MakeTag("IPDS"))
			{
				for (int32 p = 0, n = S.Count(CEData::MakeTag("PNAM")); p < n; ++p)
				{
					const TConstArrayView<uint8> Pair = S.Get(CEData::MakeTag("PNAM"), p);
					if (Pair.Num() < 8) continue;
					uint32 MatId = 0, ImpactId = 0;
					FMemory::Memcpy(&MatId, Pair.GetData(), 4);
					FMemory::Memcpy(&ImpactId, Pair.GetData() + 4, 4);
					FRecordData M;
					const FString Name = Db.Read(S.ResolveFormId(MatId), M, Error) ? M.GetString(CEData::MakeTag("EDID")).ToLower() : FString();
					Entries->Emplace(Name, S.ResolveFormId(ImpactId));
					if (CVarImpactLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Impact set %s: %s (%s) -> %s"), *Set.ToString(), *Name, *S.ResolveFormId(MatId).ToString(), *S.ResolveFormId(ImpactId).ToString());
				}
			}
		}
		return Entries;
	}
}

FFormKey UCEShotEffects::RaceImpactMaterial(const UObject* WorldContext, const FFormKey& Race)
{
	const TSharedPtr<const FCEGameData> Data = ShotData(WorldContext ? WorldContext->GetWorld() : nullptr, nullptr);
	FRecordData R;
	FString Error;
	if (!Data || Race.IsNull() || !Data->GetDatabase().Read(Race, R, Error) || R.Type != CEData::MakeTag("RACE")) return FFormKey();
	return R.GetFormKey(CEData::MakeTag("NAM4"));
}

FFormKey UCEShotEffects::FindImpactOnMaterial(const UObject* WorldContext, const FFormKey& Weapon, const FFormKey& Material)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UCEShotEffects* Self = World ? World->GetSubsystem<UCEShotEffects>() : nullptr;
	const TSharedPtr<const FCEGameData> Data = ShotData(World, nullptr);
	if (!Self || !Data || Material.IsNull()) return FFormKey();
	const FFormDatabase& Db = Data->GetDatabase();
	const TArray<TPair<FString, FFormKey>>* Entries = ImpactSetOf(*Self, Db, Weapon, Self->ImpactSets);
	if (!Entries || Entries->IsEmpty()) return FFormKey();
	// The material, else its parent's (MaterialActorInsect -> MaterialActor ...).
	FFormKey M = Material;
	for (int32 Depth = 0; Depth < 6 && !M.IsNull(); ++Depth)
	{
		FRecordData R;
		FString Error;
		if (!Db.Read(M, R, Error) || R.Type != CEData::MakeTag("MATT")) break;
		const FString Name = R.GetString(CEData::MakeTag("EDID")).ToLower();
		if (const TPair<FString, FFormKey>* E = Entries->FindByPredicate([&Name](const TPair<FString, FFormKey>& P) { return P.Key == Name; }))
		{
			if (CVarImpactLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Impact on %s (from %s): %s"), *Name, *Material.ToString(), *E->Value.ToString());
			return E->Value;
		}
		M = R.GetFormKey(CEData::MakeTag("PNAM"));
	}
	return FFormKey();
}

FFormKey UCEShotEffects::FindImpact(const UObject* WorldContext, const FFormKey& Weapon, const FHitResult& Hit)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UCEShotEffects* Self = World ? World->GetSubsystem<UCEShotEffects>() : nullptr;
	UCEAssetCache* Cache = nullptr;
	const TSharedPtr<const FCEGameData> Data = ShotData(World, &Cache);
	if (!Self || !Data || !Hit.bBlockingHit) return FFormKey();
	const FFormDatabase& Db = Data->GetDatabase();
	const TArray<TPair<FString, FFormKey>>* Entries = ImpactSetOf(*Self, Db, Weapon, Self->ImpactSets);
	if (!Entries) return FFormKey();
	if (Entries->IsEmpty()) return FFormKey();
	// The surface.
	const FString Forced = CVarImpactSurface.GetValueOnGameThread().ToLower();
	const FString Texture = Cache ? Cache->FindTexturePath(StruckTexture(Hit)) : FString();
	const bool bGround = Hit.ImpactNormal.Z > 0.7 && Texture.IsEmpty();
	const TArray<FString> Want = Forced.IsEmpty() ? SurfaceGuess(Texture, bGround) : TArray<FString>{ Forced };
	const TPair<FString, FFormKey>* Pick = nullptr;
	for (const FString& W : Want)
	{
		// The root material (material_metal), else the shortest kind naming it that isn't a creature's (not
		// materialactormetal).
		Pick = Entries->FindByPredicate([&W](const TPair<FString, FFormKey>& E) { return E.Key == TEXT("material_") + W; });
		for (const TPair<FString, FFormKey>& E : *Entries)
		{
			if (Pick && Pick->Key == TEXT("material_") + W) break;
			if (E.Key.Contains(W) && !E.Key.Contains(TEXT("actor")) && !E.Key.Contains(TEXT("organic")) && (!Pick || E.Key.Len() < Pick->Key.Len())) Pick = &E;
		}
		if (Pick) break;
	}
	if (!Pick) Pick = Entries->FindByPredicate([](const TPair<FString, FFormKey>& E) { return E.Key == TEXT("material_stone"); });
	if (!Pick) Pick = &(*Entries)[0];
	if (CVarImpactLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Impact: %s (texture %s, wanted %s): %s -> %s"), Hit.GetComponent() ? *Hit.GetComponent()->GetName() : TEXT("?"),
			*Texture, *FString::Join(Want, TEXT("/")), *Pick->Key, *Pick->Value.ToString());
	}
	return Pick->Value;
}

const UCEShotEffects::FImpactLook& UCEShotEffects::LookOf(const FFormKey& Impact)
{
	if (const FImpactLook* Known = ImpactLooks.Find(Impact)) return *Known;
	FImpactLook& L = ImpactLooks.Add(Impact);
	UCEAssetCache* Cache = nullptr;
	const TSharedPtr<const FCEGameData> Data = ShotData(GetWorld(), &Cache);
	if (!Data || !Cache) return L;
	const FFormDatabase& Db = Data->GetDatabase();
	FRecordData R;
	FString Error;
	if (!Db.Read(Impact, R, Error) || R.Type != CEData::MakeTag("IPCT")) return L;
	L.Sound = R.GetFormKey(CEData::MakeTag("SNAM"));
	const FString Model = R.GetString(CEData::MakeTag("MODL")).ToLower();
	L.Puff = Model.IsEmpty() || Model.Contains(TEXT("water")) || Model.Contains(TEXT("flesh")) || Model.Contains(TEXT("blood")) ? 0
		: Model.Contains(TEXT("metal")) || Model.Contains(TEXT("spark")) ? 2 : 1;
	// Blood and flesh: the model's own spray (the sign a round went in).
	if (!Model.IsEmpty() && (Model.Contains(TEXT("blood")) || Model.Contains(TEXT("flesh")))) L.ParticleModel = CEData::MeshDataPath(Model);
	// (DATA: the effect's duration first.)
	if (float Duration = 0.f; R.Read(CEData::MakeTag("DATA"), 0, Duration) && Duration > 0.f) L.Duration = FMath::Clamp(Duration, 0.05f, 2.f);
	// Decal sizes: the impact's (DODT: min/max width, min/max height), else its texture set's.
	// (Then depth, shininess, parallax scale, passes, and flags at 29: 8 no subtextures.)
	bool bSubTextures = true;
	auto Sizes = [&L, &bSubTextures](const FRecordData& From)
	{
		float V[4] = {};
		if (!From.Read(CEData::MakeTag("DODT"), 0, V[0]) || !From.Read(CEData::MakeTag("DODT"), 4, V[1]) || !From.Read(CEData::MakeTag("DODT"), 8, V[2])
			|| !From.Read(CEData::MakeTag("DODT"), 12, V[3]) || V[1] <= 0.f || V[3] <= 0.f) return false;
		// Game units, then centimetres.
		L.Width = FVector2f(V[0], V[1]) * 1.4285714f;
		L.Height = FVector2f(V[2], V[3]) * 1.4285714f;
		uint8 Flags = 0;
		if (From.Read(CEData::MakeTag("DODT"), 29, Flags)) bSubTextures = (Flags & 0x08) == 0;
		return true;
	};
	const bool bSized = Sizes(R);
	FRecordData Set;
	auto NoDecal = [&](const TCHAR* Why)
	{
		if (CVarImpactLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Impact %s: no mark (%s)"), *Impact.ToString(), Why);
	};
	if (!Db.Read(R.GetFormKey(CEData::MakeTag("DNAM")), Set, Error) || Set.Type != CEData::MakeTag("TXST")) { NoDecal(TEXT("no texture set")); return L; }
	if (!bSized) Sizes(Set);
	FString Diffuse = CEData::TextureDataPath(Set.GetString(CEData::MakeTag("TX00")));
	FString Normal = CEData::TextureDataPath(Set.GetString(CEData::MakeTag("TX01")));
	// Texture sets that name a material (MNAM, metal's): its textures.
	if (const FString Material = Set.GetString(CEData::MakeTag("MNAM")); Diffuse.IsEmpty() && !Material.IsEmpty())
	{
		TArray64<uint8> Bytes;
		FMaterialFile File;
		if (Data->GetVfs().ReadFile(CEData::MaterialDataPath(Material), Bytes, Error) && CEData::ReadMaterialFile(Bytes, File, Error))
		{
			Diffuse = File.Diffuse;
			Normal = File.Normal;
		}
	}
	if (Diffuse.IsEmpty()) { NoDecal(TEXT("no diffuse")); return L; }
	UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, DecalMaterialPath);
	if (!Base) { NoDecal(TEXT("no decal material")); return L; }
	if (!Cache->FindTexture(Diffuse) || (!Normal.IsEmpty() && !Cache->FindTexture(Normal)))
	{
		FCEAssetLoadStats Stats;
		Cache->LoadTextures({ Diffuse }, Normal.IsEmpty() ? TArray<FString>() : TArray<FString>{ Normal }, Stats);
	}
	UTexture2D* D = Cache->FindTexture(Diffuse);
	if (!D) { NoDecal(*(Diffuse + TEXT(" didn't load"))); return L; }
	UTexture2D* N = Normal.IsEmpty() ? nullptr : Cache->FindTexture(Normal);
	for (int32 Cell = 0; Cell < (bSubTextures ? 4 : 1); ++Cell)
	{
		UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(Base, this);
		Mid->SetTextureParameterValue(TEXT("Diffuse"), D);
		if (N) Mid->SetTextureParameterValue(TEXT("Normal"), N);
		if (bSubTextures) Mid->SetVectorParameterValue(TEXT("SubUV"), FLinearColor(0.5f, 0.5f, 0.5f * (Cell % 2), 0.5f * (Cell / 2)));
		KeptDecalMaterials.Add(Mid);
		L.Decals.Add(Mid);
	}
	if (CVarImpactLog.GetValueOnGameThread())
	{
		UE_LOG(LogCEWorld, Log, TEXT("Impact %s: decal %s (%s, format %s, %dx%d, %d cells), %.0f-%.0f x %.0f-%.0f cm, sound %s, puff %d"), *Impact.ToString(), *Diffuse, *Normal,
			GetPixelFormatString(D->GetPixelFormat()), D->GetSizeX(), D->GetSizeY(), L.Decals.Num(), L.Width.X, L.Width.Y, L.Height.X, L.Height.Y, *L.Sound.ToString(), L.Puff);
	}
	return L;
}

void UCEShotEffects::Impact(const UObject* WorldContext, const FVector& Where, const FVector& Normal, const FFormKey& Impact, bool bOnActor)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UCEShotEffects* Self = World ? World->GetSubsystem<UCEShotEffects>() : nullptr;
	if (CVarImpactLog.GetValueOnAnyThread()) UE_LOG(LogCEWorld, Log, TEXT("Impact shown: %s at %s"), *Impact.ToString(), *Where.ToCompactString());
	if (!Self || World->GetNetMode() == NM_DedicatedServer || Impact.IsNull()) return;
	AActor* H = Self->GetHolder();
	if (!H) return;
	const FImpactLook& L = Self->LookOf(Impact);
	const FVector N = Normal.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
	const double Now = World->GetTimeSeconds();
	// On a character: the mark on the wall or ground behind it (the way the round went on), else none.
	FVector MarkAt = Where, MarkNormal = N;
	bool bMark = true;
	if (bOnActor)
	{
		FHitResult Behind;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEImpactBehind), false);
		FCollisionObjectQueryParams Objects;
		Objects.AddObjectTypesToQuery(ECC_WorldStatic);
		const FVector Through = (-N + FVector(0, 0, -0.35)).GetSafeNormal();
		bMark = World->LineTraceSingleByObjectType(Behind, Where, Where + Through * CVarImpactBehind.GetValueOnGameThread(), Objects, Params);
		if (bMark) { MarkAt = Behind.ImpactPoint; MarkNormal = FVector(Behind.ImpactNormal); }
	}
	// The mark: projected into the surface (the decal's +X), turned at random about it.
	const int32 MaxDecals = CVarImpactDecals.GetValueOnGameThread();
	if (UMaterialInstanceDynamic* Mid = L.Decals.IsEmpty() || !bMark ? nullptr : L.Decals[FMath::RandRange(0, L.Decals.Num() - 1)].Get(); Mid && MaxDecals > 0)
	{
		while (Self->Decals.Num() >= MaxDecals)
		{
			if (UDecalComponent* Old = Self->Decals[0].Get()) Old->DestroyComponent();
			Self->Decals.RemoveAt(0);
		}
		UDecalComponent* Decal = NewObject<UDecalComponent>(H);
		Decal->SetDecalMaterial(Mid);
		const float Scale = CVarImpactDecalScale.GetValueOnGameThread();
		const float W = FMath::FRandRange(L.Width.X, L.Width.Y) * Scale, Ht = FMath::FRandRange(L.Height.X, L.Height.Y) * Scale;
		Decal->DecalSize = FVector(6.0, W * 0.5, Ht * 0.5);
		Decal->SetFadeScreenSize(0.002f);
		Decal->SetupAttachment(H->GetRootComponent());
		const FQuat Facing = FRotationMatrix::MakeFromX(-MarkNormal).ToQuat() * FQuat(FVector::ForwardVector, FMath::FRandRange(0.0, UE_TWO_PI));
		Decal->SetWorldLocationAndRotation(MarkAt, Facing);
		Decal->RegisterComponent();
		Decal->SetFadeOut(CVarImpactDecalSeconds.GetValueOnGameThread(), 4.f, false);
		Self->Decals.Add(Decal);
		if (CVarImpactLog.GetValueOnGameThread())
		{
			const APlayerController* PC = World->GetFirstPlayerController();
			const FVector Eye = PC && PC->PlayerCameraManager ? PC->PlayerCameraManager->GetCameraLocation() : FVector::ZeroVector;
			UE_LOG(LogCEWorld, Log, TEXT("Impact mark at %s normal %s, %.0f x %.0f cm, %.0f cm from the eye"), *MarkAt.ToCompactString(), *MarkNormal.ToCompactString(), W, Ht, FVector::Dist(Eye, MarkAt));
		}
	}
	if (!L.Sound.IsNull())
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(World)) Audio->Play(L.Sound, Where);
	}
	// Its own particles (a blood spray), a burst on its sequence's keys, else on its controllers for a moment.
	if (!L.ParticleModel.IsEmpty() && CVarImpactParticles.GetValueOnGameThread())
	{
		UCEAssetCache* Cache = nullptr;
		ShotData(World, &Cache);
		const FCEParticleModel* Particles = Cache ? Cache->FindParticles(L.ParticleModel) : nullptr;
		if (!Particles && Cache)
		{
			FCEAssetLoadStats Stats;
			Cache->LoadMeshes({ L.ParticleModel }, Stats);
			Particles = Cache->FindParticles(L.ParticleModel);
		}
		if (Particles && !Particles->Systems.IsEmpty())
		{
			UCEParticleComponent* Burst = NewObject<UCEParticleComponent>(H);
			Burst->SetMobility(EComponentMobility::Movable);
			Burst->SetupAttachment(H->GetRootComponent());
			// The game's effect models spray along their +Z off the surface.
			Burst->SetWorldLocationAndRotation(Where, FRotationMatrix::MakeFromZ(N).Rotator());
			Burst->RegisterComponent();
			Burst->SetModel(Particles);
			FBurst& B = Self->Bursts.AddDefaulted_GetRef();
			B.Component = Burst;
			B.Start = Now;
			B.End = Now + 0.25;
			if (const FNifSequence* Sequence = Particles->Sequences.FindByPredicate([](const FNifSequence& S) { return S.Emitters.Num() > 0; }))
			{
				B.Sequence = Sequence->Name;
				B.SequenceStart = Sequence->StartTime;
				B.End = Now + FMath::Clamp(double(Sequence->StopTime - Sequence->StartTime), 0.1, 3.0);
				Burst->SetSequence(B.Sequence, B.SequenceStart);
			}
			if (CVarImpactLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Impact burst %s: %d systems, sequence %s"), *L.ParticleModel, Particles->Systems.Num(), B.Sequence.IsEmpty() ? TEXT("none") : *B.Sequence);
		}
		else if (UStaticMesh* Mesh = Cache ? Cache->FindMesh(L.ParticleModel) : nullptr)
		{
			// An effect mesh (a splash card): shown for the effect's duration.
			UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(H);
			C->SetStaticMesh(Mesh);
			C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			C->SetCastShadow(false);
			C->SetMobility(EComponentMobility::Movable);
			C->SetupAttachment(H->GetRootComponent());
			C->SetWorldLocationAndRotation(Where, FRotationMatrix::MakeFromZ(N).ToQuat() * FQuat(FVector::UpVector, FMath::FRandRange(0.0, UE_TWO_PI)));
			C->SetWorldScale3D(FVector(CVarImpactSplashScale.GetValueOnGameThread()));
			C->RegisterComponent();
			FBurst& B = Self->Bursts.AddDefaulted_GetRef();
			B.Mesh = C;
			B.Start = Now;
			B.End = Now + L.Duration;
			if (CVarImpactLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Impact splash %s for %.2f s"), *L.ParticleModel, L.Duration);
		}
		else if (CVarImpactLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Impact burst %s: nothing to show"), *L.ParticleModel);
	}
	// A puff off the surface: a moment's spawning, then it settles.
	if (L.Puff)
	{
		static TWeakObjectPtr<UNiagaraSystem> Dust, Sparks;
		TWeakObjectPtr<UNiagaraSystem>& Wanted = L.Puff == 2 ? Sparks : Dust;
		if (!Wanted.IsValid()) Wanted = LoadObject<UNiagaraSystem>(nullptr, L.Puff == 2 ? SparksSystemPath : DustSystemPath);
		if (!Wanted.IsValid() && CVarImpactLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Warning, TEXT("Impact puff: no %s"), L.Puff == 2 ? SparksSystemPath : DustSystemPath);
		UNiagaraSystem* Override = nullptr;
		if (const FString O = CVarImpactPuffSystem.GetValueOnGameThread(); !O.IsEmpty()) Override = LoadObject<UNiagaraSystem>(nullptr, *O);
		if (UNiagaraSystem* System = Override ? Override : Wanted.Get())
		{
			UNiagaraComponent* C = NewObject<UNiagaraComponent>(H);
			C->SetAsset(System);
			C->SetAutoDestroy(false);
			C->SetupAttachment(H->GetRootComponent());
			C->SetWorldLocationAndRotation(Where + N * 2.0, FRotationMatrix::MakeFromZ(N).Rotator());
			C->SetWorldScale3D(FVector(CVarImpactPuffScale.GetValueOnGameThread()));
			C->RegisterComponent();
			C->Activate(true);
			Self->Puffs.Add({ C, Now + CVarImpactPuffSeconds.GetValueOnGameThread(), Now + 2.5 });
			if (CVarImpactLog.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Impact puff %s at %s: active %d, visible %d"), *System->GetName(), *C->GetComponentLocation().ToCompactString(), C->IsActive() ? 1 : 0, C->IsVisible() ? 1 : 0);
		}
	}
}

void UCEShotEffects::Deinitialize()
{
	if (AActor* H = Holder.Get()) H->Destroy();
	Holder.Reset();
	Super::Deinitialize();
}

TStatId UCEShotEffects::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UCEShotEffects, STATGROUP_Tickables);
}

AActor* UCEShotEffects::GetHolder()
{
	if (AActor* H = Holder.Get()) return H;
	FActorSpawnParameters Params;
	Params.ObjectFlags |= RF_Transient;
	AActor* H = GetWorld()->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
	if (!H) return nullptr;
	USceneComponent* Root = NewObject<USceneComponent>(H, TEXT("Root"));
	H->SetRootComponent(Root);
	Root->RegisterComponent();
	Holder = H;
	return H;
}

void UCEShotEffects::Shot(const UObject* WorldContext, const FVector& From, const FVector& To)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UCEShotEffects* Self = World ? World->GetSubsystem<UCEShotEffects>() : nullptr;
	if (!Self || World->GetNetMode() == NM_DedicatedServer || FVector::DistSquared(From, To) < 1.0) return;
	AActor* H = Self->GetHolder();
	if (!H) return;
	const double Now = World->GetTimeSeconds();
	// The tracer.
	UStaticMeshComponent* Mesh = nullptr;
	while (!Mesh && Self->FreeTracers.Num()) Mesh = Self->FreeTracers.Pop().Get();
	if (!Mesh)
	{
		static TWeakObjectPtr<UStaticMesh> Cylinder;
		if (!Cylinder.IsValid()) Cylinder = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
		UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, TracerMaterialPath);
		if (!Cylinder.IsValid() || !Material) return;
		Mesh = NewObject<UStaticMeshComponent>(H);
		Mesh->SetStaticMesh(Cylinder.Get());
		Mesh->SetMaterial(0, Material);
		Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Mesh->SetCastShadow(false);
		Mesh->SetMobility(EComponentMobility::Movable);
		Mesh->SetupAttachment(H->GetRootComponent());
		Mesh->RegisterComponent();
	}
	Mesh->SetVisibility(false);
	Self->Tracers.Add({ Mesh, From, To, Now });
	// The flash.
	UPointLightComponent* Light = nullptr;
	while (!Light && Self->FreeFlashes.Num()) Light = Self->FreeFlashes.Pop().Get();
	if (!Light)
	{
		Light = NewObject<UPointLightComponent>(H);
		Light->SetCastShadows(false);
		Light->SetLightColor(FLinearColor(1.f, 0.62f, 0.3f));
		Light->SetAttenuationRadius(450.f);
		Light->SetMobility(EComponentMobility::Movable);
		Light->SetupAttachment(H->GetRootComponent());
		Light->SetVolumetricScatteringIntensity(CEWorld::LocalLightFogScatter());
		Light->RegisterComponent();
	}
	Light->SetWorldLocation(From);
	Light->SetIntensity(6000.f);
	Light->SetVisibility(true);
	Self->Flashes.Add({ Light, Now + FlashSeconds });
}

void UCEShotEffects::Flame(const UObject* WorldContext, const AActor* Owner, const FVector& From, const FVector& Dir, float Seconds)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UCEShotEffects* Self = World ? World->GetSubsystem<UCEShotEffects>() : nullptr;
	if (!Self || World->GetNetMode() == NM_DedicatedServer || Dir.IsNearlyZero()) return;
	AActor* H = Self->GetHolder();
	if (!H) return;
	const double Until = World->GetTimeSeconds() + Seconds;
	const FRotator Facing = FRotationMatrix::MakeFromZ(Dir.GetSafeNormal()).Rotator();
	for (FStream& S : Self->Streams)
	{
		UNiagaraComponent* C = S.Component.Get();
		if (S.Owner.Get() != Owner || !C) continue;
		C->SetWorldLocationAndRotation(From, Facing);
		if (!C->IsActive()) C->Activate(true);
		S.Until = Until;
		S.From = From;
		S.Dir = Dir.GetSafeNormal();
		return;
	}
	static TWeakObjectPtr<UNiagaraSystem> System;
	if (!System.IsValid()) System = LoadObject<UNiagaraSystem>(nullptr, FlamerSystemPath);
	if (!System.IsValid()) return;
	UNiagaraComponent* C = NewObject<UNiagaraComponent>(H);
	C->SetAsset(System.Get());
	C->SetAutoDestroy(false);
	C->SetupAttachment(H->GetRootComponent());
	C->SetWorldLocationAndRotation(From, Facing);
	C->RegisterComponent();
	C->Activate(true);
	FStream& S = Self->Streams.AddDefaulted_GetRef();
	S.Component = C;
	S.Owner = Owner;
	S.Until = Until;
	S.From = From;
	S.Dir = Dir.GetSafeNormal();
	S.Phase = FMath::FRand() * 100.f;
	UPointLightComponent* Light = NewObject<UPointLightComponent>(H);
	Light->SetIntensityUnits(ELightUnits::Candelas);
	Light->SetLightColor(FLinearColor(1.f, 0.45f, 0.12f));
	Light->SetAttenuationRadius(1100.f);
	Light->SetSourceRadius(60.f);
	Light->SetCastShadows(false);
	Light->SetIntensity(0.f);
	Light->SetupAttachment(H->GetRootComponent());
	Light->SetVolumetricScatteringIntensity(CEWorld::LocalLightFogScatter());
	Light->RegisterComponent();
	S.Light = Light;
}

void UCEShotEffects::Projectile(const UObject* WorldContext, const AActor* Shooter, const FVector& From, const FVector& Velocity, float Gravity, const FString& Model, float Seconds)
{
	UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
	UCEShotEffects* Self = World ? World->GetSubsystem<UCEShotEffects>() : nullptr;
	if (!Self || World->GetNetMode() == NM_DedicatedServer || Model.IsEmpty()) return;
	UCEWorldSubsystem* WorldData = World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = WorldData ? WorldData->GetAssetCache() : nullptr;
	AActor* H = Self->GetHolder();
	if (!Cache || !H) return;
	UStaticMesh* Mesh = Cache->FindMesh(Model);
	if (!Mesh)
	{
		FCEAssetLoadStats Stats;
		Cache->LoadMeshes({ Model }, Stats);
		Mesh = Cache->FindMesh(Model);
	}
	if (!Mesh) return;
	UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(H);
	C->SetStaticMesh(Mesh);
	C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	C->SetMobility(EComponentMobility::Movable);
	C->SetupAttachment(H->GetRootComponent());
	C->SetWorldLocation(From);
	C->RegisterComponent();
	Self->Flying.Add({ C, Shooter, From, Velocity, Gravity, World->GetTimeSeconds() + Seconds });
}

void UCEShotEffects::Tick(float DeltaTime)
{
	const double Now = GetWorld()->GetTimeSeconds();
	for (int32 i = Flying.Num() - 1; i >= 0; --i)
	{
		FFlying& F = Flying[i];
		UStaticMeshComponent* C = F.Mesh.Get();
		const FVector Next = F.At + F.Velocity * DeltaTime;
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEProjectileFx), false, F.Shooter.Get());
		FCollisionObjectQueryParams Objects;
		Objects.AddObjectTypesToQuery(ECC_WorldStatic);
		Objects.AddObjectTypesToQuery(ECC_Pawn);
		const bool bHit = GetWorld()->LineTraceSingleByObjectType(Hit, F.At, Next, Objects, Params);
		if (!C || bHit || Now >= F.Until)
		{
			if (C) C->DestroyComponent();
			Flying.RemoveAtSwap(i);
			continue;
		}
		F.At = Next;
		F.Velocity.Z -= F.Gravity * DeltaTime;
		// The game's models point along their +Y (imported mirrored in Y: Unreal's -Y).
		C->SetWorldLocationAndRotation(F.At, FRotationMatrix::MakeFromY(-F.Velocity.GetSafeNormal()).Rotator());
	}
	for (int32 i = Tracers.Num() - 1; i >= 0; --i)
	{
		FTracer& T = Tracers[i];
		UStaticMeshComponent* Mesh = T.Mesh.Get();
		const FVector Path = T.To - T.From;
		const double Total = Path.Size();
		// The streak's head runs from the muzzle to the end, its tail TracerLength behind (no further back than the muzzle).
		const double Head = (Now - T.Start) * FMath::Max(100.f, CVarTracerSpeed.GetValueOnGameThread());
		if (!Mesh || Head - TracerLength >= Total)
		{
			if (Mesh) { Mesh->SetVisibility(false); FreeTracers.Add(Mesh); }
			Tracers.RemoveAtSwap(i);
			continue;
		}
		const FVector Dir = Path / Total;
		const double A = FMath::Clamp(Head - TracerLength, 0.0, Total), B = FMath::Clamp(Head, 0.0, Total);
		if (B - A < 1.0) { Mesh->SetVisibility(false); continue; }
		// The engine's cylinder: 100 cm tall along Z, 100 cm across.
		Mesh->SetWorldTransform(FTransform(FRotationMatrix::MakeFromZ(Dir).ToQuat(), T.From + Dir * ((A + B) * 0.5), FVector(0.018, 0.018, (B - A) / 100.0)));
		Mesh->SetVisibility(true);
	}
	for (int32 i = Bursts.Num() - 1; i >= 0; --i)
	{
		FBurst& B = Bursts[i];
		if (B.Mesh.IsValid() || !B.Component.IsValid())
		{
			if (Now < B.End && B.Mesh.IsValid()) continue;
			if (UStaticMeshComponent* M = B.Mesh.Get()) M->DestroyComponent();
			if (!B.Component.IsValid()) { Bursts.RemoveAtSwap(i); continue; }
		}
		UCEParticleComponent* C = B.Component.Get();
		if (C && Now < B.End && !B.Sequence.IsEmpty()) C->SetSequence(B.Sequence, B.SequenceStart + float(Now - B.Start));
		if (C && Now >= B.End && C->IsEmitting()) C->SetEmitting(false);
		if (C && Now < B.End + 5.0 && (Now < B.End + 0.2 || C->NumLiveParticles() > 0)) continue;
		if (C) C->DestroyComponent();
		Bursts.RemoveAtSwap(i);
	}
	for (int32 i = Puffs.Num() - 1; i >= 0; --i)
	{
		UNiagaraComponent* C = Puffs[i].Component.Get();
		if (C && Now >= Puffs[i].StopAt && C->IsActive()) C->Deactivate();
		if (C && Now < Puffs[i].RemoveAt) continue;
		if (C) C->DestroyComponent();
		Puffs.RemoveAtSwap(i);
	}
	for (int32 i = Flashes.Num() - 1; i >= 0; --i)
	{
		UPointLightComponent* Light = Flashes[i].Light.Get();
		if (Light && Now < Flashes[i].Until) continue;
		if (Light) { Light->SetVisibility(false); FreeFlashes.Add(Light); }
		Flashes.RemoveAtSwap(i);
	}
	for (FStream& S : Streams)
	{
		UNiagaraComponent* C = S.Component.Get();
		if (C && C->IsActive() && Now >= S.Until) C->Deactivate(); // the flames already thrown burn out
		// Its glow: up quickly while it fires, dying down with the flames after; flickering.
		const float Want = Now < S.Until ? 1.f : 0.f;
		S.Glow = FMath::FInterpTo(S.Glow, Want, DeltaTime, Want > S.Glow ? 12.f : 3.f);
		if (UPointLightComponent* L = S.Light.Get())
		{
			const float Flicker = 0.75f + 0.15f * FMath::Sin(float(Now) * 9.f + S.Phase) + 0.1f * FMath::FRand();
			L->SetWorldLocation(S.From + S.Dir * 250.0);
			L->SetIntensity(S.Glow * 260.f * Flicker);
			L->SetVisibility(S.Glow > 0.01f);
		}
	}
}
