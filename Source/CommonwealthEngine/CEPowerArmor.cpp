// SPDX-License-Identifier: MIT
// Power armour for players: activating a frame steps into it (its pieces and frame armour worn, the body built on the
// frame's race: CEWorld::BodyRaceOf), holding Activate steps out (the frame left standing with its pieces). The script
// side (UCEScriptSubsystem::SwitchPowerArmor) is the one NPCs' SwitchToPowerArmor uses, so it's saved the same way.

#include "CommonwealthEngine.h"
#include "CECharacter.h"
#include "CEPlayerController.h"
#include "CEInterface.h"
#include "EngineUtils.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "CEData/CombatRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"

namespace
{
	TAutoConsoleVariable<float> CVarExitHold(TEXT("ce.PowerArmor.ExitHold"), 0.6f, TEXT("Seconds Activate is held to step out of power armour."));

	TAutoConsoleVariable<bool> CVarPowerArmorLog(TEXT("ce.PowerArmor.Log"), false, TEXT("Log power armour pieces wearing down and Bastion's shielding."));

	FFormKey Fo4(uint32 Id) { return FFormKey(FName(TEXT("Fallout4.esm")), Id); }
	FFormKey Bastion(uint32 Id) { return FFormKey(FName(TEXT("Bastion.esp")), Id); }

	/** Bastion (Bastion.dll with Bastion.esp, Bastion.ini's iEnable): its penetration lists, read once per data set. */
	struct FBastionSetup
	{
		TWeakPtr<const FCEGameData> For;
		bool bOn = false;
		TSet<FFormKey> Low, Medium, High;
	};

	const FBastionSetup& BastionOf(const TSharedPtr<const FCEGameData>& Data)
	{
		static FBastionSetup Setup;
		if (Setup.For.Pin() == Data) return Setup;
		Setup = FBastionSetup();
		Setup.For = Data;
		if (!Data || !Data->HasF4sePlugin(TEXT("Bastion.dll"))) return Setup;
		FRecordData R;
		FString Error;
		if (!Data->GetDatabase().Read(Bastion(0x8), R, Error)) return Setup; // Bastion.esp isn't loaded
		const TMap<FString, FString> Ini = Data->ReadF4sePluginIni(TEXT("Bastion.ini"));
		const FString* Enable = Ini.Find(TEXT("settings.ienable"));
		Setup.bOn = !Enable || FCString::Atoi(**Enable) != 0;
		auto List = [&](uint32 Id, TSet<FFormKey>& Out)
		{
			FRecordData L;
			if (!Data->GetDatabase().Read(Bastion(Id), L, Error)) return;
			for (int32 i = 0; i < L.Count(CEData::MakeTag("LNAM")); ++i)
			{
				uint32 Form = 0;
				if (L.Read(CEData::MakeTag("LNAM"), 0, Form, i) && Form) Out.Add(L.ResolveFormId(Form));
			}
		};
		List(0x1, Setup.Low);
		List(0x2, Setup.Medium);
		List(0x3, Setup.High);
		UE_LOG(LogCommonwealth, Log, TEXT("Bastion: %s; penetration lists %d / %d / %d"), Setup.bOn ? TEXT("on") : TEXT("off by its ini"), Setup.Low.Num(), Setup.Medium.Num(), Setup.High.Num());
		return Setup;
	}

	TSharedPtr<const FCEGameData> ArmorData(const AActor& Actor)
	{
		UCEWorldSubsystem* World = Actor.GetGameInstance() ? Actor.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}
}

bool ACEPlayerController::EnterPowerArmor(const FFormKey& Reference, const FFormKey& Base)
{
	const TSharedPtr<const FCEGameData> Data = ArmorData(*this);
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!HasAuthority() || !Me || !Data || Reference.IsNull() || !CEWorld::IsPowerArmorFurniture(*Data, Base)) return false;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || Me->IsDead()) return true;
	if (Me->IsInPowerArmor()) return true; // already in one
	// The game keeps the weapon away while climbing in; here it's put away so the new graph starts holstered.
	if (Me->IsWeaponDrawn()) Me->SetWeaponDrawn(false);
	Scripts->SwitchPowerArmor(Me->GetScriptReference(), Reference);
	UE_LOG(LogCommonwealth, Log, TEXT("Power armor: %s entered %s (%s)"), *GetName(), *Reference.ToString(), *Base.ToString());
	return true;
}

void ACEPlayerController::ServerExitPowerArmor_Implementation()
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Me || !Scripts) return;
	const FFormKey Frame = Scripts->PowerArmorOf(Me->GetScriptReference());
	if (Frame.IsNull()) return;
	// The frame stands where they stood; they step back out of it.
	FPlacement At;
	At.Position = CEWorld::ToGamePosition(Me->GetActorLocation() - FVector(0, 0, Me->GetSimpleCollisionHalfHeight()));
	At.Rotation = FVector3f(0.f, 0.f, FMath::DegreesToRadians(-(Me->GetActorRotation().Yaw + 90.0)));
	Scripts->SwitchPowerArmor(Me->GetScriptReference(), FFormKey());
	Scripts->SetReferencePlacement(Frame, At);
	const FVector Back = Me->GetActorLocation() - Me->GetActorForwardVector() * 90.0;
	Me->TeleportTo(Back, Me->GetActorRotation(), false, true);
	UE_LOG(LogCommonwealth, Log, TEXT("Power armor: %s left %s"), *GetName(), *Frame.ToString());
}

void ACEPlayerController::powerarmor(int32 bIn, float Range)
{
	if (!bIn) { ServerExitPowerArmor(); return; }
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const TSharedPtr<const FCEGameData> Data = ArmorData(*this);
	if (!Me || !Data) return;
	FFormKey Best, BestBase;
	double BestDistance = Range;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const ACECellActor::FUsable& U : It->FindUsables(Me->GetActorLocation(), Range))
		{
			if (U.BaseType != CEData::MakeTag("FURN") || !CEWorld::IsPowerArmorFurniture(*Data, U.Base)) continue;
			const double D = FVector::Dist(U.Transform.GetLocation(), Me->GetActorLocation());
			if (D < BestDistance) { BestDistance = D; Best = U.Reference; BestBase = U.Base; }
		}
	}
	if (Best.IsNull())
	{
		// None placed near: a T-45 frame made here (as placeatme; scripts' reference, its contents rolled from the base).
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		BestBase = Data->GetDatabase().FindByEditorId(CEData::MakeTag("FURN"), TEXT("PowerArmorFurnitureT45"));
		if (Scripts && !BestBase.IsNull()) Best = Scripts->PlaceNewReference(BestBase, UCEScriptSubsystem::PlayerReference());
	}
	UE_LOG(LogCommonwealth, Log, TEXT("powerarmor: %s (%s) at %.0f cm"), *Best.ToString(), *BestBase.ToString(), BestDistance);
	if (!Best.IsNull()) EnterPowerArmor(Best, BestBase);
}

TArray<ACECharacter::FPowerArmorPiece> ACECharacter::WornPowerArmorPieces() const
{
	TArray<FPowerArmorPiece> Out;
	const TSharedPtr<const FCEGameData> Data = ArmorData(*this);
	if (!Data) return Out;
	for (const FCEFormRef& Worn : Appearance.Worn)
	{
		const FFormKey Item = Worn.ToKey();
		if (!CEWorld::IsPowerArmorItem(*Data, Item) || CEWorld::IsPowerArmorFrame(*Data, Item)) continue;
		FRecordData R;
		FString Error;
		if (!Data->GetDatabase().Read(Item, R, Error)) continue;
		FPowerArmorPiece& P = Out.AddDefaulted_GetRef();
		P.Item = Item;
		R.Read(CEData::MakeTag("BOD2"), 0, P.Slots);
		uint32 Whole = 0;
		R.Read(CEData::MakeTag("DATA"), 8, Whole); // value, weight, health
		P.MaxHealth = float(Whole);
	}
	return Out;
}

FFormKey ACECharacter::PowerArmorHolder() const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const FFormKey Frame = Scripts ? Scripts->PowerArmorOf(GetScriptReference()) : FFormKey();
	return Frame.IsNull() ? GetScriptReference() : Frame;
}

float ACECharacter::PowerArmorPieceHealth(const FPowerArmorPiece& Piece) const
{
	const UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	return Scripts ? Scripts->GetPowerArmorPieceHealth(PowerArmorHolder(), Piece.Item, Piece.MaxHealth) : Piece.MaxHealth;
}

bool ACECharacter::IsPowerArmorPieceBroken(const FFormKey& Item) const
{
	for (const FPowerArmorPiece& P : WornPowerArmorPieces())
	{
		if (P.Item == Item) return P.MaxHealth > 0.f && PowerArmorPieceHealth(P) <= 0.f;
	}
	return false;
}

namespace
{
	/** The piece a body part is under: the helmet the head, an arm's or leg's its own, the torso the rest. */
	uint32 SlotsFor(const FBodyPartInfo& Part)
	{
		if (Part.IsHead()) return 0x1 | 0x2 | 0x4;
		switch (Part.PartType)
		{
		case 6: case 7: return 0x1000;           // left arm
		case 8: case 9: return 0x2000;           // right arm
		case 10: case 11: case 12: return 0x4000; // left leg
		case 13: case 14: case 15: return 0x8000; // right leg
		default: return 0x800;                    // torso
		}
	}
}

float ACECharacter::PowerArmorTakeHit(float HealthDamage, const FBodyPartInfo* Part, const FItemRecordInfo* Weapon)
{
	if (HealthDamage <= 0.f || !HasAuthority()) return HealthDamage;
	const TArray<FPowerArmorPiece> Pieces = WornPowerArmorPieces();
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = ArmorData(*this);
	if (Pieces.IsEmpty() || !Scripts || !Data) return HealthDamage;
	const FFormKey Me = GetScriptReference();
	// Armour that never wears down (a quest's: PowerArmorPreventArmorDamageKeyword on the wearer or a piece).
	const FFormKey Unbreakable = Fo4(0x1EDF43);
	bool bUnbreakable = Scripts->HasKeyword(Me, Unbreakable);
	for (const FPowerArmorPiece& P : Pieces)
	{
		FItemRecordInfo Info;
		bUnbreakable |= CEWorld::ReadItem(*Data, P.Item, Info) && Info.Keywords.Contains(Unbreakable);
	}
	// The pieces struck: the one over the part hit, else (a blast, a blow) all of them, sharing it.
	TArray<const FPowerArmorPiece*> Struck;
	if (Part) for (const FPowerArmorPiece& P : Pieces) if (P.Slots & SlotsFor(*Part)) Struck.Add(&P);
	if (Struck.IsEmpty()) for (const FPowerArmorPiece& P : Pieces) Struck.Add(&P);
	const FFormKey Holder = PowerArmorHolder();
	const float ToPieces = HealthDamage * (IsNpc() ? Scripts->GetGameSettingFloat(TEXT("fPowerArmorNPCArmorDamageMultiplier"), 1.f) : 1.f) / Struck.Num();
	bool bBrokeOne = false;
	if (!bUnbreakable)
	{
		for (const FPowerArmorPiece* P : Struck)
		{
			const float Was = PowerArmorPieceHealth(*P);
			if (Was <= 0.f) continue;
			const float Now = FMath::Max(0.f, Was - ToPieces);
			Scripts->SetPowerArmorPieceHealth(Holder, P->Item, Now);
			if (Now <= 0.f)
			{
				bBrokeOne = true;
				const FString Name = CEInterface::WithoutTags(Data->GetDisplayName(P->Item));
				UE_LOG(LogCommonwealth, Log, TEXT("Power armor: %s's %s broke"), *Me.ToString(), *Name);
				if (ACEPlayerController* PC = Cast<ACEPlayerController>(GetController())) PC->ClientNotification(FString::Printf(TEXT("%s broken"), *Name));
			}
			else if (CVarPowerArmorLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Power armor: %s's %s %.1f -> %.1f / %.0f"), *Me.ToString(), *P->Item.ToString(), Was, Now, P->MaxHealth);
		}
	}
	if (bBrokeOne) ++PowerArmorConditionRevision;
	// Bastion's Damage Shielding: none of it reaches them while no piece is broken (or the armour can't break), but
	// what penetrates (its lists: the weapon's keywords or its ammo; the highest tier's share).
	const FBastionSetup& B = BastionOf(Data);
	if (!B.bOn || !IsInPowerArmor() || IsPlayerCompanion() || Scripts->GlobalValue(Bastion(0x8)) == 0.f) return HealthDamage;
	if (Scripts->HasKeyword(Me, Bastion(0x9))) return HealthDamage; // BPAR_Ignore
	for (const FPowerArmorPiece& P : Pieces) if (!bUnbreakable && P.MaxHealth > 0.f && PowerArmorPieceHealth(P) <= 0.f) return HealthDamage;
	float Share = 0.f;
	if (Weapon && Scripts->GlobalValue(Bastion(0x4)) != 0.f)
	{
		auto In = [Weapon](const TSet<FFormKey>& L) { if (L.Contains(Weapon->Ammo)) return true; for (const FFormKey& K : Weapon->Keywords) if (L.Contains(K)) return true; return false; };
		if (In(B.High)) Share = Scripts->GlobalValue(Bastion(0x5));
		else if (In(B.Medium)) Share = Scripts->GlobalValue(Bastion(0x6));
		else if (In(B.Low)) Share = Scripts->GlobalValue(Bastion(0x7));
	}
	if (CVarPowerArmorLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Bastion: %s shielded, %.1f of %.1f penetrates"), *Me.ToString(), HealthDamage * Share, HealthDamage);
	return HealthDamage * FMath::Clamp(Share, 0.f, 1.f);
}

bool ACECharacter::PowerArmorBlocksDamageType(const FFormKey& Type, const FString& SettingName) const
{
	if (!HasAuthority()) return false;
	const TSharedPtr<const FCEGameData> Data = ArmorData(*this);
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Data || !Scripts || !BastionOf(Data).bOn || !IsInPowerArmor() || IsPlayerCompanion()) return false;
	if (Scripts->GlobalValue(Bastion(0x800)) == 0.f || Scripts->HasKeyword(GetScriptReference(), Bastion(0x9))) return false;
	bool bKind = SettingName == TEXT("Fire") || SettingName == TEXT("Poison") || SettingName == TEXT("Rads");
	if (!bKind && !Type.IsNull())
	{
		FRecordData R;
		FString Error;
		bKind = Data->GetDatabase().Read(Type, R, Error) && R.GetString(CEData::MakeTag("EDID")).Contains(TEXT("Acid"));
	}
	if (!bKind) return false;
	const TArray<FPowerArmorPiece> Pieces = WornPowerArmorPieces();
	if (Pieces.IsEmpty()) return false;
	for (const FPowerArmorPiece& P : Pieces) if (P.MaxHealth > 0.f && PowerArmorPieceHealth(P) <= P.MaxHealth * 0.25f) return false;
	return true;
}
