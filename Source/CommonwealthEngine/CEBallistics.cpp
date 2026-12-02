// SPDX-License-Identifier: MIT
// Commonwealth Ballistics - Penetration System (Commonwealth Ballistics.dll), built in when installed: rounds go
// through what they hit by its material and their caliber, losing damage as they go, and NPCs know thin cover won't
// save them. Following the mod's description and its plugin's data: the ammo tiers (Adv_Ammo085 .. Adv_Ammo300, a
// multiplier of 0.85 to 3.0), the projectiles that penetrate at the base tier (Adv_Penetration_ProjectileFallback),
// the creature keyword lists (robots, mirelurks, insects, glowing ones); its ini's playerOnlyPenetration and enableNpcAi.
// The thicknesses and resistances are ours (the DLL isn't read). Its convertMissileToBeam is how rounds are here
// already: gun shots are traced at once.

#include "CECharacter.h"
#include "CommonwealthEngine.h"
#include "Components/CapsuleComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<float> CVarPenetration(TEXT("ce.Ballistics.Penetration"), 20.f,
		TEXT("Commonwealth Ballistics: centimetres of wood a round of the base tier (1.0) goes through; tiers scale it."));
	TAutoConsoleVariable<bool> CVarBallisticsLog(TEXT("ce.Ballistics.Log"), false, TEXT("Logs rounds going through things."));

	/** The mod's lists, read once per game data. */
	struct FBallistics
	{
		TWeakPtr<const FCEGameData> For;
		bool bOn = false, bPlayerOnly = false, bNpcAi = true;
		TMap<FFormKey, float> AmmoTier;
		TSet<FFormKey> Fallback;
		TArray<FFormKey> Robots, Mirelurks, Insects, Glowing;
	};
	FBallistics& BallisticsCache() { static FBallistics B; return B; }

	TSharedPtr<const FCEGameData> BallisticsData(const AActor& A)
	{
		UCEWorldSubsystem* World = A.GetGameInstance() ? A.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	const FBallistics& BallisticsOf(const AActor& A)
	{
		FBallistics& B = BallisticsCache();
		const TSharedPtr<const FCEGameData> Data = BallisticsData(A);
		if (!Data || B.For.Pin() == Data) return B;
		B = FBallistics();
		B.For = Data;
		if (!Data->HasF4sePlugin(TEXT("Commonwealth Ballistics.dll"))) return B;
		B.bOn = true;
		const TMap<FString, FString> Ini = Data->ReadF4sePluginIni(TEXT("Commonwealth Ballistics.ini"));
		if (const FString* V = Ini.Find(TEXT("features.playeronlypenetration"))) B.bPlayerOnly = FCString::Atoi(**V) != 0;
		if (const FString* V = Ini.Find(TEXT("features.enablenpcai"))) B.bNpcAi = FCString::Atoi(**V) != 0;
		const FFormDatabase& Db = Data->GetDatabase();
		auto List = [&Db](const FString& EditorId)
		{
			TArray<FFormKey> Out;
			const FFormKey L = Db.FindByEditorId(CEData::MakeTag("FLST"), EditorId);
			FRecordData R;
			FString Error;
			if (L.IsNull() || !Db.Read(L, R, Error)) return Out;
			for (int32 i = 0; i < R.Count(CEData::MakeTag("LNAM")); ++i)
			{
				const TConstArrayView<uint8> Bytes = R.Get(CEData::MakeTag("LNAM"), i);
				uint32 Id = 0;
				if (Bytes.Num() >= 4) FMemory::Memcpy(&Id, Bytes.GetData(), 4);
				if (Id) Out.Add(R.ResolveFormId(Id));
			}
			return Out;
		};
		static const int32 Tiers[] = { 85, 90, 100, 110, 120, 130, 140, 150, 160, 170, 180, 190, 200, 210, 220, 230, 240, 250, 275, 300 };
		for (const int32 Tier : Tiers)
		{
			for (const FFormKey& Ammo : List(FString::Printf(TEXT("Adv_Ammo%03d"), Tier))) B.AmmoTier.Add(Ammo, Tier / 100.f);
		}
		B.Fallback = TSet<FFormKey>(List(TEXT("Adv_Penetration_ProjectileFallback")));
		B.Robots = List(TEXT("Adv_KW_Robots"));
		B.Mirelurks = List(TEXT("Adv_KW_Mirelurk"));
		B.Insects = List(TEXT("Adv_KW_Insect"));
		B.Glowing = List(TEXT("Adv_KW_Glow"));
		UE_LOG(LogCommonwealth, Log, TEXT("Commonwealth Ballistics: %d ammo in tiers, %d fallback projectiles%s%s"), B.AmmoTier.Num(), B.Fallback.Num(),
			B.bPlayerOnly ? TEXT(", the player's shots only") : TEXT(""), B.bNpcAi ? TEXT(", NPCs wary of thin cover") : TEXT(""));
		return B;
	}

	/** How hard a thing is to shoot through: centimetres of wood each centimetre of it is worth; < 0 stops any round.
	 *  From its model's path (collision here is plain shapes): glass and cloth to concrete and rock. */
	float WorldResistance(const AActor& Shooter, const FHitResult& Hit, FString* OutWhat)
	{
		const ACECellActor* Cell = Cast<ACECellActor>(Hit.GetActor());
		if (!Cell) return 2.5f; // something loose or built: a car, a crate, a workshop wall
		if (Hit.GetComponent() && Hit.GetComponent() == Cell->GetLandscape()) { if (OutWhat) *OutWhat = TEXT("ground"); return -1.f; }
		const FFormKey Reference = Cell->ReferenceAt(Hit);
		FTransform Unused;
		FFormKey Base;
		const TSharedPtr<const FCEGameData> Data = BallisticsData(Shooter);
		FRecordData R;
		FString Error;
		if (Reference.IsNull() || !Data || !Cell->FindReference(Reference, Unused, &Base) || !Data->GetDatabase().Read(Base, R, Error)) return 3.f;
		const FString Model = R.GetString(CEData::MakeTag("MODL")).ToLower();
		if (OutWhat) *OutWhat = Model;
		struct FKind { float Resistance; const TCHAR* Words[24]; };
		static const FKind Kinds[] =
		{
			{ 0.15f, { TEXT("glass"), TEXT("window") } },
			{ 0.2f, { TEXT("floormat"), TEXT("fabric"), TEXT("cloth"), TEXT("curtain"), TEXT("tarp"), TEXT("tent"), TEXT("mattress"), TEXT("carpet"), TEXT("rug"), TEXT("paper"), TEXT("cardboard"),
				TEXT("foliage"), TEXT("plant"), TEXT("shrub"), TEXT("bush"), TEXT("grass"), TEXT("leaf"), TEXT("hay") } },
			{ -1.f, { TEXT("concrete"), TEXT("brick"), TEXT("stone"), TEXT("rocks\\"), TEXT("cliff"), TEXT("cinder"), TEXT("foundation"), TEXT("bunker"), TEXT("vault"),
				TEXT("highway"), TEXT("bridge"), TEXT("sidewalk"), TEXT("mountain"), TEXT("boulder"), TEXT("landscape"), TEXT("terrain") } },
			{ 1.f, { TEXT("wood"), TEXT("plank"), TEXT("fence"), TEXT("crate"), TEXT("pallet"), TEXT("door"), TEXT("shack"), TEXT("shanty"), TEXT("drywall"), TEXT("plaster"),
				TEXT("furniture"), TEXT("table"), TEXT("chair"), TEXT("shelf"), TEXT("cabinet"), TEXT("desk"), TEXT("bed"), TEXT("couch"), TEXT("tree") } },
			{ 2.5f, { TEXT("sheetmetal"), TEXT("corrugated"), TEXT("tinroof"), TEXT("vehicle"), TEXT("car0"), TEXT("truck"), TEXT("bus0"), TEXT("locker"), TEXT("mailbox"),
				TEXT("trash"), TEXT("dumpster"), TEXT("barrel"), TEXT("metal"), TEXT("container"), TEXT("vending"), TEXT("fridge"), TEXT("stove"), TEXT("scaffold") } },
		};
		for (const FKind& K : Kinds)
		{
			for (const TCHAR* Word : K.Words) if (Word && Model.Contains(Word)) return K.Resistance;
		}
		return 3.f; // unknown: something solid
	}

	/** How far through the thing a shot struck it goes before it's out the other side (cm); < 0: not within Most. */
	double ThicknessAt(const FHitResult& Hit, const FVector& Dir, double Most)
	{
		UPrimitiveComponent* Component = Hit.GetComponent();
		if (!Component || Most <= 0.0) return -1.0;
		// From beyond it back to where it was struck: where that comes in is where the round comes out.
		const FVector In = FVector(Hit.ImpactPoint);
		FHitResult Out;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPenetrationExit), false);
		if (!Component->LineTraceComponent(Out, In + Dir * Most, In + Dir * 0.1, Params) || Out.bStartPenetrating) return -1.0;
		return FVector::Dist(In, FVector(Out.ImpactPoint));
	}

	bool HasAnyKeyword(const UCEScriptSubsystem* Scripts, const FFormKey& Reference, const TArray<FFormKey>& Keywords)
	{
		for (const FFormKey& K : Keywords) if (Scripts->HasKeyword(Reference, K)) return true;
		return false;
	}
}

float ACECharacter::PenetrationPower(const FItemRecordInfo& Weapon) const
{
	const FBallistics& B = BallisticsOf(*this);
	if (!B.bOn || (B.bPlayerOnly && IsNpc())) return 0.f;
	float Tier = 0.f;
	if (const float* Found = B.AmmoTier.Find(Weapon.Ammo)) Tier = *Found;
	else if (B.Fallback.Contains(Weapon.Projectile)) Tier = 1.f;
	return Tier * FMath::Max(0.f, CVarPenetration.GetValueOnGameThread());
}

float ACECharacter::BodyResistance() const
{
	// Flesh; a robot's plating, a mirelurk's shell are worth far more, an insect's body less.
	const FBallistics& B = BallisticsOf(*this);
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return 0.4f;
	const FFormKey Me = GetScriptReference();
	if (HasAnyKeyword(Scripts, Me, B.Robots)) return 2.f;
	if (HasAnyKeyword(Scripts, Me, B.Mirelurks)) return 1.5f;
	if (HasAnyKeyword(Scripts, Me, B.Insects)) return 0.2f;
	if (HasAnyKeyword(Scripts, Me, B.Glowing)) return 0.5f;
	return 0.4f;
}

bool ACECharacter::RoundGoesThrough(const FHitResult& Wall, const FVector& Dir, float Power) const
{
	if (Power <= 0.f || !Wall.bBlockingHit) return false;
	const float Resistance = WorldResistance(*this, Wall, nullptr);
	if (Resistance < 0.f) return false;
	const double Thickness = ThicknessAt(Wall, Dir, FMath::Min(150.0, double(Power / FMath::Max(Resistance, 0.01f))));
	return Thickness >= 0.0 && Thickness * Resistance < Power;
}

FVector ACECharacter::ShotThrough(const FVector& From, const FVector& Dir, double Range, const FHitResult& First, float Power, TArray<FCEShotThrough>& Out) const
{
	if (!First.bBlockingHit) return From + Dir * Range;
	if (Power <= 0.f) return FVector(First.ImpactPoint);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPenetration), false, this);
	FCollisionObjectQueryParams Objects;
	Objects.AddObjectTypesToQuery(ECC_WorldStatic);
	Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
	Objects.AddObjectTypesToQuery(ECC_Pawn);
	const bool bLog = CVarBallisticsLog.GetValueOnGameThread();
	float Left = Power;
	bool bThroughWorld = false;
	FHitResult At = First;
	for (int32 Step = 0; Step < 6; ++Step)
	{
		FVector Exit = FVector(At.ImpactPoint);
		float Cost = 0.f;
		FString What;
		if (ACECharacter* Body = Cast<ACECharacter>(At.GetActor()))
		{
			// Damage falls off with what it's been through already.
			if (Step > 0 && Body != this && !Body->bDead) Out.Add({ Body, FMath::Max(0.15f, Left / Power), FVector(At.ImpactPoint), bThroughWorld });
			Cost = float(Body->GetCapsuleComponent()->GetScaledCapsuleRadius() * 1.2) * Body->BodyResistance();
			Params.AddIgnoredActor(Body);
			What = Body->GetScriptReference().ToString();
		}
		else
		{
			const float Resistance = WorldResistance(*this, At, &What);
			if (Resistance < 0.f) { if (bLog) UE_LOG(LogCommonwealth, Log, TEXT("Ballistics: stopped by %s"), *What); return Exit; }
			const double Thickness = ThicknessAt(At, Dir, FMath::Min(150.0, double(Left / FMath::Max(Resistance, 0.01f))));
			if (Thickness < 0.0) { if (bLog) UE_LOG(LogCommonwealth, Log, TEXT("Ballistics: stuck in %s (%.0f left)"), *What, Left); return Exit; }
			Cost = float(Thickness) * Resistance;
			Exit += Dir * Thickness;
			bThroughWorld = true;
		}
		Left -= Cost;
		if (bLog) UE_LOG(LogCommonwealth, Log, TEXT("Ballistics: through %s (cost %.1f, %.1f of %.1f left)"), *What, Cost, FMath::Max(0.f, Left), Power);
		if (Left <= 0.f) return FVector(At.ImpactPoint);
		const FVector Start = Exit + Dir * 1.0;
		const double Rest = Range - FVector::Dist(From, Start);
		if (Rest <= 0.0) return Start;
		FHitResult Next;
		if (!GetWorld()->LineTraceSingleByObjectType(Next, Start, Start + Dir * Rest, Objects, Params)) return Start + Dir * Rest;
		At = Next;
	}
	return FVector(At.ImpactPoint);
}

void ACECharacter::ApplyShotThrough(const TArray<FCEShotThrough>& Through, const FVector& From, const FVector& Dir, const FItemRecordInfo& Weapon, const FFormKey& WeaponKey)
{
	for (const FCEShotThrough& T : Through)
	{
		ACECharacter* Body = T.Who.Get();
		if (!Body || Body == this || Body->bDead) continue;
		FCEHit Shot;
		Shot.Damage = CEWorld::WeaponDamageByType(Weapon);
		if (Shot.Damage.IsEmpty()) Shot.Damage.Emplace(FFormKey(), FMath::Max(1.f, float(Weapon.TotalDamage())));
		Shot.Weapon = WeaponKey;
		Shot.Scale = T.Scale;
		Shot.bHasLine = true;
		Shot.LineFrom = From;
		Shot.LineTo = T.At + Dir * 60.0;
		Body->TakeHit(Shot, this);
		if (T.bThroughCover) Body->ShotThroughCover();
	}
}

void ACECharacter::ShotThroughCover()
{
	// Hit through what it hid behind: that cover's no good; it looks for other (enableNpcAi).
	if (!IsNpc() || bDead || !BallisticsOf(*this).bNpcAi) return;
	if (Tactics.State != FCombatTactics::EState::InCover && Tactics.State != FCombatTactics::EState::ToCover) return;
	const double Now = GetWorld()->GetTimeSeconds();
	Tactics.UnsafeCover = Tactics.Cover;
	Tactics.NextCoverSearch = Now;
	SetTacticsState(FCombatTactics::EState::Engage, Now);
	UE_LOG(LogCommonwealth, Log, TEXT("Ballistics: %s shot through its cover, moving"), *GetScriptReference().ToString());
}

bool ACECharacter::CoverStopsRounds(const ACECharacter& Target, const FHitResult& Wall, const FVector& Dir) const
{
	// NPCs (enableNpcAi) don't trust cover the foe's rounds would go through.
	const FBallistics& B = BallisticsOf(*this);
	if (!B.bOn || !B.bNpcAi) return true;
	const TSharedPtr<const FCEGameData> Data = BallisticsData(*this);
	FItemRecordInfo Gun;
	if (!Data || Target.GetEquippedWeapon().IsNull() || !CEWorld::ReadItem(*Data, Target.GetEquippedWeapon(), Gun)) return true;
	return !RoundGoesThrough(Wall, Dir, Target.PenetrationPower(Gun));
}
