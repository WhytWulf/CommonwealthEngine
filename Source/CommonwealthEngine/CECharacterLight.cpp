// SPDX-License-Identifier: MIT
// The Pip-Boy light (hold Tab): the game's own light records, at the wrist, or what carried things put in its place.
#include "CECharacter.h"
#include "CEWorld/CELocalLightFog.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "Components/PointLightComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/SpotLightComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Engine/GameInstance.h"
#include "GameFramework/PlayerController.h"
#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "CEData/FormDatabase.h"
#include "CEData/NifFile.h"
#include "CEData/PluginHeader.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Net/UnrealNetwork.h"

namespace
{
	TAutoConsoleVariable<bool> CVarGobo(TEXT("ce.PipboyLight.Gobo"), true,
		TEXT("Spot lights carried (Pip-Boy flashlight, weapon and helmet lamps) project their light record's beam pattern."));
	TAutoConsoleVariable<float> CVarSoftness(TEXT("ce.PipboyLight.Softness"), 0.35f,
		TEXT("How much of a carried spot light's cone fades out to its edge (0 hard edge, 1 fades from the centre)."));
	TAutoConsoleVariable<float> CVarBrightness(TEXT("ce.PipboyLight.Brightness"), 1.f, TEXT("Carried lights' brightness (times the record's)."));
	TAutoConsoleVariable<bool> CVarCarried(TEXT("ce.PipboyLight.Carried"), true,
		TEXT("Weapon flashlights and helmet lamps take the Pip-Boy light's place (off: always the wrist light)."));

	/** The beam pattern's light function material, kept for good: nothing else refers to it between uses, so a plain
	 *  pointer to it would be left dangling by the next garbage collection. */
	UMaterialInterface* GoboMaterial()
	{
		static TWeakObjectPtr<UMaterialInterface> Material;
		if (!Material.IsValid())
		{
			UMaterialInterface* Loaded = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_LightGobo.M_CE_LightGobo"));
			if (Loaded) Loaded->AddToRoot();
			Material = Loaded;
		}
		return Material.Get();
	}

	TAutoConsoleVariable<int32> CVarStyle(TEXT("ce.PipboyLight.Style"), 1,
		TEXT("Carried lights' look: 0 as their light records say (colour, cone, beam pattern), 1 an incandescent bulb behind a ")
		TEXT("reflector, as a 1950s-60s torch: warm colour (ce.PipboyLight.Temperature), a cone ce.PipboyLight.Widen wider and ")
		TEXT("the hot centre, dark ring, bright reflector ring and soft halo of an old flashlight's beam."));
	TAutoConsoleVariable<float> CVarTemperature(TEXT("ce.PipboyLight.Temperature"), 2700.f,
		TEXT("With ce.PipboyLight.Style 1: the bulb's colour temperature, kelvin (household bulb about 2700, a torch's dimmer bulb lower)."));
	TAutoConsoleVariable<float> CVarWiden(TEXT("ce.PipboyLight.Widen"), 1.25f,
		TEXT("With ce.PipboyLight.Style 1: spot cones are this much wider than their records say."));

	/** An old torch's beam (a filament bulb in a parabolic reflector), as a gobo over the cone (centre of the picture
	 *  on the beam's axis, its edge at the cone's): a hot spot with the bulb's dimmer middle, a darker ring, the
	 *  reflector's bright ring, then a soft halo with faint rings out to the edge. Made once, kept for good. */
	UTexture2D* BulbBeamPattern()
	{
		static TWeakObjectPtr<UTexture2D> Pattern;
		if (Pattern.IsValid()) return Pattern.Get();
		constexpr int32 Size = 256;
		UTexture2D* Texture = UTexture2D::CreateTransient(Size, Size, PF_B8G8R8A8, TEXT("CE_BulbBeamPattern"));
		if (!Texture) return nullptr;
		Texture->SRGB = false;
		Texture->NeverStream = true;
		Texture->Filter = TF_Bilinear;
		Texture->AddressX = Texture->AddressY = TA_Clamp;
		FTexture2DMipMap& Mip = Texture->GetPlatformData()->Mips[0];
		FColor* Pixels = static_cast<FColor*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
		auto Ring = [](float R, float At, float Width) { const float D = (R - At) / Width; return FMath::Exp(-D * D); };
		for (int32 Y = 0; Y < Size; ++Y)
		{
			for (int32 X = 0; X < Size; ++X)
			{
				const float U = (X + 0.5f) / Size * 2.f - 1.f, V = (Y + 0.5f) / Size * 2.f - 1.f;
				const float R = FMath::Sqrt(U * U + V * V); // 0 on the axis, 1 at the cone's edge
				float B = 0.f;
				if (R < 1.f)
				{
					const float Spot = 0.95f * Ring(R, 0.f, 0.17f) - 0.18f * Ring(R, 0.f, 0.045f); // hot spot, the filament's shadow
					const float Reflector = 0.62f * Ring(R, 0.36f, 0.055f);                      // the reflector's bright ring
					const float Halo = 0.30f * FMath::Clamp(1.f - (R - 0.3f) / 0.7f, 0.f, 1.f);      // the spill to the edge
					const float Faint = 0.05f * FMath::Sin(R * 46.f) * FMath::Clamp((R - 0.45f) * 3.f, 0.f, 1.f); // the reflector's dents
					const float Dark = 1.f - 0.35f * Ring(R, 0.25f, 0.05f);                        // between spot and ring
					B = FMath::Clamp((Spot + Reflector + Halo + Faint) * Dark, 0.f, 1.f);
					B *= FMath::Clamp((1.f - R) / 0.12f, 0.f, 1.f); // soft edge
				}
				const uint8 C = uint8(FMath::RoundToInt(B * 255.f));
				Pixels[Y * Size + X] = FColor(C, C, C, 255);
			}
		}
		Mip.BulkData.Unlock();
		Texture->UpdateResource();
		Texture->AddToRoot();
		Pattern = Texture;
		return Texture;
	}

	/** Whether a beam pattern has been drawn yet this session: the first is drawn without it for a few frames (the
	 *  whole cone shows, then narrows), so it starts unseen-dim. */
	bool bPatternDrawnOnce = false;

	enum : uint8 { Wrist = 0, Head = 1, Weapon = 2 };
	/** LIGH DATA flags (as the cell's lights read them): spots, shadowed kinds, negative. */
	constexpr uint32 SpotFlags = 0x400 | 0x4000, ShadowFlags = 0x400 | 0x800 | 0x1000, NegativeFlag = 0x4;

	/** A worn model's add-on node indices (read from its file once: worn models are loaded skinned, without them). */
	const TArray<int32>& AddOnsOfWorn(const FCEGameData& Data, const FString& Path)
	{
		static TMap<FString, TArray<int32>> Known;
		if (const TArray<int32>* Found = Known.Find(Path)) return *Found;
		TArray<int32>& Out = Known.Add(Path);
		TArray64<uint8> Bytes;
		FString Error;
		if (!Data.GetVfs().ReadFile(Path, Bytes, Error) && !Data.GetVfs().ReadFile(TEXT("meshes/") + Path, Bytes, Error))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Pip-Boy light: can't read %s: %s"), *Path, *Error);
			return Out;
		}
		FNifMesh Nif;
		if (!CEData::ReadNif(Bytes, Nif, Error)) return Out;
		for (const FNifMesh::FAddOnNode& N : Nif.AddOnNodes) Out.AddUnique(N.Index);
		UE_LOG(LogCEWorld, Verbose, TEXT("Pip-Boy light: %s has %d add-on nodes"), *Path, Out.Num());
		return Out;
	}

	FFormKey ByEditorId(const FCEGameData& Data, uint32 Type, const TCHAR* Id)
	{
		return Data.GetDatabase().FindByEditorId(Type, Id);
	}

	/** A default object's form (DFOB DATA), by the default object's editor ID; null if none. */
	FFormKey DefaultObject(const FCEGameData& Data, const TCHAR* Id)
	{
		const FFormKey Dfob = ByEditorId(Data, CEData::MakeTag("DFOB"), Id);
		FRecordData R;
		FString Error;
		uint32 Raw = 0;
		if (Dfob.IsNull() || !Data.GetDatabase().Read(Dfob, R, Error) || !R.Read(CEData::MakeTag("DATA"), 0, Raw) || !Raw) return FFormKey();
		return R.ResolveFormId(Raw);
	}

	bool ReadLight(const FCEGameData& Data, const FFormKey& Form, FLightInfo& Out)
	{
		FRecordData R;
		FBaseObject Base;
		FString Error;
		if (Form.IsNull() || !Data.GetDatabase().Read(Form, R, Error) || !CEData::DecodeBaseObject(R, Base) || !Base.bIsLight) return false;
		Out = Base.Light;
		return true;
	}
}

void ACECharacter::SetPipboyLight(bool bOn)
{
	if (IsNpc() || bPipboyLight == bOn) return;
	bPipboyLight = bOn;
	bLightDirty = true;
	if (!HasAuthority()) ServerSetPipboyLight(bOn);
	UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy light: %s %s"), *GetName(), bOn ? TEXT("on") : TEXT("off"));
	// The host's own player is the one scripts know (Garden of Eden's OnPipBoyLightChange).
	if (HasAuthority() && IsLocallyControlled())
	{
		if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->NotifyPipboyLight(bOn);
	}
}

void ACECharacter::ServerSetPipboyLight_Implementation(bool bOn)
{
	if (IsNpc()) return;
	bPipboyLight = bOn;
	bLightDirty = true;
}

void ACECharacter::UpdateCarriedLights()
{
	const bool bWant = bPipboyLight && HasBody();
	// The player's beam pattern loads (and its shaders compile) before the light's first use.
	if (!bWant && IsLocallyControlled() && !IsNpc() && CVarGobo.GetValueOnGameThread()) GoboMaterial();
	// Rebuilt when what gives the light changes: on/off, the weapon (and whether it's drawn), what's worn.
	const uint32 Key = HashCombine(GetTypeHash(BuiltWeapon), (bWeaponDrawn ? 1u : 0u) | (bWant ? 2u : 0u) | (CVarCarried.GetValueOnGameThread() ? 4u : 0u) | (uint32(CVarStyle.GetValueOnGameThread() & 0xff) << 8));
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (bWant != bLightShown && Data)
	{
		const FFormKey Sound = ByEditorId(*Data, CEData::MakeTag("SNDR"), bWant ? TEXT("UIPipBoyLightOn") : TEXT("UIPipBoyLightOff"));
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this); Audio && !Sound.IsNull()) Audio->Play(Sound, GetActorLocation());
	}
	if (bLightDirty || Key != LightKey || bWant != bLightShown)
	{
		bLightDirty = false;
		LightKey = Key;
		bLightShown = bWant;
		for (ULocalLightComponent* L : CarriedLights) if (L) L->DestroyComponent();
		CarriedLights.Reset();
		CarriedLightsAt.Reset();
		for (const TWeakObjectPtr<UPrimitiveComponent>& P : LightShadowsOff) if (P.IsValid()) P->SetCastShadow(true);
		LightShadowsOff.Reset();
		if (!bWant) return;
		// The player's own view: their body, weapon and Pip-Boy don't shade the light they carry (it'd cut the beam
		// with their arms; the game has no body there). Others still see that body's shadows.
		if (IsLocallyControlled() && !IsNpc())
		{
			TArray<UPrimitiveComponent*> Mine;
			GetComponents<UPrimitiveComponent>(Mine);
			for (UPrimitiveComponent* P : Mine)
			{
				if (P && P->CastShadow) { P->SetCastShadow(false); LightShadowsOff.Add(P); }
			}
		}
		UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
		UCEWorkshopSubsystem* AddOns = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
		if (!Data || !Cache) { bLightDirty = true; return; }

		struct FSource { uint8 Kind; FTransform Local; FLightInfo Light; };
		TArray<FSource> Sources;
		if (CVarCarried.GetValueOnGameThread() && AddOns)
		{
			// A drawn weapon's flashlights (spots only: other lights on a weapon aren't its torch).
			if (bWeaponDrawn)
			{
				for (const TPair<int32, FTransform>& Node : WeaponLightNodes)
				{
					FLightInfo Light;
					if (AddOns->LightOfAddOn(Node.Key, Light) && (Light.Flags & SpotFlags) && !(Light.Flags & NegativeFlag)) Sources.Add({ Weapon, Node.Value, Light });
				}
			}
			// A helmet's lamp, the game's way: something worn with the override keyword (PipboyLightOverrideKeyword_DO:
			// PowerArmorHelmetLightOverride, on the mining helmet and power armour helmets) puts the override light
			// (PipboyLightOverride_DO: the headlamp) at the head.
			const FFormKey OverrideKeyword = DefaultObject(*Data, TEXT("PipboyLightOverrideKeyword_DO"));
			bool bOverride = false;
			for (const FCEFormRef& Worn : Appearance.Worn)
			{
				FItemRecordInfo Item;
				if (!OverrideKeyword.IsNull() && CEWorld::ReadItem(*Data, Worn.ToKey(), Item) && Item.Keywords.Contains(OverrideKeyword)) { bOverride = true; break; }
			}
			FLightInfo Lamp;
			if (bOverride && ReadLight(*Data, DefaultObject(*Data, TEXT("PipboyLightOverride_DO")), Lamp)) Sources.Add({ Head, FTransform::Identity, Lamp });
			// Lights on a worn model's own add-on nodes (helmets with lamps in their models).
			for (const FString& Path : WornModels)
			{
				for (int32 Index : AddOnsOfWorn(*Data, Path))
				{
					FLightInfo Light;
					if (AddOns->LightOfAddOn(Index, Light) && !(Light.Flags & NegativeFlag)) Sources.Add({ Head, FTransform::Identity, Light });
				}
			}
		}
		if (Sources.IsEmpty())
		{
			// The game's own: defaultPipboyLight (flashlight mods change it into a spot with a gobo).
			FLightInfo Light;
			if (ReadLight(*Data, ByEditorId(*Data, CEData::MakeTag("LIGH"), TEXT("defaultPipboyLight")), Light)) Sources.Add({ Wrist, FTransform::Identity, Light });
		}
		static IConsoleVariable* Intensity = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.LightIntensity"));
		for (const FSource& S : Sources)
		{
			const bool bSpot = (S.Light.Flags & SpotFlags) != 0;
			UTexture2D* Gobo = nullptr;
			float TanHalf = 0.f;
			ULocalLightComponent* Light = nullptr;
			if (bSpot)
			{
				USpotLightComponent* Spot = NewObject<USpotLightComponent>(this);
				const bool bBulb = CVarStyle.GetValueOnGameThread() == 1;
				const float Outer = FMath::Clamp(S.Light.FieldOfView * 0.5f * (bBulb ? FMath::Max(0.1f, CVarWiden.GetValueOnGameThread()) : 1.f), 1.f, 80.f);
				Spot->SetOuterConeAngle(Outer);
				Spot->SetInnerConeAngle(Outer * (1.f - FMath::Clamp(CVarSoftness.GetValueOnGameThread(), 0.f, 1.f)));
				// The beam pattern goes on once its texture is in (CarriedLightsAt's Gobo, below): a light function
				// with a texture still loading draws the whole beam black.
				if (bBulb && CVarGobo.GetValueOnGameThread() && GoboMaterial())
				{
					// The bulb's own beam in place of the record's pattern (ready at once: made in memory).
					Gobo = BulbBeamPattern();
					TanHalf = FMath::Tan(FMath::DegreesToRadians(Outer));
				}
				else if (CVarGobo.GetValueOnGameThread() && GoboMaterial() && !S.Light.Gobo.IsEmpty())
				{
					FCEAssetLoadStats Stats;
					Cache->LoadTextures({}, {}, Stats, { S.Light.Gobo });
					Gobo = Cache->FindTexture(S.Light.Gobo);
					// Not streamed: the streamer brings in mips for textures meshes draw, and a light function's only
					// once it gets round to forced ones (24 s with video memory over budget; the light waited dark, then
					// shone its plain wide cone). Small (a 512 or so beam pattern), so all mips stay in video memory.
					if (Gobo && !Gobo->NeverStream)
					{
						Gobo->NeverStream = true;
						Gobo->UpdateResource();
					}
					TanHalf = FMath::Tan(FMath::DegreesToRadians(Outer));
				}
				Light = Spot;
			}
			else Light = NewObject<UPointLightComponent>(this);
			UPointLightComponent* Point = CastChecked<UPointLightComponent>(Light);
			Point->bUseInverseSquaredFalloff = false;
			Point->LightFalloffExponent = FMath::Max(0.1f, S.Light.FalloffExponent);
			Point->SetSourceRadius(2.f);
			Light->SetMobility(EComponentMobility::Movable);
			Light->SetAttenuationRadius(float(S.Light.Radius * CEWorld::UnitsToCm));
			// An incandescent bulb's warm white (no LEDs in the atom age), else the record's colour.
			if (CVarStyle.GetValueOnGameThread() == 1) Light->SetLightColor(FLinearColor::MakeFromColorTemperature(FMath::Clamp(CVarTemperature.GetValueOnGameThread(), 1000.f, 12000.f)));
			else Light->SetLightColor(FLinearColor(FColor(S.Light.Color.R, S.Light.Color.G, S.Light.Color.B)));
			Light->SetIntensity(FMath::Max(0.f, S.Light.Fade) * (Intensity ? Intensity->GetFloat() : 1.f) * CVarBrightness.GetValueOnGameThread());
			Light->SetCastShadows((S.Light.Flags & ShadowFlags) != 0);
			Light->SetupAttachment(GetRootComponent());
			Light->SetUsingAbsoluteLocation(true);
			Light->SetUsingAbsoluteRotation(true);
			Light->SetVisibility(Gobo == nullptr);
			Light->SetVolumetricScatteringIntensity(CEWorld::LocalLightFogScatter());
			Light->RegisterComponent();
			CarriedLights.Add(Light);
			CarriedLightsAt.Add({ S.Kind, S.Local, Gobo, TanHalf });
			UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy light: %s %s %s, radius %u, fov %.0f, fade %.2f, flags %X%s%s"), *GetName(),
				S.Kind == Weapon ? TEXT("weapon") : S.Kind == Head ? TEXT("helmet") : TEXT("wrist"), bSpot ? TEXT("spot") : TEXT("omni"),
				S.Light.Radius, S.Light.FieldOfView, S.Light.Fade, S.Light.Flags, S.Light.Gobo.IsEmpty() ? TEXT("") : Gobo ? TEXT(", gobo ") : TEXT(", gobo not shown: "), *S.Light.Gobo);
		}
	}
	if (CarriedLights.IsEmpty()) return;

	// Each frame: where it is, and (spots) shining where the character looks, a little ahead so their own body doesn't shade it.
	USkeletalMeshComponent* Body = GetMesh();
	USkeletalMeshComponent* Arms = bFirstPersonShown && FirstPersonParts.Num() && FirstPersonParts[0] ? FirstPersonParts[0].Get() : nullptr;
	// First person: where the view looks. Seen from outside (third person, other players, NPCs) the lamp is on the
	// body, so it shines the way the body faces: the camera's aim can swing round behind the character (the beam
	// lit what was behind them, from the camera's side). The aim still turns it a little and tilts it up and down.
	FRotator Aim = GetBaseAimRotation();
	if (!Arms)
	{
		const float Facing = GetActorRotation().Yaw;
		Aim.Yaw = Facing + FMath::Clamp(FRotator::NormalizeAxis(Aim.Yaw - Facing), -35.f, 35.f);
		Aim.Pitch = FMath::Clamp(FRotator::NormalizeAxis(Aim.Pitch), -25.f, 40.f); // a held-out wrist, not the camera's look down
		Aim.Roll = 0.f;
	}
	const FVector Ahead = Aim.Vector();
	auto BoneAt = [](USkeletalMeshComponent* Skel, std::initializer_list<const TCHAR*> Names, FTransform& Out)
	{
		if (!Skel) return false;
		for (const TCHAR* Name : Names)
		{
			if (Skel->DoesSocketExist(Name)) { Out = Skel->GetSocketTransform(Name); return true; }
		}
		return false;
	};
	for (int32 i = 0; i < CarriedLights.Num(); ++i)
	{
		ULocalLightComponent* Light = CarriedLights[i];
		if (!Light) continue;
		FCarriedLightAt& At = CarriedLightsAt[i];
		// Dark until its beam pattern is in: its texture, then (set as the light function) the renderer's pipeline for it,
		// which the first use in a session compiles - drawn before that, the beam shows its whole cone, then narrows.
		// Ten seconds without it: shown anyway (the pattern still goes on when it's in).
		if (At.Gobo.IsValid() && At.Frames == 600 && !Light->IsVisible())
		{
			Light->SetVisibility(true);
			UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy light: %s beam pattern not ready yet (%s), shown without it"), *GetName(), At.bPatternSet ? TEXT("compiling") : TEXT("texture loading"));
		}
		if (UTexture2D* Gobo = At.Gobo.Get(); Gobo && !At.bPatternSet && Gobo->GetResource() && Gobo->IsFullyStreamedIn())
		{
			UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(GoboMaterial(), Light);
			Mid->SetTextureParameterValue(TEXT("Gobo"), Gobo);
			Mid->SetScalarParameterValue(TEXT("TanHalf"), At.TanHalf);
			Light->SetLightFunctionMaterial(Mid);
			At.bPatternSet = true;
		}
		if (At.bPatternSet && At.Gobo.IsValid())
		{
			// The session's first: drawn dim a moment (the renderer's first frames of a light function don't apply it).
			if (!bPatternDrawnOnce)
			{
				At.FullIntensity = Light->Intensity;
				Light->SetIntensity(At.FullIntensity * 0.001f);
				At.WarmUntil = GetWorld()->GetTimeSeconds() + 0.5;
			}
			Light->SetVisibility(true);
			At.Gobo.Reset();
			UE_LOG(LogCEWorld, Log, TEXT("Pip-Boy light: %s beam pattern on after %d frames%s"), *GetName(), At.Frames, bPatternDrawnOnce ? TEXT("") : TEXT(" (first: dim a moment)"));
		}
		if (At.WarmUntil > 0.0 && GetWorld()->GetTimeSeconds() >= At.WarmUntil)
		{
			Light->SetIntensity(At.FullIntensity);
			At.WarmUntil = 0.0;
			bPatternDrawnOnce = true;
		}
		FTransform Bone = GetActorTransform();
		FVector Where = GetActorLocation() + FVector(0, 0, 50);
		if (At.Kind == Weapon)
		{
			if (BoneAt(Arms, { TEXT("WEAPON") }, Bone) || BoneAt(Body, { TEXT("WEAPON"), TEXT("RArm_Hand") }, Bone)) Where = (At.Local * Bone).GetLocation();
			Where += Ahead * 5.0;
		}
		else if (At.Kind == Head)
		{
			// In first person the view is the head (the body's own head isn't posed for its owner then).
			const APlayerController* Pc = Cast<APlayerController>(GetController());
			if (Arms && Pc && Pc->PlayerCameraManager) Where = Pc->PlayerCameraManager->GetCameraLocation() + FVector(0, 0, 8);
			else if (BoneAt(Body, { TEXT("HEAD"), TEXT("Head") }, Bone)) Where = Bone.GetLocation() + FVector(0, 0, 6);
			Where += Ahead * 25.0;
		}
		else
		{
			if (BoneAt(Arms, { TEXT("PipboyBone"), TEXT("LArm_Hand") }, Bone) || BoneAt(Body, { TEXT("PipboyBone"), TEXT("LArm_Hand") }, Bone)) Where = Bone.GetLocation();
			Where += Ahead * (Light->IsA<USpotLightComponent>() ? 20.0 : 10.0);
		}
		// First person: spots meet the line of sight a way ahead (where the crosshair is), as a torch pointed at it
		// would. From outside: straight out from the lamp, the way the body faces.
		FVector Eye;
		FRotator EyeAim;
		GetActorEyesViewPoint(Eye, EyeAim);
		const FVector Target = Arms ? Eye + Ahead * 800.0 : Where + Ahead * 800.0;
		// Rolled with the view (not to the world's up): looking straight up, a direction alone leaves the roll to the
		// wrist's offset, and the beam pattern spun a quarter turn between 80 and 90 degrees.
		const FRotator Beam = At.Kind == Weapon ? Aim : FRotationMatrix::MakeFromXZ(Target - Where, FRotationMatrix(Aim).GetUnitAxis(EAxis::Z)).Rotator();
		Light->SetWorldLocationAndRotation(Where, Beam);
		if (++At.Frames == 1 || At.Frames == 90)
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Pip-Boy light: %s kind %d at %s (actor %s), aim %s"), *GetName(), At.Kind, *Where.ToString(), *GetActorLocation().ToString(), *Aim.ToString());
		}
	}
}
