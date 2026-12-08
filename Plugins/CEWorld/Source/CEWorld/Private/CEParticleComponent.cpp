// SPDX-License-Identifier: MIT
#include "CEWorld/CEParticleComponent.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CECoordinates.h"
#include "Camera/PlayerCameraManager.h"
#include "GameFramework/PlayerController.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<int32> CVarMaxParticles(TEXT("ce.Particles.Max"), 400,
		TEXT("Most live particles per particle system."));
	TAutoConsoleVariable<float> CVarParticleDistance(TEXT("ce.Particles.Distance"), 8000.f,
		TEXT("Particle systems farther than this from the camera (cm) stop emitting."));
	TAutoConsoleVariable<bool> CVarLogParticles(TEXT("ce.Particles.Log"), false,
		TEXT("Log, about once a second, each particle component with live particles (count per system and the sequence driving it)."));
	TAutoConsoleVariable<float> CVarParticleSize(TEXT("ce.Particles.SizeScale"), 1.f,
		TEXT("Multiplier on particle card sizes (1 = the card is twice the authored radius across)."));

	FVector Game(const FVector3f& V) { return FVector(V.X, -V.Y, V.Z); }
	float Vary(FRandomStream& R, float Base, float Variation) { return Base + Variation * (R.FRand() - 0.5f); }
}

UCEParticleComponent::UCEParticleComponent(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer)
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	SetCollisionEnabled(ECollisionEnabled::NoCollision);
	SetCastShadow(false);
	bUseAsyncCooking = false;
	Random.Initialize(FMath::Rand());
}

void UCEParticleComponent::SetModel(const FCEParticleModel* InModel)
{
	Model = InModel;
	ClearAllMeshSections();
	States.Reset();
	if (Model) States.SetNum(Model->Systems.Num());
	IdleTime = Random.FRand() * 10.f; // placed copies don't puff in step
}

void UCEParticleComponent::SetSequence(const FString& Name, float Time)
{
	Sequence = nullptr;
	if (Model && !Name.IsEmpty())
	{
		Sequence = Model->Sequences.FindByPredicate([&](const FNifSequence& S) { return S.Name.Equals(Name, ESearchCase::IgnoreCase); });
	}
	SequenceTime = Time;
}

int32 UCEParticleComponent::NumLiveParticles() const
{
	int32 N = 0;
	for (const FSystemState& S : States) N += S.Particles.Num();
	return N;
}

FTransform UCEParticleComponent::EmitterToWorld(const FNifParticleSystem& System) const
{
	FTransform T = CEWorld::ToUnrealTransform(System.Emitter.Rotation, System.Emitter.Translation, System.Emitter.Scale);
	if (PartFrames.IsValidIndex(System.Part))
	{
		const FNifTransform& Part = PartFrames[System.Part];
		T = T * CEWorld::ToUnrealTransform(Part.Rotation, Part.Translation, Part.Scale);
	}
	return T * GetComponentTransform();
}

void UCEParticleComponent::Emit(int32 SystemIndex, FSystemState& State, int32 Count)
{
	const FNifParticleSystem& S = Model->Systems[SystemIndex];
	const FTransform Emitter = EmitterToWorld(S);
	const double Scale = GetComponentScale().X * CEWorld::UnitsToCm;
	const int32 Max = CVarMaxParticles.GetValueOnGameThread();
	for (int32 n = 0; n < Count && State.Particles.Num() < Max; ++n)
	{
		FVector3f Local = FVector3f::ZeroVector;
		FVector3f Normal(0, 0, 1);
		switch (S.Shape)
		{
		case FNifParticleSystem::Box:
			Local = FVector3f(S.Extent.X * (Random.FRand() - 0.5f), S.Extent.Y * (Random.FRand() - 0.5f), S.Extent.Z * (Random.FRand() - 0.5f));
			break;
		case FNifParticleSystem::Sphere:
			Local = FVector3f(Random.GetUnitVector()) * S.Extent.X * FMath::Pow(Random.FRand(), 1.f / 3.f);
			break;
		case FNifParticleSystem::Cylinder:
		{
			const float A = Random.FRand() * UE_TWO_PI, R = S.Extent.X * FMath::Sqrt(Random.FRand());
			Local = FVector3f(R * FMath::Cos(A), R * FMath::Sin(A), S.Extent.Y * (Random.FRand() - 0.5f));
			break;
		}
		case FNifParticleSystem::Mesh:
		{
			const int32 i = Random.RandHelper(S.Points.Num());
			Local = S.Points[i];
			if (S.PointNormals.IsValidIndex(i)) Normal = S.PointNormals[i];
			break;
		}
		default:
			break;
		}
		// Direction: declination from the emitter's Z, planar angle about it (mesh emitters: by their velocity type).
		FVector3f Dir;
		if (S.Shape == FNifParticleSystem::Mesh && S.VelocityType == 0) Dir = Normal;
		else if (S.Shape == FNifParticleSystem::Mesh && S.VelocityType == 1) Dir = FVector3f(Random.GetUnitVector());
		else
		{
			const float Dec = Vary(Random, S.Declination, 2.f * S.DeclinationVariation);
			const float Pla = Vary(Random, S.PlanarAngle, 2.f * S.PlanarAngleVariation);
			Dir = FVector3f(FMath::Sin(Dec) * FMath::Cos(Pla), FMath::Sin(Dec) * FMath::Sin(Pla), FMath::Cos(Dec));
			if (S.Shape == FNifParticleSystem::Mesh)
			{
				// Along the emission axis instead of Z.
				Dir = FQuat4f::FindBetweenNormals(FVector3f(0, 0, 1), S.EmissionAxis.GetSafeNormal()).RotateVector(Dir);
			}
		}
		FParticle& P = State.Particles.AddDefaulted_GetRef();
		P.Position = Emitter.TransformPosition(Game(Local) * CEWorld::UnitsToCm);
		P.Velocity = Emitter.TransformVectorNoScale(Game(Dir)) * FMath::Max(0.f, Vary(Random, S.Speed, S.SpeedVariation)) * Scale;
		P.Life = FMath::Max(0.05f, Vary(Random, S.LifeSpan, S.LifeSpanVariation));
		P.Size = FMath::Max(0.f, Vary(Random, S.Radius, S.RadiusVariation)) * Scale;
		P.Angle = Vary(Random, S.RotationAngle, 2.f * S.RotationAngleVariation);
		P.Spin = Vary(Random, S.RotationSpeed, 2.f * S.RotationSpeedVariation) * (S.bRandomRotationSign && Random.FRand() < 0.5f ? -1.f : 1.f);
		P.Color = S.Color;
		const int32 Frames = S.Frames.Num();
		if (S.bAnimateFrames && Frames > 0)
		{
			P.FrameStart = S.StartFrame + Random.FRand() * S.StartFrameFudge;
			P.FrameRate = (S.FrameCount + Random.FRand() * S.FrameCountFudge) / P.Life;
		}
		else
		{
			P.FrameStart = Frames > 1 ? float(Random.RandHelper(Frames)) : 0.f;
		}
	}
}

void UCEParticleComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	if (!Model || DeltaTime <= 0.f) return;
	DeltaTime = FMath::Min(DeltaTime, 0.1f);
	IdleTime += DeltaTime;

	const APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
	const APlayerCameraManager* Camera = PC ? PC->PlayerCameraManager.Get() : nullptr;
	const FVector CameraAt = Camera ? Camera->GetCameraLocation() : GetComponentLocation();
	const double Far = CVarParticleDistance.GetValueOnGameThread();
	const bool bNear = FVector::DistSquared(CameraAt, GetComponentLocation()) < Far * Far;
	const FVector GameToWorld = GetComponentTransform().GetScale3D() * CEWorld::UnitsToCm;

	bool bAny = false;
	for (int32 s = 0; s < States.Num(); ++s)
	{
		const FNifParticleSystem& S = Model->Systems[s];
		FSystemState& State = States[s];
		// Age and move (gravity, drag); the dead go.
		const FVector Accel = GetComponentTransform().TransformVectorNoScale(Game(S.Acceleration)) * GameToWorld.X;
		const float Keep = S.Drag > 0.f ? FMath::Pow(FMath::Max(0.f, 1.f - S.Drag), DeltaTime * 30.f) : 1.f;
		for (int32 i = State.Particles.Num() - 1; i >= 0; --i)
		{
			FParticle& P = State.Particles[i];
			P.Age += DeltaTime;
			if (P.Age >= P.Life) { State.Particles.RemoveAtSwap(i, EAllowShrinking::No); continue; }
			P.Velocity = (P.Velocity + Accel * DeltaTime) * Keep;
			P.Position += P.Velocity * DeltaTime;
			P.Angle += P.Spin * DeltaTime;
		}
		// Birth: the playing sequence's keys for this emitter, else its own controller's (looping).
		float Rate = 0.f;
		bool bOn = false;
		const FNifEmitterTrack* Track = Sequence ? Sequence->Emitters.FindByPredicate([s](const FNifEmitterTrack& T) { return T.System == s; }) : nullptr;
		if (Track)
		{
			bOn = Track->SampleActive(SequenceTime);
			Rate = Track->SampleBirthRate(SequenceTime, S.BirthRate);
		}
		else if (S.bActive)
		{
			const float Span = S.IdleStop - S.IdleStart;
			const float T = Span > 0.f ? S.IdleStart + FMath::Fmod(IdleTime, Span) : 0.f;
			bOn = S.Idle.SampleActive(T);
			Rate = S.Idle.SampleBirthRate(T, S.BirthRate);
		}
		if (bOn && bEmitting && bNear && Rate > 0.f)
		{
			State.Owed += Rate * DeltaTime;
			const int32 Count = FMath::FloorToInt(State.Owed);
			State.Owed -= Count;
			if (Count > 0) Emit(s, State, Count);
		}
		else
		{
			State.Owed = 0.f;
		}
		bAny |= State.Particles.Num() > 0 || State.bSection;
	}
	if (bAny) BuildSections();
	if (CVarLogParticles.GetValueOnGameThread() && bAny && FMath::FloorToInt(IdleTime) != FMath::FloorToInt(IdleTime - DeltaTime))
	{
		FString Counts;
		for (int32 s = 0; s < States.Num(); ++s) if (States[s].Particles.Num())
		{
			FVector Mean = FVector::ZeroVector;
			for (const FParticle& P : States[s].Particles) Mean += P.Position;
			Mean /= States[s].Particles.Num();
			// In game units, for aiming at.
			const FVector E = EmitterToWorld(Model->Systems[s]).GetLocation();
			Counts += FString::Printf(TEXT(" %s=%d@(%.0f,%.0f,%.0f) emitter part %d (%.0f,%.0f,%.0f)"), *Model->Systems[s].Name, States[s].Particles.Num(),
				Mean.X / CEWorld::UnitsToCm, -Mean.Y / CEWorld::UnitsToCm, Mean.Z / CEWorld::UnitsToCm, Model->Systems[s].Part,
				E.X / CEWorld::UnitsToCm, -E.Y / CEWorld::UnitsToCm, E.Z / CEWorld::UnitsToCm);
		}
		UE_LOG(LogTemp, Log, TEXT("Particles at %s (%s %.1f s):%s"), *GetComponentLocation().ToString(), Sequence ? *Sequence->Name : TEXT("idle"), SequenceTime, *Counts);
	}
}

void UCEParticleComponent::BuildSections()
{
	const APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
	const APlayerCameraManager* Camera = PC ? PC->PlayerCameraManager.Get() : nullptr;
	if (!Camera) return;
	const FVector CameraAt = Camera->GetCameraLocation();
	const FRotationMatrix View(Camera->GetCameraRotation());
	const FVector Forward = View.GetUnitAxis(EAxis::X), Right = View.GetUnitAxis(EAxis::Y), Up = View.GetUnitAxis(EAxis::Z);
	const FTransform& ToWorld = GetComponentTransform();
	const float SizeScale = CVarParticleSize.GetValueOnGameThread();

	TArray<FVector> Vertices;
	TArray<int32> Triangles;
	TArray<FVector> Normals;
	TArray<FVector2D> UVs;
	TArray<FLinearColor> Colors;
	TArray<FProcMeshTangent> Tangents;
	for (int32 s = 0; s < States.Num(); ++s)
	{
		FSystemState& State = States[s];
		UMaterialInterface* Material = Model->Materials.IsValidIndex(s) ? Model->Materials[s] : nullptr;
		if (State.Particles.Num() == 0 || !Material)
		{
			if (State.bSection) { ClearMeshSection(s); State.bSection = false; }
			continue;
		}
		const FNifParticleSystem& S = Model->Systems[s];
		// Back to front: translucent cards blend in draw order.
		State.Particles.Sort([&](const FParticle& A, const FParticle& B) { return FVector::DistSquared(A.Position, CameraAt) > FVector::DistSquared(B.Position, CameraAt); });
		Vertices.Reset(); Triangles.Reset(); Normals.Reset(); UVs.Reset(); Colors.Reset(); Tangents.Reset();
		const FVector Normal = ToWorld.InverseTransformVectorNoScale(-Forward);
		for (const FParticle& P : State.Particles)
		{
			const float Age = P.Age / P.Life;
			const float Size = P.Size * S.ScaleAt(Age, P.Age, P.Life) * SizeScale;
			if (Size <= 0.f) continue;
			FLinearColor C = S.ColorAt(Age) * P.Color;
			// Texture frame (u, width, v, height).
			FVector4f Frame(0, 1, 0, 1);
			if (S.Frames.Num() > 0)
			{
				int32 F = FMath::FloorToInt(P.FrameStart + P.FrameRate * P.Age);
				const int32 Last = S.bAnimateFrames ? FMath::Clamp(int32(S.EndFrame), 0, S.Frames.Num() - 1) : S.Frames.Num() - 1;
				if (F > Last)
				{
					const int32 Loop = FMath::Clamp(int32(S.LoopStartFrame), 0, Last);
					F = Loop + (F - Loop) % FMath::Max(1, Last - Loop + 1);
				}
				Frame = S.Frames[FMath::Clamp(F, 0, S.Frames.Num() - 1)];
			}
			const float Tall = Frame.Y > 0.f ? Frame.W / Frame.Y : 1.f;
			FVector Across = Right, Along = Up;
			float HalfAcross = Size, HalfAlong = Size;
			if (S.bVelocityAligned && !P.Velocity.IsNearlyZero())
			{
				// The long side along the motion as seen from the camera (sparks streak).
				const FVector Seen = P.Velocity - Forward * FVector::DotProduct(P.Velocity, Forward);
				if (!Seen.IsNearlyZero())
				{
					Along = Seen.GetSafeNormal();
					Across = FVector::CrossProduct(Forward, Along);
					HalfAlong = Size * FMath::Max(1.f, Tall);
				}
			}
			else if (P.Angle != 0.f)
			{
				const float Cos = FMath::Cos(P.Angle), Sin = FMath::Sin(P.Angle);
				const FVector R2 = Right * Cos + Up * Sin;
				Along = Up * Cos - Right * Sin;
				Across = R2;
			}
			const int32 Base = Vertices.Num();
			const FVector Corners[4] = {
				P.Position - Across * HalfAcross + Along * HalfAlong, P.Position + Across * HalfAcross + Along * HalfAlong,
				P.Position + Across * HalfAcross - Along * HalfAlong, P.Position - Across * HalfAcross - Along * HalfAlong };
			const FVector2D Corner[4] = { { Frame.X, Frame.Z }, { Frame.X + Frame.Y, Frame.Z }, { Frame.X + Frame.Y, Frame.Z + Frame.W }, { Frame.X, Frame.Z + Frame.W } };
			// The card's texture axes, so its normal map lights it the right way up: U runs along Across, V down Along
			// (Unreal derives the bitangent as normal x tangent; flip it where that points up the card).
			const FProcMeshTangent Tangent(ToWorld.InverseTransformVectorNoScale(Across),
				FVector::DotProduct(FVector::CrossProduct(-Forward, Across), Along) > 0.f);
			for (int32 k = 0; k < 4; ++k)
			{
				Vertices.Add(ToWorld.InverseTransformPosition(Corners[k]));
				Normals.Add(Normal);
				UVs.Add(Corner[k]);
				Colors.Add(C);
				Tangents.Add(Tangent);
			}
			Triangles.Append({ Base, Base + 2, Base + 1, Base, Base + 3, Base + 2 });
		}
		if (Vertices.Num() == 0)
		{
			if (State.bSection) { ClearMeshSection(s); State.bSection = false; }
			continue;
		}
		CreateMeshSection_LinearColor(s, Vertices, Triangles, Normals, UVs, Colors, Tangents, false);
		SetMaterial(s, Material);
		State.bSection = true;
	}
}
