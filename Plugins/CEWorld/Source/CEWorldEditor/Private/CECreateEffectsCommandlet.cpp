// SPDX-License-Identifier: MIT
#include "CECreateEffectsCommandlet.h"
#include "NiagaraSystem.h"
#include "NiagaraEmitterHandle.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

DEFINE_LOG_CATEGORY_STATIC(LogCEEffects, Log, All);

namespace
{
	const TCHAR* const TemplatePath = TEXT("/Niagara/DefaultAssets/Templates/Systems/FountainLightweight.FountainLightweight");
	const TCHAR* const EffectsFolder = TEXT("/CEWorld/Effects");

	// The lightweight emitter class is internal to Niagara: it's handled as a UObject (which it is, singly derived)
	// and set up through reflection.
	UObject* AsObject(UNiagaraStatelessEmitter* Emitter) { return reinterpret_cast<UObject*>(Emitter); }
	UNiagaraStatelessEmitter* AsEmitter(UObject* Object) { return reinterpret_cast<UNiagaraStatelessEmitter*>(Object); }

	void DumpObject(UObject* Object, const FString& Indent)
	{
		if (!Object) return;
		UE_LOG(LogCEEffects, Display, TEXT("%s%s (%s)"), *Indent, *Object->GetName(), *Object->GetClass()->GetName());
		for (TFieldIterator<FProperty> It(Object->GetClass()); It; ++It)
		{
			FProperty* Property = *It;
			if (!Property->HasAnyPropertyFlags(CPF_Edit)) continue;
			if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
			{
				if (const FObjectProperty* Inner = CastField<FObjectProperty>(Array->Inner))
				{
					FScriptArrayHelper Helper(Array, Array->ContainerPtrToValuePtr<void>(Object));
					for (int32 i = 0; i < Helper.Num(); ++i)
					{
						DumpObject(Inner->GetObjectPropertyValue(Helper.GetRawPtr(i)), Indent + TEXT("    "));
					}
					continue;
				}
			}
			FString Text;
			Property->ExportTextItem_InContainer(Text, Object, nullptr, Object, PPF_None);
			UE_LOG(LogCEEffects, Display, TEXT("%s  .%s = %s"), *Indent, *Property->GetName(), *Text.Left(600));
		}
	}

	/** Objects in an instanced object array property (the emitter's Modules, RendererProperties). */
	TArray<UObject*> ObjectArray(UObject* Owner, const TCHAR* Name)
	{
		TArray<UObject*> Out;
		const FArrayProperty* Array = CastField<FArrayProperty>(Owner->GetClass()->FindPropertyByName(Name));
		const FObjectProperty* Inner = Array ? CastField<FObjectProperty>(Array->Inner) : nullptr;
		if (!Inner) return Out;
		FScriptArrayHelper Helper(Array, Array->ContainerPtrToValuePtr<void>(Owner));
		for (int32 i = 0; i < Helper.Num(); ++i)
		{
			if (UObject* Object = Inner->GetObjectPropertyValue(Helper.GetRawPtr(i))) Out.Add(Object);
		}
		return Out;
	}

	/** Sets a property from its text form and lets the owner react as if edited (distributions rebuild their values). */
	bool Set(UObject* Object, const TCHAR* Name, const FString& Text)
	{
		FProperty* Property = Object ? Object->GetClass()->FindPropertyByName(Name) : nullptr;
		if (!Property)
		{
			UE_LOG(LogCEEffects, Error, TEXT("%s has no property %s"), Object ? *Object->GetClass()->GetName() : TEXT("(null)"), Name);
			return false;
		}
		Object->PreEditChange(Property);
		if (!Property->ImportText_InContainer(*Text, Object, Object, PPF_None))
		{
			UE_LOG(LogCEEffects, Error, TEXT("%s.%s: can't read \"%s\""), *Object->GetClass()->GetName(), Name, *Text);
			return false;
		}
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Object->PostEditChangeProperty(Event);
		return true;
	}

	// Distribution text (the values are what Niagara builds the rest from).
	FString Num(double V) { return FString::Printf(TEXT("%f"), V); }
	FString Const(double V) { return FString::Printf(TEXT("(Mode=UniformConstant,ChannelConstantsAndRanges=(%s))"), *Num(V)); }
	FString Range(double A, double B) { return FString::Printf(TEXT("(Mode=UniformRange,ChannelConstantsAndRanges=(%s,%s))"), *Num(A), *Num(B)); }
	FString Vec(const FVector& V)
	{
		return FString::Printf(TEXT("(Mode=NonUniformConstant,ChannelConstantsAndRanges=(%s,%s,%s))"), *Num(V.X), *Num(V.Y), *Num(V.Z));
	}
	FString ColorRange(const FLinearColor& A, const FLinearColor& B)
	{
		return FString::Printf(TEXT("(Mode=NonUniformRange,ChannelConstantsAndRanges=(%s,%s,%s,%s,%s,%s,%s,%s))"), *Num(A.R), *Num(A.G), *Num(A.B),
			*Num(A.A), *Num(B.R), *Num(B.G), *Num(B.B), *Num(B.A));
	}
	/** Values over the particle's life, evenly spaced. */
	FString OverLife(const TArray<float>& Flat)
	{
		TArray<FString> Parts;
		for (float V : Flat) Parts.Add(Num(V));
		return FString::Printf(TEXT("(Mode=Array,ChannelConstantsAndRanges=(%s))"), *FString::Join(Parts, TEXT(",")));
	}
	FString ColorsOverLife(const TArray<FLinearColor>& Colors)
	{
		TArray<float> Flat;
		for (const FLinearColor& C : Colors) Flat.Append({ C.R, C.G, C.B, C.A });
		return OverLife(Flat);
	}
	FString SizesOverLife(const TArray<float>& Sizes)
	{
		TArray<float> Flat;
		for (float S : Sizes) Flat.Append({ S, S });
		return OverLife(Flat);
	}

	/** One emitter's look and motion (local space: +X is downwind, the component is turned to face the wind). */
	struct FEmitterSpec
	{
		FName Name;
		float Rate = 10.f;
		FVector2f Lifetime = FVector2f(1.f, 1.f);
		FLinearColor ColorA, ColorB;
		FVector2f Size = FVector2f(10.f, 10.f);
		FVector2f Rotation = FVector2f(0.f, 360.f);
		/** Sphere radius, or a box when BoxSize is set. */
		float SphereRadius = 10.f;
		FVector BoxSize = FVector::ZeroVector;
		FVector2f Speed = FVector2f(50.f, 100.f);
		float ConeAngle = 15.f;
		/** Upward buoyancy (gravity, cm/s²). */
		float Lift = 0.f;
		/** Downwind push (cm/s²). */
		float Wind = 0.f;
		float Drag = 0.f;
		/** Curl noise (strength, frequency); zero strength leaves it off. */
		FVector2f Noise = FVector2f::ZeroVector;
		TArray<FLinearColor> ColorScale;
		TArray<float> SizeScale;
		FString Material;
		bool bSortByDistance = false;
		FBox Bounds = FBox(FVector(-200), FVector(200));
	};

	UObject* FindModule(const TArray<UObject*>& Modules, const TCHAR* Suffix)
	{
		const FString Name = FString(TEXT("NiagaraStatelessModule_")) + Suffix;
		for (UObject* Module : Modules)
		{
			if (Module->GetClass()->GetName() == Name) return Module;
		}
		UE_LOG(LogCEEffects, Error, TEXT("No module %s"), *Name);
		return nullptr;
	}

	bool Configure(UObject* Emitter, const FEmitterSpec& Spec, int32 Seed)
	{
		bool bOk = true;
		bOk &= Set(Emitter, TEXT("RandomSeed"), FString::FromInt(Seed));
		bOk &= Set(Emitter, TEXT("FixedBounds"), FString::Printf(TEXT("(Min=(X=%f,Y=%f,Z=%f),Max=(X=%f,Y=%f,Z=%f),IsValid=True)"),
			Spec.Bounds.Min.X, Spec.Bounds.Min.Y, Spec.Bounds.Min.Z, Spec.Bounds.Max.X, Spec.Bounds.Max.Y, Spec.Bounds.Max.Z));
		// Spawn infos sit in an array (not rebuilt from the values on edit): Min and Max are what the rate is read from.
		bOk &= Set(Emitter, TEXT("SpawnInfos"), FString::Printf(TEXT("((Type=Rate,Rate=(Min=%s,Max=%s,Mode=UniformConstant,ChannelConstantsAndRanges=(%s))))"),
			*Num(Spec.Rate), *Num(Spec.Rate), *Num(Spec.Rate)));

		const TArray<UObject*> Modules = ObjectArray(Emitter, TEXT("Modules"));
		auto Enable = [&](UObject* Module, bool bOn) { if (Module) bOk &= Set(Module, TEXT("bModuleEnabled"), bOn ? TEXT("True") : TEXT("False")); };
		auto SetOn = [&](UObject* Module, const TCHAR* Name, const FString& Text) { bOk &= Module && Set(Module, Name, Text); };

		UObject* Init = FindModule(Modules, TEXT("InitializeParticle"));
		SetOn(Init, TEXT("LifetimeDistribution"), Range(Spec.Lifetime.X, Spec.Lifetime.Y));
		SetOn(Init, TEXT("ColorDistribution"), ColorRange(Spec.ColorA, Spec.ColorB));
		SetOn(Init, TEXT("SpriteSizeDistribution"), Range(Spec.Size.X, Spec.Size.Y));
		SetOn(Init, TEXT("SpriteRotationDistribution"), Range(Spec.Rotation.X, Spec.Rotation.Y));

		UObject* Shape = FindModule(Modules, TEXT("ShapeLocation"));
		if (Spec.BoxSize.IsZero())
		{
			SetOn(Shape, TEXT("ShapePrimitive"), TEXT("Sphere"));
			SetOn(Shape, TEXT("SphereRadius"), Range(0.0, Spec.SphereRadius));
		}
		else
		{
			SetOn(Shape, TEXT("ShapePrimitive"), TEXT("Box"));
			SetOn(Shape, TEXT("BoxSize"), Vec(Spec.BoxSize));
		}

		UObject* Velocity = FindModule(Modules, TEXT("AddVelocity"));
		SetOn(Velocity, TEXT("ConeVelocityDistribution"), Range(Spec.Speed.X, Spec.Speed.Y));
		SetOn(Velocity, TEXT("ConeAngle"), Num(Spec.ConeAngle));

		SetOn(FindModule(Modules, TEXT("GravityForce")), TEXT("GravityDistribution"), Vec(FVector(0, 0, Spec.Lift)));
		UObject* Push = FindModule(Modules, TEXT("AccelerationForce"));
		Enable(Push, Spec.Wind != 0.f);
		SetOn(Push, TEXT("AccelerationDistribution"), Vec(FVector(Spec.Wind, 0, 0)));
		UObject* Drag = FindModule(Modules, TEXT("Drag"));
		Enable(Drag, Spec.Drag > 0.f);
		SetOn(Drag, TEXT("DragDistribution"), Const(Spec.Drag));
		UObject* Curl = FindModule(Modules, TEXT("CurlNoiseForce"));
		Enable(Curl, Spec.Noise.X > 0.f);
		SetOn(Curl, TEXT("NoiseStrength"), Num(Spec.Noise.X));
		SetOn(Curl, TEXT("NoiseFrequency"), Num(FMath::Max(1.f, Spec.Noise.Y)));
		// The component's scale sizes the fire (sprites and speeds with it).
		Enable(FindModule(Modules, TEXT("ApplyOwnerScaleToAttributes")), true);

		UObject* ColorScale = FindModule(Modules, TEXT("ScaleColor"));
		Enable(ColorScale, Spec.ColorScale.Num() > 0);
		if (Spec.ColorScale.Num()) SetOn(ColorScale, TEXT("ScaleDistribution"), ColorsOverLife(Spec.ColorScale));
		UObject* SizeScale = FindModule(Modules, TEXT("ScaleSpriteSize"));
		Enable(SizeScale, Spec.SizeScale.Num() > 0);
		if (Spec.SizeScale.Num()) SetOn(SizeScale, TEXT("ScaleDistribution"), SizesOverLife(Spec.SizeScale));

		for (UObject* Renderer : ObjectArray(Emitter, TEXT("RendererProperties")))
		{
			SetOn(Renderer, TEXT("Material"), FString::Printf(TEXT("/Script/Engine.Material'%s'"), *Spec.Material));
			SetOn(Renderer, TEXT("bCastShadows"), TEXT("False"));
			SetOn(Renderer, TEXT("SortMode"), Spec.bSortByDistance ? TEXT("ViewDistance") : TEXT("None"));
		}
		return bOk;
	}

	/** A system of the given emitters, from the lightweight template, saved under EffectsFolder. */
	bool BuildSystem(const FString& Name, const TArray<FEmitterSpec>& Emitters)
	{
		UNiagaraSystem* Template = LoadObject<UNiagaraSystem>(nullptr, TemplatePath);
		if (!Template || Template->GetEmitterHandles().Num() != 1 || !Template->GetEmitterHandles()[0].GetStatelessEmitter())
		{
			UE_LOG(LogCEEffects, Error, TEXT("Template %s isn't a single lightweight emitter"), TemplatePath);
			return false;
		}
		const FString PackageName = FString(EffectsFolder) / Name;
		UPackage* Package = CreatePackage(*PackageName);
		Package->FullyLoad();
		if (UObject* Old = StaticFindObject(UObject::StaticClass(), Package, *Name))
		{
			Old->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
		}
		UNiagaraSystem* System = DuplicateObject<UNiagaraSystem>(Template, Package, *Name);
		System->SetFlags(RF_Public | RF_Standalone);
		UObject* Source = AsObject(System->GetEmitterHandles()[0].GetStatelessEmitter());

		bool bOk = true;
		for (int32 e = 0; e < Emitters.Num(); ++e)
		{
			UObject* Emitter = Source;
			if (e > 0)
			{
				Emitter = DuplicateObject<UObject>(Source, System, Emitters[e].Name);
				FNiagaraEmitterHandle Handle(*AsEmitter(Emitter));
				System->AddEmitterHandleDirect(Handle);
			}
			bOk &= Configure(Emitter, Emitters[e], 1000 + e);
		}
		// Named after configuring (the first emitter is the template's, renamed).
		for (int32 e = 0; e < Emitters.Num(); ++e)
		{
			System->GetEmitterHandles()[e].SetName(Emitters[e].Name, *System);
		}
		System->RequestCompile(true);
		System->WaitForCompilationComplete(true, false);
		if (!bOk)
		{
			UE_LOG(LogCEEffects, Error, TEXT("%s: settings failed (not saved)"), *Name);
			return false;
		}
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		const FString File = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		if (!UPackage::SavePackage(Package, System, *File, Args))
		{
			UE_LOG(LogCEEffects, Error, TEXT("%s: save failed"), *File);
			return false;
		}
		UE_LOG(LogCEEffects, Display, TEXT("Saved %s (%d emitters)"), *PackageName, Emitters.Num());
		return true;
	}

	const TCHAR* const FireMaterial = TEXT("/CEWorld/Materials/M_CE_Fire.M_CE_Fire");
	const TCHAR* const SmokeMaterial = TEXT("/CEWorld/Materials/M_CE_Smoke.M_CE_Smoke");

	/** A small fire (a burning branch, stump or leaf pile): flames, sparks and smoke. Scaled by its component. */
	bool BuildFire()
	{
		FEmitterSpec Flames;
		Flames.Name = TEXT("Flames");
		Flames.Rate = 40.f;
		Flames.Lifetime = { 0.5f, 1.0f };
		Flames.ColorA = FLinearColor(6.f, 2.6f, 0.6f, 1.f);
		Flames.ColorB = FLinearColor(5.f, 1.4f, 0.25f, 1.f);
		Flames.Size = { 25.f, 45.f };
		Flames.Rotation = { -15.f, 15.f };
		Flames.SphereRadius = 18.f;
		Flames.Speed = { 40.f, 110.f };
		Flames.ConeAngle = 12.f;
		Flames.Lift = 120.f;
		Flames.Wind = 60.f;
		Flames.Drag = 0.8f;
		Flames.ColorScale = { FLinearColor(1, 1, 1, 0), FLinearColor(1, 1, 1, 1), FLinearColor(1, 0.8f, 0.7f, 0.9f), FLinearColor(0.9f, 0.5f, 0.35f, 0.5f),
			FLinearColor(0.6f, 0.3f, 0.2f, 0) };
		Flames.SizeScale = { 0.6f, 1.f, 0.85f, 0.45f };
		Flames.Material = FireMaterial;
		Flames.Bounds = FBox(FVector(-150, -150, -50), FVector(250, 150, 300));

		FEmitterSpec Sparks;
		Sparks.Name = TEXT("Sparks");
		Sparks.Rate = 8.f;
		Sparks.Lifetime = { 1.5f, 3.5f };
		Sparks.ColorA = FLinearColor(14.f, 5.f, 1.f, 1.f);
		Sparks.ColorB = FLinearColor(10.f, 2.5f, 0.5f, 1.f);
		Sparks.Size = { 1.5f, 3.5f };
		Sparks.SphereRadius = 20.f;
		Sparks.Speed = { 150.f, 320.f };
		Sparks.ConeAngle = 30.f;
		Sparks.Lift = 20.f;
		Sparks.Wind = 90.f;
		Sparks.Drag = 0.3f;
		Sparks.Noise = { 80.f, 60.f };
		Sparks.ColorScale = { FLinearColor(1, 1, 1, 1), FLinearColor(1, 0.8f, 0.6f, 1), FLinearColor(1, 0.5f, 0.3f, 0.6f), FLinearColor(1, 0.3f, 0.2f, 0) };
		Sparks.Material = FireMaterial;
		Sparks.Bounds = FBox(FVector(-400, -400, -100), FVector(1200, 400, 1200));

		FEmitterSpec Smoke;
		Smoke.Name = TEXT("Smoke");
		Smoke.Rate = 5.f;
		Smoke.Lifetime = { 4.f, 7.f };
		// Albedo (the smoke is lit).
		Smoke.ColorA = FLinearColor(0.10f, 0.09f, 0.085f, 0.45f);
		Smoke.ColorB = FLinearColor(0.18f, 0.16f, 0.15f, 0.6f);
		Smoke.Size = { 50.f, 90.f };
		Smoke.SphereRadius = 25.f;
		Smoke.Speed = { 60.f, 120.f };
		Smoke.ConeAngle = 10.f;
		Smoke.Lift = 40.f;
		Smoke.Wind = 80.f;
		Smoke.Drag = 0.4f;
		Smoke.ColorScale = { FLinearColor(1, 1, 1, 0), FLinearColor(1, 1, 1, 1), FLinearColor(1, 1, 1, 0.7f), FLinearColor(1, 1, 1, 0) };
		Smoke.SizeScale = { 0.6f, 1.4f, 2.6f, 3.6f };
		Smoke.Material = SmokeMaterial;
		Smoke.bSortByDistance = true;
		Smoke.Bounds = FBox(FVector(-600, -600, -100), FVector(2500, 600, 2000));

		// Smoke first: drawn behind the flames.
		return BuildSystem(TEXT("NS_CE_Fire"), { Smoke, Flames, Sparks });
	}

	/** A flamer's stream: fire thrown along local +Z (the component is turned to the aim), ~7 m at full reach. */
	bool BuildFlamer()
	{
		FEmitterSpec Flames;
		Flames.Name = TEXT("Stream");
		Flames.Rate = 140.f;
		Flames.Lifetime = { 0.35f, 0.55f };
		Flames.ColorA = FLinearColor(7.f, 2.8f, 0.6f, 1.f);
		Flames.ColorB = FLinearColor(5.f, 1.5f, 0.3f, 1.f);
		Flames.Size = { 10.f, 20.f };
		Flames.SphereRadius = 4.f;
		Flames.Speed = { 1100.f, 1500.f };
		Flames.ConeAngle = 5.f;
		Flames.Lift = 80.f;
		Flames.Drag = 1.2f;
		Flames.Noise = { 60.f, 80.f };
		Flames.ColorScale = { FLinearColor(0.6f, 0.8f, 1.2f, 0.7f), FLinearColor(1, 1, 1, 1), FLinearColor(1, 0.7f, 0.5f, 0.8f), FLinearColor(0.7f, 0.35f, 0.2f, 0) };
		Flames.SizeScale = { 0.4f, 1.6f, 3.6f, 5.5f };
		Flames.Material = FireMaterial;
		Flames.Bounds = FBox(FVector(-300, -300, -100), FVector(300, 300, 1000));

		FEmitterSpec Smoke;
		Smoke.Name = TEXT("Smoke");
		Smoke.Rate = 18.f;
		Smoke.Lifetime = { 0.8f, 1.4f };
		Smoke.ColorA = FLinearColor(0.08f, 0.07f, 0.07f, 0.35f);
		Smoke.ColorB = FLinearColor(0.15f, 0.13f, 0.12f, 0.5f);
		Smoke.Size = { 30.f, 50.f };
		Smoke.SphereRadius = 10.f;
		Smoke.Speed = { 500.f, 800.f };
		Smoke.ConeAngle = 8.f;
		Smoke.Lift = 60.f;
		Smoke.Drag = 1.5f;
		Smoke.ColorScale = { FLinearColor(1, 1, 1, 0), FLinearColor(1, 1, 1, 1), FLinearColor(1, 1, 1, 0) };
		Smoke.SizeScale = { 1.f, 3.f, 5.f };
		Smoke.Material = SmokeMaterial;
		Smoke.bSortByDistance = true;
		Smoke.Bounds = FBox(FVector(-500, -500, -100), FVector(500, 500, 1200));
		return BuildSystem(TEXT("NS_CE_Flamer"), { Smoke, Flames });
	}

	/**
	 * Where a round strikes: a puff of dust, or sparks off metal, along local +Z (the component is turned to the
	 * surface's normal). Spawned for a moment, then left to settle.
	 */
	bool BuildImpacts()
	{
		FEmitterSpec Dust;
		Dust.Name = TEXT("Dust");
		Dust.Rate = 350.f;
		Dust.Lifetime = { 0.5f, 1.2f };
		Dust.ColorA = FLinearColor(0.55f, 0.5f, 0.44f, 0.6f);
		Dust.ColorB = FLinearColor(0.7f, 0.65f, 0.58f, 0.8f);
		Dust.Size = { 10.f, 22.f };
		Dust.SphereRadius = 2.f;
		Dust.Speed = { 60.f, 260.f };
		Dust.ConeAngle = 35.f;
		Dust.Lift = -120.f;
		Dust.Drag = 3.f;
		Dust.ColorScale = { FLinearColor(1, 1, 1, 1), FLinearColor(1, 1, 1, 0.6f), FLinearColor(1, 1, 1, 0) };
		Dust.SizeScale = { 1.f, 2.2f, 3.2f };
		Dust.Material = SmokeMaterial;
		Dust.bSortByDistance = true;
		Dust.Bounds = FBox(FVector(-150, -150, -100), FVector(150, 150, 250));

		FEmitterSpec Chips;
		Chips.Name = TEXT("Chips");
		Chips.Rate = 250.f;
		Chips.Lifetime = { 0.3f, 0.7f };
		Chips.ColorA = FLinearColor(0.2f, 0.18f, 0.15f, 1.f);
		Chips.ColorB = FLinearColor(0.35f, 0.32f, 0.28f, 1.f);
		Chips.Size = { 0.6f, 1.4f };
		Chips.SphereRadius = 1.f;
		Chips.Speed = { 250.f, 600.f };
		Chips.ConeAngle = 45.f;
		Chips.Lift = -980.f;
		Chips.Drag = 0.5f;
		Chips.Material = SmokeMaterial;
		Chips.Bounds = FBox(FVector(-250, -250, -250), FVector(250, 250, 300));
		if (!BuildSystem(TEXT("NS_CE_ImpactDust"), { Dust, Chips })) return false;

		FEmitterSpec Sparks;
		Sparks.Name = TEXT("Sparks");
		Sparks.Rate = 400.f;
		Sparks.Lifetime = { 0.12f, 0.35f };
		Sparks.ColorA = FLinearColor(16.f, 8.f, 2.f, 1.f);
		Sparks.ColorB = FLinearColor(12.f, 5.f, 1.f, 1.f);
		Sparks.Size = { 0.5f, 1.3f };
		Sparks.SphereRadius = 1.f;
		Sparks.Speed = { 400.f, 1000.f };
		Sparks.ConeAngle = 55.f;
		Sparks.Lift = -980.f;
		Sparks.Drag = 1.f;
		Sparks.ColorScale = { FLinearColor(1, 1, 1, 1), FLinearColor(1, 0.6f, 0.3f, 0.8f), FLinearColor(1, 0.3f, 0.1f, 0) };
		Sparks.Material = FireMaterial;
		Sparks.Bounds = FBox(FVector(-300, -300, -300), FVector(300, 300, 300));

		FEmitterSpec Smoke = Dust;
		Smoke.Name = TEXT("Smoke");
		Smoke.Rate = 120.f;
		Smoke.ColorA = FLinearColor(0.5f, 0.49f, 0.47f, 0.35f);
		Smoke.ColorB = FLinearColor(0.62f, 0.6f, 0.58f, 0.5f);
		Smoke.Size = { 6.f, 12.f };
		return BuildSystem(TEXT("NS_CE_ImpactSparks"), { Smoke, Sparks });
	}

	/** Embers on the wind through a firestorm: a 50 m box of drifting sparks (local +X downwind). */
	bool BuildEmbers()
	{
		FEmitterSpec Embers;
		Embers.Name = TEXT("Embers");
		Embers.Rate = 80.f;
		Embers.Lifetime = { 5.f, 9.f };
		Embers.ColorA = FLinearColor(12.f, 4.f, 0.8f, 1.f);
		Embers.ColorB = FLinearColor(8.f, 2.f, 0.4f, 1.f);
		Embers.Size = { 2.f, 5.f };
		Embers.BoxSize = FVector(5000, 5000, 1200);
		Embers.Speed = { 20.f, 60.f };
		Embers.ConeAngle = 60.f;
		Embers.Lift = 15.f;
		Embers.Wind = 120.f;
		Embers.Drag = 0.2f;
		Embers.Noise = { 120.f, 200.f };
		Embers.ColorScale = { FLinearColor(1, 1, 1, 0), FLinearColor(1, 1, 1, 1), FLinearColor(1, 0.6f, 0.4f, 0.6f), FLinearColor(1, 1, 1, 1),
			FLinearColor(1, 0.5f, 0.3f, 0) };
		Embers.Material = FireMaterial;
		Embers.Bounds = FBox(FVector(-3500, -3500, -1000), FVector(5000, 3500, 2500));
		return BuildSystem(TEXT("NS_CE_Embers"), { Embers });
	}
}

int32 UCECreateEffectsCommandlet::Main(const FString& Params)
{
	FString DumpPath;
	if (FParse::Value(*Params, TEXT("Dump="), DumpPath))
	{
		UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr, *DumpPath);
		if (!System)
		{
			UE_LOG(LogCEEffects, Error, TEXT("No system %s"), *DumpPath);
			return 1;
		}
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			UE_LOG(LogCEEffects, Display, TEXT("Emitter %s, mode %d"), *Handle.GetName().ToString(), int32(Handle.GetEmitterMode()));
			DumpObject(AsObject(Handle.GetStatelessEmitter()), TEXT("  "));
		}
		return 0;
	}
	const bool bOk = BuildFire() && BuildEmbers() && BuildFlamer() && BuildImpacts();
	return bOk ? 0 : 1;
}
