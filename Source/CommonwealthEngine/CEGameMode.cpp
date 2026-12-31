// SPDX-License-Identifier: MIT
#include "CEGameMode.h"
#include "CEMapMarkers.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "CECustomMenus.h"
#include "CESettings.h"
#include "CELeveling.h"
#include "CEFire.h"
#include "CEHazards.h"
#include "GameFramework/PlayerState.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEPlayerController.h"
#include "CEGameState.h"
#include "CENetConfig.h"
#include "CEInterface.h"
#include "CommonwealthEngine.h"

#include "CESim/SimClient.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CENavigation.h"
#include "CESaveGame.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEQuests.h"

// (At file scope, so a setting from the command line or the config holds from the start.)
static TAutoConsoleVariable<int32> CVarAutosave(TEXT("ce.Save.Autosave"), 1, TEXT("Autosave after going through a load door or when a script asks (the slot \"Autosave\")."));
static TAutoConsoleVariable<int32> CVarPrologue(TEXT("ce.Prologue"), 1,
	TEXT("New games play the prologue (prewar Sanctuary to the cryo pod); 0 starts at ce.NewGameCell."));

#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEAnimInstance.h"
#include "EngineUtils.h"
#include "Components/CapsuleComponent.h"
#include "Engine/Light.h"
#include "Engine/SkyLight.h"
#include "Engine/ExponentialHeightFog.h"
#include "GameFramework/Pawn.h"
#include "CECharacter.h"
#include "CECrime.h"
#include "CEDestruction.h"
#include "CEData/CombatRecords.h"
#include "CEData/ItemRecords.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEData/Conditions.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "UnrealClient.h"
#include "ShaderCompiler.h"
#include "CESim/SimServer.h"
#include "GameFramework/GameSession.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/App.h"
#include "DynamicRHI.h"
#include "SceneView.h"
#include "SceneViewExtension.h"

namespace
{
	/** An item's keywords as Body has it: its mods (and, the equipped weapon, scripts' edits) applied. */
	void ItemKeywordsOn(const ACECharacter& Body, const FCEGameData& Data, const FFormKey& Item, TArray<FFormKey>& Out)
	{
		FItemRecordInfo Info;
		if (Item.IsNull() || !CEWorld::ReadItem(Data, Item, Info)) return;
		if (Info.Kind == EItemKind::Weapon)
		{
			if (Item == Body.GetEquippedWeapon()) Body.ApplyEquippedWeaponMods(Data, Info);
			else CEWorld::ApplyWeaponMods(Data, Info, Body.ItemModsOf(Item));
		}
		else if (Info.Kind == EItemKind::Apparel) CEWorld::ApplyArmorMods(Data, Info, Body.ItemModsOf(Item));
		for (const FFormKey& K : Info.Keywords) Out.AddUnique(K);
	}
}

/** Screenshot diagnostics: the exposure eye adaptation settled at, and the average luminance it measured. */
class FCEExposureProbe : public FSceneViewExtensionBase
{
public:
	explicit FCEExposureProbe(const FAutoRegister& Register) : FSceneViewExtensionBase(Register) {}
	virtual void SetupView(FSceneViewFamily&, FSceneView& View) override
	{
		if (View.State)
		{
			Exposure = View.State->GetLastEyeAdaptationExposure();
			Luminance = View.State->GetLastAverageSceneLuminance();
		}
	}
	float Exposure = 0.f;
	float Luminance = 0.f;
};

ACEGameMode::ACEGameMode()
{
	PlayerControllerClass = ACEPlayerController::StaticClass();
	GameStateClass = ACEGameState::StaticClass();
	DefaultPawnClass = ACECharacter::StaticClass();
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bTickEvenWhenPaused = true;
}

ACEGameMode::~ACEGameMode() = default;

void ACEGameMode::EndPlay(const EEndPlayReason::Type Reason)
{
	if (UWorld* World = GetWorld(); World && CharacterSpawnedHandle.IsValid()) World->RemoveOnActorSpawnedHandler(CharacterSpawnedHandle);
	CharacterSpawnedHandle.Reset();
	CharactersByReference.Reset();
	Super::EndPlay(Reason);
}

void ACEGameMode::IndexCharacter(ACECharacter& Character)
{
	if (Character.GetWorld() != GetWorld()) return;
	CharactersByReference.FindOrAdd(Character.GetActorReference()).AddUnique(TWeakObjectPtr<ACECharacter>(&Character));
	Character.OnEndPlay.AddUniqueDynamic(this, &ACEGameMode::HandleIndexedCharacterEndPlay);
}

void ACEGameMode::HandleActorSpawned(AActor* Actor)
{
	if (ACECharacter* Character = Cast<ACECharacter>(Actor)) IndexCharacter(*Character);
}

void ACEGameMode::ReindexCharacter(ACECharacter& Character, const FFormKey& OldReference)
{
	if (OldReference != Character.GetActorReference())
	{
		if (auto* Old = CharactersByReference.Find(OldReference))
		{
			Old->RemoveAll([&Character](const TWeakObjectPtr<ACECharacter>& W) { return !W.IsValid() || W == &Character; });
			if (Old->IsEmpty()) CharactersByReference.Remove(OldReference);
		}
	}
	IndexCharacter(Character);
}

void ACEGameMode::HandleIndexedCharacterEndPlay(AActor* Actor, EEndPlayReason::Type Reason)
{
	const ACECharacter* Character = Cast<ACECharacter>(Actor);
	if (!Character) return;
	const FFormKey Reference = Character->GetActorReference();
	if (auto* List = CharactersByReference.Find(Reference))
	{
		List->RemoveAll([Character](const TWeakObjectPtr<ACECharacter>& W) { return !W.IsValid() || W == Character; });
		if (List->IsEmpty()) CharactersByReference.Remove(Reference);
	}
}

ACECharacter* ACEGameMode::FindCharacterByReference(const FFormKey& Reference) const
{
	const auto* List = CharactersByReference.Find(Reference);
	if (!List) return nullptr;
	// As the walk did (TActorIterator: alive, in this world): stale entries are misses. The reference is checked
	// again so an entry can never answer for a reference it no longer has.
	const UWorld* World = GetWorld();
	for (const TWeakObjectPtr<ACECharacter>& Weak : *List)
	{
		ACECharacter* Character = Weak.Get();
		if (Character && Character->GetLevel() && Character->GetWorld() == World && Character->GetActorReference() == Reference) return Character;
	}
	return nullptr;
}

static TAutoConsoleVariable<bool> CVarTrimWhileStreaming(TEXT("ce.Cache.TrimWhileStreaming"), false,
	TEXT("Debug: let the game loop trim the asset cache while exterior cells are still streaming in (the old behaviour; white surfaces)."));

void ACEGameMode::InitGame(const FString& MapName, const FString& Options, FString& ErrorMessage)
{
	Super::InitGame(MapName, Options, ErrorMessage);

	// The characters by reference (FindCharacterByReference): any already here, then each as it spawns.
	CharactersByReference.Reset();
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It) IndexCharacter(**It);
	CharacterSpawnedHandle = GetWorld()->AddOnActorSpawnedHandler(FOnActorSpawned::FDelegate::CreateUObject(this, &ACEGameMode::HandleActorSpawned));

	// Scripts that change how actors look (LooksMenu's Overlays and BodyGen) reach the characters through these.
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		TWeakObjectPtr<UWorld> WeakWorld = GetWorld();
		auto Find = [WeakWorld, WeakIndex = TWeakObjectPtr<ACEGameMode>(this)](const FFormKey& Reference) -> ACECharacter*
		{
			UWorld* World = WeakWorld.Get();
			if (!World) return nullptr;
			// PlayerRef: the host's character (scripts run on the server); another player's reference: theirs.
			if (UCEScriptSubsystem::IsPlayerReference(Reference))
			{
				const uint32 Id = UCEScriptSubsystem::PlayerIdOf(Reference);
				ACECharacter* Any = nullptr;
				for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
				{
					const ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get());
					ACECharacter* Body = PC ? Cast<ACECharacter>(PC->GetPawn()) : nullptr;
					if (!Body) continue;
					if (PC->ScriptPlayerId == Id || (Id == 0 && PC->IsLocalController())) return Body;
					if (Id == 0 && !Any) Any = Body;
				}
				return Any;
			}
			// Anyone else by its placed reference: one map lookup (scripts ask thousands of times a frame, mostly for
			// references that aren't characters at all).
			const ACEGameMode* Mode = WeakIndex.Get();
			return Mode ? Mode->FindCharacterByReference(Reference) : nullptr;
		};
		// The player the running script acts for (PlayerRef outside scripts).
		auto Acting = [WeakWorld]() { UWorld* W = WeakWorld.Get(); const UCEScriptSubsystem* S = W ? W->GetSubsystem<UCEScriptSubsystem>() : nullptr; return S ? S->ActingPlayer() : UCEScriptSubsystem::PlayerReference(); };
		// What scripts tell the player goes to every player (the quests are shared): their HUDs and journals.
		auto ForEachPlayer = [WeakWorld](TFunctionRef<void(ACEPlayerController&)> Do)
		{
			if (UWorld* World = WeakWorld.Get())
			{
				for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
				{
					if (ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get())) Do(*PC);
				}
			}
		};
		Scripts->ShowNotification = [ForEachPlayer](const FString& Text) { ForEachPlayer([&](ACEPlayerController& PC) { PC.ClientNotification(Text); }); };
		Scripts->ShowVaultBoy = [ForEachPlayer](const FString& Swf, const FFormKey& Sound) { ForEachPlayer([&](ACEPlayerController& PC) { PC.ClientVaultBoy(Swf, FCEFormRef(Sound)); }); };
		// The scripts' player is the host's character: its perks and level are that character's; experience scripts
		// reward goes to every player (the quests are shared).
		// PlayerRef: the player the script acts for; another player's reference: that player.
		auto Player = [Acting](const FFormKey& Who) { return Who == UCEScriptSubsystem::PlayerReference() ? Acting() : Who; };
		Scripts->GetPlayerPerks = [Find, Player](const FFormKey& Who, TSet<FFormKey>& Out)
		{
			const ACECharacter* Body = Find(Player(Who));
			if (!Body) return false;
			Out = Body->GetPerkSet();
			return true;
		};
		Scripts->ChangePlayerPerk = [Find, Player](const FFormKey& Who, const FFormKey& Perk, bool bAdd)
		{
			if (ACECharacter* Body = Find(Player(Who))) Body->ChangePerk(Perk, bAdd);
		};
		Scripts->GetPlayerLevel = [Find, Player](const FFormKey& Who)
		{
			const ACECharacter* Body = Find(Player(Who));
			return Body ? Body->GetProgression().Level : 1;
		};
		Scripts->GetActorLevel = [Find](const FFormKey& Reference)
		{
			const ACECharacter* Body = Find(Reference);
			return Body ? Body->GetActorLevel() : 0;
		};
		Scripts->GetContentsLevel = [WeakMode = TWeakObjectPtr<ACEGameMode>(this)](const FFormKey& Reference, const FFormKey& Cell)
		{
			ACEGameMode* Mode = WeakMode.Get();
			UCEWorldSubsystem* WorldData = Mode && Mode->GetGameInstance() ? Mode->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
			FString Error;
			const TSharedPtr<const FCEGameData> Data = WorldData ? WorldData->GetGameData(Error) : nullptr;
			if (!Data) return 0;
			return Mode->Leveling.ZoneLevel(*Data, FCELeveling::ZoneOf(*Data, Reference, Cell), Mode->GetWorld());
		};
		Scripts->GetPlayerCrimeGold = [Find, Acting](const FFormKey& Faction, int32 Kind)
		{
			const ACECharacter* Body = Find(Acting());
			return Body ? Body->GetCrimeGold(Faction, Kind) : 0;
		};
		Scripts->SetPlayerCrimeGold = [Find, Acting](const FFormKey& Faction, int32 Gold, int32 Kind, bool bAdd)
		{
			if (ACECharacter* Body = Find(Acting())) Body->SetCrimeGold(Faction, Gold, Kind, bAdd);
		};
		Scripts->IsPlayerEnemy = [Find, Acting](const FFormKey& Faction)
		{
			const ACECharacter* Body = Find(Acting());
			return Body && Body->IsCrimeEnemy(Faction);
		};
		Scripts->SetPlayerEnemy = [Find, Acting](const FFormKey& Faction, bool bEnemy)
		{
			if (ACECharacter* Body = Find(Acting())) Body->SetCrimeEnemy(Faction, bEnemy);
		};
		Scripts->RewardPlayerXP = [ForEachPlayer](int32 Amount)
		{
			ForEachPlayer([&](ACEPlayerController& PC) { if (ACECharacter* Body = Cast<ACECharacter>(PC.GetPawn())) Body->AwardXP(float(Amount)); });
		};
		// Locks the players see change (their HUDs say Pick or Open).
		Scripts->OnLockChanged.AddWeakLambda(this, [this](const FFormKey& Reference, bool bLocked)
		{
			if (ACEGameState* State = GetGameState<ACEGameState>()) State->SetLocked(Reference, bLocked);
		});
		// Scripts' Kill and StartCombat reach the characters; IsInCombat asks them.
		Scripts->OnKillActor = [Find](const FFormKey& Actor, const FFormKey& Killer)
		{
			if (ACECharacter* Body = Find(Actor)) Body->Kill(Killer.IsNull() ? nullptr : Find(Killer));
		};
		Scripts->OnStartCombat = [Find](const FFormKey& Actor, const FFormKey& Target)
		{
			if (ACECharacter* Body = Find(Actor)) Body->StartCombatWith(Target.IsNull() ? nullptr : Find(Target));
		};
		Scripts->CombatTargetsOf = [WeakWorld, Find](const FFormKey& Actor)
		{
			TArray<FFormKey> Out;
			const ACECharacter* Body = Find(Actor);
			UWorld* InWorld = WeakWorld.Get();
			if (!Body || Body->IsDead() || !InWorld) return Out;
			if (const ACECharacter* Target = Body->GetCombatTarget(); Target && !Target->IsDead()) Out.Add(Target->GetScriptReference());
			for (TActorIterator<ACECharacter> It(InWorld); It; ++It)
			{
				if (*It != Body && !It->IsDead() && It->GetCombatTarget() == Body) Out.AddUnique(It->GetScriptReference());
			}
			return Out;
		};
		Scripts->CombatStateOf = [Find](const FFormKey& Actor, FFormKey* OutTarget) -> int32
		{
			const ACECharacter* Body = Find(Actor);
			// A player has no target of its own: it's in combat while an NPC fights it.
			ACECharacter* Opponent = nullptr;
			const ACECharacter* Target = !Body ? nullptr : Body->IsNpc() ? Body->GetCombatTarget() : Body->IsPlayerInCombat(&Opponent) ? Opponent : nullptr;
			if (OutTarget) *OutTarget = Target ? Target->GetScriptReference() : FFormKey();
			return Target ? 1 : 0;
		};
		Scripts->IsSneakingOf = [Find](const FFormKey& Actor)
		{
			const ACECharacter* Body = Find(Actor);
			return Body && Body->IsSneaking();
		};
		Scripts->IsDetectedByOf = [Find](const FFormKey& Actor, const FFormKey& Observer)
		{
			const ACECharacter* Body = Find(Actor);
			return !Body || Body->IsDetectedBy(Find(Observer));
		};
		Scripts->SetWeather = [this](const FFormKey& Weather, bool bInstant, bool bOverride)
		{
			ACEGameState* Sky = GetGameState<ACEGameState>();
			if (!Sky) return;
			if (Weather.IsNull()) Sky->ReleaseWeatherOverride();
			else Sky->ScriptWeather(Weather, bInstant, bOverride);
		};
		Scripts->GetWeather = [this]() { const ACEGameState* Sky = GetGameState<ACEGameState>(); return Sky ? Sky->GetCurrentWeather() : FFormKey(); };
		Scripts->RunConsoleCommand = [this](const FString& Command)
		{
			if (APlayerController* PC = GetWorld()->GetFirstPlayerController()) PC->ConsoleCommand(Command);
		};
		Scripts->GetOutgoingWeather = [this]() { const ACEGameState* Sky = GetGameState<ACEGameState>(); return Sky ? Sky->GetOutgoingWeather() : FFormKey(); };
		Scripts->GetWeatherTransition = [this]() { const ACEGameState* Sky = GetGameState<ACEGameState>(); return Sky ? Sky->GetWeatherBlend() : 1.f; };
		Scripts->ShakeCamera = [this](const FFormKey& Source, float Strength, float Seconds)
		{
			for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
			{
				if (ACECharacter* Body = It->IsValid() ? Cast<ACECharacter>((*It)->GetPawn()) : nullptr) Body->ClientShakeCamera(Strength, Seconds);
			}
		};
		Scripts->ActorVector = [Find](const FFormKey& Actor, FName What, FVector3f& Out)
		{
			const ACECharacter* Body = Find(Actor);
			if (!Body) return false;
			// Unreal and the game differ in Y; units: cm against game units.
			auto Game = [](const FVector& V) { return FVector3f(float(V.X), float(-V.Y), float(V.Z)); };
			const FRotator Facing = Body->IsLocallyControlled() || Body->GetController() ? FRotator(0.0, Body->GetControlRotation().Yaw, 0.0) : Body->GetActorRotation();
			if (What == TEXT("Velocity")) Out = Game(Body->GetVelocity()) / float(CEWorld::UnitsToCm);
			// (X: what it carries weighs, Y: how much it can.)
			else if (What == TEXT("CarriedWeight")) Out = FVector3f(Body->GetCarriedWeight(), Body->GetCarryCapacity(), 0.f);
			// (X: how lit it is, 0 dark to 1 daylight; Actor.GetLightLevel: the place's light, their own Pip-Boy light not
			// counted (AAF Turn The Light On places a lamp only where it's dark: it never did while the player's was on).)
			else if (What == TEXT("LightLevel")) Out = FVector3f(const_cast<ACECharacter*>(Body)->GetLightLevel(false), 0.f, 0.f);
			else if (What == TEXT("Forward")) Out = Game(Facing.Vector());
			else if (What == TEXT("Up")) Out = Game(Body->GetActorUpVector());
			else if (What == TEXT("Eye")) Out = CEWorld::ToGamePosition(Body->GetPawnViewLocation());
			else if (What == TEXT("Angle"))
			{
				// The game's: x pitch (down positive), z heading clockwise from north (Unreal's yaw is from +X, east).
				const FRotator R = Body->GetController() ? Body->GetControlRotation() : Body->GetActorRotation();
				Out = FVector3f(float(-R.Pitch), 0.f, float(FRotator::NormalizeAxis(R.Yaw + 90.0)));
			}
			else if (What == TEXT("OnGround")) Out = FVector3f(Body->GetCharacterMovement() && Body->GetCharacterMovement()->IsMovingOnGround() ? 1.f : 0.f, 0.f, 0.f);
			else return false;
			return true;
		};
		Scripts->PushActor = [Find](const FFormKey& Actor, const FVector3f& Start, const FVector3f& End, float Seconds, bool bGravity)
		{
			ACECharacter* Body = Find(Actor);
			auto Cm = [](const FVector3f& V) { return FVector(V.X, -V.Y, V.Z) * CEWorld::UnitsToCm; };
			if (Body) Body->PushVelocity(Cm(Start), Cm(End), Seconds, bGravity);
		};
		Scripts->ActorQuery = [Find](const FFormKey& Actor, FName Query, const FFormKey& Arg)
		{
			const ACECharacter* Body = Find(Actor);
			if (!Body) return false;
			const double Speed = Body->GetVelocity().Size2D();
			if (Query == TEXT("WeaponDrawn")) return Body->IsWeaponDrawn();
			if (Query == TEXT("OverEncumbered")) return Body->IsOverEncumbered() || (Body->IsNpc() && Body->GetCarriedWeight() > Body->GetCarryCapacity());
			if (Query == TEXT("Sprinting")) return Body->IsSprintingNow();
			if (Query == TEXT("Running")) return Speed > 250.0;
			if (Query == TEXT("Talking")) return Body->IsInConversation();
			if (Query == TEXT("BleedingOut")) return Body->IsBleedingOut();
			if (Query == TEXT("NoBleedoutRecovery")) return Body->GetNoBleedoutRecovery();
			if (Query == TEXT("Equipped")) return Body->IsEquipped(Arg);
			if (Query == TEXT("IronSights")) return Body->IsAiming();
			if (Query == TEXT("Jumping")) return Body->GetCharacterMovement() && Body->GetCharacterMovement()->IsFalling();
			if (Query == TEXT("Hostile")) { const ACECharacter* Other = Find(Arg); return Other && Body->IsHostileTo(*Other); }
			if (Query == TEXT("InFaction")) return Body->IsInFaction(Arg);
			if (Query == TEXT("FactionEnemy") || Query == TEXT("FactionAlly"))
			{
				const ACECharacter* Other = Find(Arg);
				return Other && Body->FactionRelationTo(*Other) == (Query == TEXT("FactionEnemy") ? 1 : 2);
			}
			if (Query == TEXT("DirectLOS") || Query == TEXT("DetectionLOS"))
			{
				// Characters only; within 80 m. Detection: in front of it (a 190 degree view), or within 3 m.
				const ACECharacter* Other = Find(Arg);
				if (!Other || Other == Body || Body->IsDead()) return false;
				const FVector To = Other->GetActorLocation() - Body->GetActorLocation();
				if (To.SizeSquared() > FMath::Square(8000.0)) return false;
				if (Query == TEXT("DetectionLOS") && To.SizeSquared() > FMath::Square(300.0) && FVector::DotProduct(To.GetSafeNormal2D(), Body->GetActorForwardVector()) < -0.08) return false;
				return Body->HasLineOfSightTo(*Other);
			}
			return false;
		};
		// Conditions on a character in the world: its own state, as the game's body answers them.
		Scripts->ActorCondition = [Find, WeakWorld](const FFormKey& Actor, const FCondition& C) -> TOptional<float>
		{
			ACECharacter* Body = Find(Actor);
			if (!Body) return {};
			auto B = [](bool b) { return b ? 1.f : 0.f; };
			UWorld* World = WeakWorld.Get();
			// What it wears (each item's record), for the worn-keyword and slot functions (the data looked up only then).
			auto ForWorn = [&](TFunctionRef<void(const FRecordData&)> Visit)
			{
				UCEWorldSubsystem* Worlds = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
				FString Error;
				const TSharedPtr<const FCEGameData> Data = Worlds ? Worlds->GetGameData(Error) : nullptr;
				if (!Data) return;
				for (const FCEFormRef& W : Body->GetAppearance().Worn)
				{
					FRecordData R;
					if (Data->GetDatabase().Read(W.ToKey(), R, Error)) Visit(R);
				}
			};
			auto HasKeyword = [](const FRecordData& R, const FFormKey& K)
			{
				const TConstArrayView<uint8> Kw = R.Get(CEData::MakeTag("KWDA"));
				for (int32 o = 0; o + 4 <= Kw.Num(); o += 4) { uint32 Id = 0; FMemory::Memcpy(&Id, Kw.GetData() + o, 4); if (Id && R.ResolveFormId(Id) == K) return true; }
				return false;
			};
			const double Speed = Body->GetVelocity().Size2D();
			switch (C.Function)
			{
			case 682: case 722:                                                         // WornHasKeyword, WornApparelHasKeywordCount
			{
				// As the items are, their mods' keywords included.
				UCEWorldSubsystem* Worlds = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
				FString Error;
				const TSharedPtr<const FCEGameData> Data = Worlds && Worlds->IsGameDataReady() ? Worlds->GetGameData(Error) : nullptr;
				if (!Data) return 0.f;
				int32 n = 0;
				for (const FCEFormRef& W : Body->GetAppearance().Worn)
				{
					TArray<FFormKey> Keywords;
					ItemKeywordsOn(*Body, *Data, W.ToKey(), Keywords);
					n += Keywords.Contains(C.Param1Form) ? 1 : 0;
				}
				return C.Function == 682 ? B(n > 0) : float(n);
			}
			case 776:                                                                                                               // WornCoversBipedSlot(slot 30..61)
			{
				const int32 Slot = int32(C.Param1) - 30;
				bool b = false;
				if (Slot >= 0 && Slot < 32) ForWorn([&](const FRecordData& R) { uint32 Mask = 0; if (R.Read(CEData::MakeTag("BOD2"), 0, Mask)) b |= (Mask & (1u << Slot)) != 0; });
				return B(b);
			}
			case 182:                                                                                                               // GetEquipped(item or form list)
			{
				if (Body->IsEquipped(C.Param1Form)) return 1.f;
				UCEScriptSubsystem* Scripts = World ? World->GetSubsystem<UCEScriptSubsystem>() : nullptr;
				if (Scripts) for (const FFormKey& I : Scripts->GetListContents(C.Param1Form)) if (Body->IsEquipped(I)) return 1.f;
				return 0.f;
			}
			case 263: return B(Body->IsWeaponDrawn());                                     // IsWeaponOut
			case 141: case 249: return B(Body->IsInConversation());                        // IsTalking, IsInDialogueWithPlayer
			case 25: return B(Speed > 10.0);                                               // IsMoving
			case 568: return B(Body->IsSprintingNow());                                    // IsSprinting
			case 704: return B(Speed > 10.0 && Body->IsNpc());                             // IsPathing
			case 623: case 683: return float(Speed / CEWorld::UnitsToCm);        // GetMovementSpeed, GetPathingCurrentSpeed (game units)
			case 49: return Body->IsInBed() ? 3.f : 0.f;                                   // GetSleeping (3: asleep)
			case 580: return B(Body->IsBleedingOut());                                     // IsBleedingOut
			case 329: return B(Body->IsFleeingNow());                                      // IsFleeing
			case 773: return B(Body->IsAiming());                                          // GetInIronSights
			case 430: return Body->GetHealthMax() > 0.f ? Body->GetHealth() / Body->GetHealthMax() : 0.f; // GetHealthPercentage
			case 640:                                                                      // GetValuePercent(health)
			{
				static const FFormKey Health(FName(TEXT("Fallout4.esm")), 0x2D4);
				if (C.Param1Form != Health) return {};
				return Body->GetHealthMax() > 0.f ? Body->GetHealth() / Body->GetHealthMax() : 0.f;
			}
			case 27:                                                                       // GetLineOfSight(reference)
			{
				const ACECharacter* Other = Find(C.Param1Form);
				return Other ? B(Other != Body && Body->HasLineOfSightTo(*Other)) : TOptional<float>();
			}
			case 769: return B(Body->IsOverEncumbered());                                  // IsOverEncumbered
			case 286: return B(Body->IsSneaking());                                        // IsSneaking
			case 672: return B(Body->IsAttackingNow());                                    // IsAttacking
			case 801: return B(Body->GetCharacterMovement() && (Body->GetCharacterMovement()->IsSwimming()
				|| Cast<UCECharacterMovement>(Body->GetCharacterMovement())->WaterImmersion > 0.f));                   // IsInWater (in it at all)
			case 589:                                                                      // GetMovementDirection: 0 still, 1 forward, 2 right, 3 back, 4 left
			{
				if (Speed <= 10.0) return 0.f;
				const double Yaw = Body->GetController() ? Body->GetControlRotation().Yaw : Body->GetActorRotation().Yaw;
				const FVector Local = FRotator(0.0, Yaw, 0.0).UnrotateVector(Body->GetVelocity());
				if (FMath::Abs(Local.X) >= FMath::Abs(Local.Y)) return Local.X >= 0.0 ? 1.f : 3.f;
				return Local.Y >= 0.0 ? 2.f : 4.f;
			}
			default: return {};
			}
		};
		Scripts->ReferenceOfActor = [](const AActor* Actor)
		{
			const ACECharacter* Body = Cast<ACECharacter>(Actor);
			return Body ? Body->GetScriptReference() : FFormKey();
		};
		auto DataNear = [](const UObject* Context) -> TSharedPtr<const FCEGameData>
		{
			UWorld* World = Context ? Context->GetWorld() : nullptr;
			UCEWorldSubsystem* Worlds = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
			FString Error;
			return Worlds && Worlds->IsGameDataReady() ? Worlds->GetGameData(Error) : nullptr;
		};
		auto ItemKeywords = &ItemKeywordsOn;
		Scripts->ActorWornHasKeyword = [Find, DataNear, ItemKeywords](const FFormKey& Actor, const FFormKey& Keyword)
		{
			const ACECharacter* Body = Find(Actor);
			const TSharedPtr<const FCEGameData> Data = DataNear(Body);
			if (!Data || Keyword.IsNull()) return false;
			TArray<FFormKey> Keywords;
			for (const FCEFormRef& Worn : Body->GetAppearance().Worn) ItemKeywords(*Body, *Data, Worn.ToKey(), Keywords);
			ItemKeywords(*Body, *Data, Body->GetEquippedWeapon(), Keywords);
			return Keywords.Contains(Keyword);
		};
		Scripts->CarriedItemKeywords = [Find, DataNear, ItemKeywords](const FFormKey& Holder, const FFormKey& Item)
		{
			TArray<FFormKey> Keywords;
			const ACECharacter* Body = Find(Holder);
			if (const TSharedPtr<const FCEGameData> Data = DataNear(Body)) ItemKeywords(*Body, *Data, Item, Keywords);
			return Keywords;
		};
		Scripts->CarriedItemMod = [Find, DataNear](const FFormKey& Holder, const FFormKey& Item, const FFormKey& Mod, bool bAttach)
		{
			ACECharacter* Body = Find(Holder);
			const TSharedPtr<const FCEGameData> Data = DataNear(Body);
			if (!Data || !Body->HasAuthority()) return false;
			auto AttachPointOf = [&Data](const FFormKey& M)
			{
				FRecordData R;
				FString Error;
				FObjectModInfo Info;
				return Data->GetDatabase().Read(M, R, Error) && CEData::DecodeObjectMod(R, Info) ? Info.AttachPoint : FFormKey();
			};
			TArray<FFormKey> Mods = Item == Body->GetEquippedWeapon() ? Body->GetAttachedWeaponMods() : Body->CraftedModsOf(Item);
			if (bAttach)
			{
				const FFormKey Point = AttachPointOf(Mod);
				if (!Point.IsNull()) Mods.RemoveAll([&](const FFormKey& M) { return AttachPointOf(M) == Point; });
				Mods.AddUnique(Mod);
			}
			else Mods.Remove(Mod);
			Body->SetCraftedMods(Item, Mods);
			UE_LOG(LogCommonwealth, Log, TEXT("Scripts: %s's %s %s %s (%d mods now)"), *Body->GetName(), *Item.ToString(), bAttach ? TEXT("takes") : TEXT("loses"), *Mod.ToString(), Mods.Num());
			return true;
		};
		Scripts->HeldWeaponInfo = [Find](const FFormKey& Actor, FFormKey& Weapon, FItemRecordInfo& Out)
		{
			const ACECharacter* Body = Find(Actor);
			UWorld* World = Body ? Body->GetWorld() : nullptr;
			UCEWorldSubsystem* Worlds = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
			FString Error;
			const TSharedPtr<const FCEGameData> Data = Worlds && Worlds->IsGameDataReady() ? Worlds->GetGameData(Error) : nullptr;
			Weapon = Body ? Body->GetEquippedWeapon() : FFormKey();
			if (!Data || Weapon.IsNull() || !CEWorld::ReadItem(*Data, Weapon, Out)) return false;
			Body->ApplyEquippedWeaponMods(*Data, Out);
			return true;
		};
		Scripts->WorldGameHour = [WeakWorld]() -> float
		{
			const ACEGameState* State = WeakWorld.IsValid() ? WeakWorld->GetGameState<ACEGameState>() : nullptr;
			return State ? State->GetGameHour() : 12.f;
		};
		Scripts->SetWorldGameHour = [WeakWorld](double Hours)
		{
			if (ACEGameState* State = WeakWorld.IsValid() ? WeakWorld->GetGameState<ACEGameState>() : nullptr) State->SetAbsoluteGameHour(Hours);
		};
		Scripts->PassGameHours = [WeakWorld](float Hours)
		{
			if (ACEGameState* State = WeakWorld.IsValid() ? WeakWorld->GetGameState<ACEGameState>() : nullptr) State->PassHours(Hours);
		};
		Scripts->AddPlayerPerkPoints = [Find, Acting](int32 Points)
		{
			if (ACECharacter* Body = const_cast<ACECharacter*>(Find(Acting()))) Body->AddPerkPoints(Points);
		};
		Scripts->GetPlayerPerkPoints = [Find, Acting]()
		{
			const ACECharacter* Body = Find(Acting());
			return Body ? Body->GetProgression().PerkPoints : 0;
		};
		Scripts->AllMapMarkers = [WeakWorld]()
		{
			TArray<FFormKey> Out;
			UCEWorldSubsystem* Worlds = WeakWorld.IsValid() && WeakWorld->GetGameInstance() ? WeakWorld->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
			FString Error;
			const TSharedPtr<const FCEGameData> Data = Worlds && Worlds->IsGameDataReady() ? Worlds->GetGameData(Error) : nullptr;
			if (!Data) return Out;
			for (const FFormKey& World : Data->GetDatabase().GetFormsOfType(CEData::MakeTag("WRLD")))
			{
				for (const FCEMapMarker& M : CEMapMarkers::ForWorld(*Data, World)) Out.Add(M.Reference);
			}
			return Out;
		};
		Scripts->PerkEligible = [Find](const FFormKey& Actor, const FFormKey& Perk)
		{
			const ACECharacter* Body = Find(Actor);
			return Body && Body->PerkRequirementsMet(Perk);
		};
		Scripts->PathActorTo = [Find](const FFormKey& Actor, const FFormKey& Target, float Pace, TFunction<void(bool)> OnDone)
		{
			ACECharacter* Body = Find(Actor);
			return Body && Body->IsNpc() && Body->PathToReference(Target, Pace, MoveTemp(OnDone));
		};
		Scripts->PlayerFavorites = [Find, Acting]()
		{
			TArray<FFormKey> Out;
			if (const ACECharacter* Body = Find(Acting())) for (int32 i = 0; i < ACECharacter::FavoriteSlots; ++i) if (const FFormKey F = Body->FavoriteAt(i); !F.IsNull()) Out.Add(F);
			return Out;
		};
		// FavoritesManager.SetFavorites: the acting player's slots, in order (None or past the end: empty), as the
		// owning player's own choices would set them (replicated to its machine).
		Scripts->SetPlayerFavorites = [Find, Acting](const TArray<FFormKey>& Items)
		{
			ACECharacter* Body = Find(Acting());
			if (!Body) return;
			for (int32 i = 0; i < ACECharacter::FavoriteSlots; ++i) Body->ServerSetFavorite_Implementation(i, FCEFormRef(Items.IsValidIndex(i) ? Items[i] : FFormKey()));
		};
		Scripts->ActorForm = [Find](const FFormKey& Actor, FName Query)
		{
			const ACECharacter* Body = Find(Actor);
			if (!Body) return FFormKey();
			if (Query == TEXT("EquippedWeapon")) return Body->GetEquippedWeapon();
			if (Query == TEXT("Furniture")) return Body->GetFurnitureInUse();
			if (Query == TEXT("CurrentPackage")) return Body->GetCurrentPackageForm();
			return FFormKey();
		};
		Scripts->SetActorGraphVariable = [Find](const FFormKey& Actor, FName Variable, uint8 Type, float Value)
		{
			ACECharacter* Body = Find(Actor);
			if (!Body) return false;
			Body->SetScriptGraphVariable(Variable, Type, Value);
			return true;
		};
		Scripts->GetActorGraphVariable = [Find](const FFormKey& Actor, FName Variable)
		{
			const ACECharacter* Body = Find(Actor);
			return Body ? Body->GetGraphVariable(Variable) : TOptional<float>();
		};
		Scripts->ActorCommand = [Find](const FFormKey& Actor, FName Command, const FFormKey& Arg)
		{
			ACECharacter* Body = Find(Actor);
			if (!Body) return;
			if (Command == TEXT("DrawWeapon")) Body->SetWeaponDrawn(true);
			else if (Command == TEXT("OpenInventory"))
			{
				// The host's trade with it (scripts' menus are the local player's).
				if (ACEPlayerController* PC = Cast<ACEPlayerController>(Body->GetWorld()->GetFirstPlayerController())) PC->OpenContainer(Body, true);
			}
			else if (Command.ToString().StartsWith(TEXT("Dismember ")))
			{
				// "Dismember <part> <explode 0/1>" (Actor.Dismember).
				TArray<FString> Words;
				Command.ToString().ParseIntoArrayWS(Words);
				if (Words.Num() >= 2) Body->DismemberByName(Words[1], Words.Num() > 2 && Words[2] == TEXT("1"));
			}
			else if (Command == TEXT("EnableAI") || Command == TEXT("DisableAI")) Body->SetScriptAI(Command == TEXT("EnableAI"));
			else if (Command == TEXT("AnimFlavor")) Body->SetAnimFlavor(Arg);
			else if (Command == TEXT("LookAt"))
			{
				// At a character (its eyes), else at where the reference is; nothing: its own choice again.
				FVector Point = FVector::ZeroVector;
				ACECharacter* Who = Arg.IsNull() ? nullptr : Find(Arg);
				UCEScriptSubsystem* Scripts = Body->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
				FPlacement At;
				if (!Who && !Arg.IsNull() && Scripts && Scripts->FindReference(Arg, At)) Point = Scripts->ToUnrealAt(Arg, At.Position);
				Body->SetScriptLookAt(Who, Point);
			}
			else if (Command == TEXT("ResetHealth")) Body->Heal(Body->GetHealthMax());
			else if (Command == TEXT("MoveToPackageLocation")) Body->MoveToPackageLocation();
			else if (Command.ToString().StartsWith(TEXT("Action "))) Body->PlayAction(Command.ToString().Mid(7)); // PlayIdleAction
			else if (Command == TEXT("Sneak")) Body->SetSneaking(true);
			else if (Command.ToString().StartsWith(TEXT("PushAway ")))
			{
				// "PushAway <source> <magnitude>": thrown away from the source, harder the bigger.
				TArray<FString> Words;
				Command.ToString().ParseIntoArrayWS(Words);
				const float Magnitude = Words.Num() > 2 ? FCString::Atof(*Words[2]) : 1.f;
				FVector From = Body->GetActorLocation() - Body->GetActorForwardVector() * 100.0;
				if (const ACECharacter* Source = Find(Arg)) From = Source->GetActorLocation();
				else if (UCEScriptSubsystem* Scripts = Body->GetWorld()->GetSubsystem<UCEScriptSubsystem>())
				{
					FPlacement At;
					if (Scripts->FindReference(Arg, At)) From = Scripts->ToUnrealAt(Arg, At.Position);
				}
				// As the game's: off its feet into its ragdoll (even at no magnitude), thrown harder the bigger; up again after.
				const FVector Away = (Body->GetActorLocation() - From).GetSafeNormal2D();
				Body->KnockDown(Away * FMath::Clamp(Magnitude, 0.f, 20.f) * 90.0 + FVector(0.0, 0.0, 150.0 + FMath::Clamp(Magnitude, 0.f, 20.f) * 20.0));
			}
			else if (Command == TEXT("UnequipAll")) Body->UnequipAll();
			else if (Command == TEXT("SetOutfit")) Body->SetOutfit(Arg);
			else if (Command == TEXT("NoBleedoutRecovery") || Command == TEXT("BleedoutRecovery"))
			{
				// Allowed to recover again while down: it gets up once its time down is over (at once if that has passed);
				// scripts clear it as the bleed-out starts (a companion out of combat), which isn't a call to stand.
				Body->SetNoBleedoutRecovery(Command == TEXT("NoBleedoutRecovery"));
			}
			else if (Command == TEXT("MoveToNearestNavmesh"))
			{
				// Onto the nearest walkable point of the loaded cells' navmeshes (within 30 m), feet first.
				const double HalfHeight = Body->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
				const FVector Feet = Body->GetActorLocation() - FVector(0.0, 0.0, HalfHeight);
				double Best = TNumericLimits<double>::Max();
				FVector BestPoint;
				for (TActorIterator<ACECellActor> It(Body->GetWorld()); It; ++It)
				{
					const FCENavGraph* Nav = It->GetNavigation();
					FVector P;
					if (!Nav || !Nav->NumTriangles() || !Nav->NearestPoint(Feet, 3000.0, P)) continue;
					if (const double D = FVector::DistSquared(P, Feet); D < Best) { Best = D; BestPoint = P; }
				}
				if (Best < TNumericLimits<double>::Max()) Body->TeleportTo(BestPoint + FVector(0.0, 0.0, HalfHeight + 2.0), Body->GetActorRotation());
			}
		};
		// Scripts' AddItem / RemoveItem / GetItemCount on a character that's here act on its real inventory (others
		// keep the scripts' own record until they load).
		Scripts->ChangeCharacterInventory = [Find](const FFormKey& Reference, const FFormKey& Item, int32 Count)
		{
			ACECharacter* Body = Find(Reference);
			if (!Body || !Body->HasAuthority()) return false;
			if (Count > 0) Body->AddItem(Item, Count);
			else Body->RemoveItem(Item, -Count);
			return true;
		};
		// Scripts' EquipItem / UnequipItem (a start mod dressing the player, handing over the Pip-Boy): the real thing.
		Scripts->EquipCharacterItem = [Find](const FFormKey& Reference, const FFormKey& Item, bool bEquip)
		{
			ACECharacter* Body = Find(Reference);
			if (!Body || !Body->HasAuthority()) return false;
			if (!bEquip)
			{
				Body->UnequipItem(Item);
				return true;
			}
			FString Error;
			if (!Body->EquipItem(Item, &Error)) UE_LOG(LogCommonwealth, Log, TEXT("Scripts: %s can't equip %s: %s"), *Reference.ToString(), *Item.ToString(), *Error);
			return true;
		};
		Scripts->CountCharacterItem = [Find](const FFormKey& Reference, const FFormKey& Item) -> int32
		{
			const ACECharacter* Body = Find(Reference);
			if (!Body) return -1;
			int32 N = 0;
			for (const FCEInventoryItem& I : Body->GetInventory()) if (Item.IsNull() || I.Item.ToKey() == Item) N += I.Count;
			return N;
		};
		Scripts->ListCharacterItems = [Find](const FFormKey& Reference, TArray<FFormKey>& Out)
		{
			const ACECharacter* Body = Find(Reference);
			if (!Body) return false;
			for (const FCEInventoryItem& I : Body->GetInventory()) if (I.Count > 0) Out.AddUnique(I.Item.ToKey());
			return true;
		};
		// Message boxes and the menus scripts open go to the host (the first player): one answer is the game's.
		auto Host = [WeakWorld]() -> ACEPlayerController*
		{
			UWorld* World = WeakWorld.Get();
			return World ? Cast<ACEPlayerController>(World->GetFirstPlayerController()) : nullptr;
		};
		Scripts->ShowMessageBox = [this, Host](const FCEMessageBox& Box, TFunction<void(int32)> OnChosen)
		{
			ACEPlayerController* PC = Host();
			if (!PC) return false;
			const int32 Id = NextMessageBoxId++;
			MessageBoxes.Add(Id, MoveTemp(OnChosen));
			PC->ClientMessageBox(Id, Box.Title, Box.Text, Box.Buttons);
			return true;
		};
		Scripts->ShowDialogueChoices = [this, Host](const TArray<FString>& Prompts, const TArray<uint8>& Flags, TFunction<void(int32)> OnChosen)
		{
			ACEPlayerController* PC = Host();
			if (!PC) return false;
			const int32 Id = NextMessageBoxId++;
			MessageBoxes.Add(Id, MoveTemp(OnChosen));
			PC->ClientDialogueChoices(Id, Prompts, Flags);
			return true;
		};
		Scripts->SetScenePackages = [Find](const FFormKey& Actor, const TArray<FFormKey>& Packages)
		{
			if (ACECharacter* Body = Find(Actor)) Body->SetScenePackages(Packages);
		};
		Scripts->IsActorTravelling = [Find](const FFormKey& Actor)
		{
			const ACECharacter* Body = Find(Actor);
			return Body && !Body->IsDead() && Body->IsTravellingForPackage();
		};
		Scripts->EvaluatePackage = [Find](const FFormKey& Actor)
		{
			if (ACECharacter* Body = Find(Actor)) Body->EvaluatePackageNow();
		};
		Scripts->PlayMovie = [Host](const FString& Name)
		{
			ACEPlayerController* PC = Host();
			if (!PC) return false;
			PC->ClientPlayMovie(Name);
			return true;
		};
		Scripts->CloseMenu = [Host](const FString& Menu)
		{
			ACEPlayerController* PC = Host();
			if (!PC) return false;
			PC->ClientCloseMenu(Menu);
			return true;
		};
		Scripts->XPForLevel = [WeakWorld](int32 Level) { return ACECharacter::XPForLevel(Level, WeakWorld.IsValid() ? WeakWorld->GetSubsystem<UCEScriptSubsystem>() : nullptr); };
		Scripts->RequestAutoSave = [this]()
		{
			if (CVarAutosave.GetValueOnGameThread()) SaveGame(TEXT("Autosave"), true);
		};
		// Magic effects on actors (CEMagic.cpp): their health, fire on them.
		auto CharacterOf = [this](const FFormKey& Reference) -> ACECharacter*
		{
			for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It) if (It->GetScriptReference() == Reference) return *It;
			return nullptr;
		};
		// A noise someone made somewhere (a script's detection event): those near hear it as theirs.
		Scripts->DetectionEvent = [CharacterOf](const FFormKey& Where, const FFormKey& NoiseOwner, int32 Level)
		{
			if (ACECharacter* C = CharacterOf(NoiseOwner)) C->MakeNoise(FMath::Clamp(Level / 50.f, 0.f, 2.f));
		};
		Scripts->IsLiveActor = [CharacterOf](const FFormKey& Reference) { return CharacterOf(Reference) != nullptr; };
		Scripts->ResistedMagnitude = [CharacterOf](const FFormKey& Target, const FFormKey& ResistValue, float Magnitude)
		{
			const ACECharacter* C = CharacterOf(Target);
			return C ? C->ResistedMagnitude(ResistValue, Magnitude) : Magnitude;
		};
		Scripts->ChangeActorHealth = [CharacterOf](const FFormKey& Target, const FFormKey& Caster, float Delta)
		{
			ACECharacter* C = CharacterOf(Target);
			if (!C) return;
			if (Delta < 0.f) C->ApplyDamage(-Delta, Caster.IsNull() ? nullptr : CharacterOf(Caster), FFormKey(), true);
			else C->Heal(Delta);
		};
		Scripts->ShowEffectBurning = [CharacterOf](const FFormKey& Target, const FFormKey& Caster, float Seconds)
		{
			if (ACECharacter* C = CharacterOf(Target)) C->ShowOnFire(Seconds);
		};
		Scripts->PlaceExplosion = [this](const FFormKey& Explosion, const FVector3f& Where, const FFormKey& Source)
		{
			UCEFireSystem* Fire = UCEFireSystem::Get(this);
			if (!Fire) return;
			ACECharacter* By = nullptr;
			for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It) if (It->GetScriptReference() == Source) { By = *It; break; }
			const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			Fire->Explode(Scripts ? Scripts->ToUnrealAt(Source.IsNull() ? Scripts->ActingPlayer() : Source, Where) : CEWorld::ToUnrealPosition(Where), Explosion, By, FFormKey());
		};
		// The character the host player looks at (within 30 m): LL_FourPlay's crosshair functions.
		Scripts->CrosshairReference = [Host]() -> FFormKey
		{
			ACEPlayerController* PC = Host();
			ACECharacter* Body = PC ? Cast<ACECharacter>(PC->GetPawn()) : nullptr;
			if (!Body) return FFormKey();
			FVector Eye;
			FRotator View;
			PC->GetPlayerViewPoint(Eye, View);
			FHitResult Hit;
			FCollisionQueryParams Params(SCENE_QUERY_STAT(CECrosshair), false, Body);
			if (!Body->GetWorld()->LineTraceSingleByChannel(Hit, Eye, Eye + View.Vector() * 3000.0, ECC_Visibility, Params)) return FFormKey();
			const ACECharacter* Other = Cast<ACECharacter>(Hit.GetActor());
			return Other ? Other->GetScriptReference() : FFormKey();
		};
		// First person, unless the host plays in third person (or the debug camera sits behind the character).
		Scripts->IsFirstPerson = [Host]()
		{
			const IConsoleVariable* Third = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Debug.ThirdPerson"));
			const ACEPlayerController* PC = Host();
			const ACECharacter* Body = PC ? Cast<ACECharacter>(PC->GetPawn()) : nullptr;
			return (!Third || Third->GetFloat() <= 0.f) && !(Body && Body->IsThirdPerson());
		};
		const TWeakObjectPtr<UCEScriptSubsystem> WeakScripts = Scripts;
		Scripts->OpenMenu = [Host, WeakScripts](const FString& Menu)
		{
			ACEPlayerController* PC = Host();
			if (const UCEScriptSubsystem::FCustomMenu* Custom = PC && WeakScripts.IsValid() ? WeakScripts->FindCustomMenu(Menu) : nullptr)
			{
				PC->ClientOpenCustomMenu(Custom->Name, Custom->Path, Custom->MenuFlags, Custom->Depth);
				return true;
			}
			if (!PC || !(Menu.Equals(TEXT("LooksMenu"), ESearchCase::IgnoreCase) || Menu.Equals(TEXT("SPECIALMenu"), ESearchCase::IgnoreCase) || Menu.Equals(TEXT("LevelUpMenu"), ESearchCase::IgnoreCase))) return false;
			// Character creation proper (ShowRaceMenu mode 0): the menu offers the sex switch.
			const bool bCreation = Menu.Equals(TEXT("LooksMenu"), ESearchCase::IgnoreCase) && WeakScripts.IsValid() && WeakScripts->GetRaceMenuMode() == 0;
			PC->ClientOpenMenu(bCreation ? Menu + TEXT(":Creation") : Menu);
			return true;
		};
		Scripts->OpenBarter = [Host](const FFormKey& Vendor, const FFormKey& Faction)
		{
			ACEPlayerController* PC = Host();
			return PC && PC->StartBarter(Vendor, Faction);
		};
		Scripts->SetMenuValue = [Host](const FString& Menu, const FString& Path, const FString& Value)
		{
			ACEPlayerController* PC = Host();
			if (!PC || !Menu.Equals(TEXT("HUDMenu"), ESearchCase::IgnoreCase)) return false;
			PC->ClientSetMenuValue(Menu, Path, Value);
			return true;
		};
		// Custom menus are the host's own (scripts run there): their values straight from its player.
		auto LocalMenus = [Host]() -> FCECustomMenus*
		{
			ACEPlayerController* PC = Host();
			return PC && PC->IsLocalController() ? PC->GetCustomMenus() : nullptr;
		};
		Scripts->GetMenuVar = [LocalMenus](const FString& Menu, const FString& Path)
		{
			FCECustomMenus* Menus = LocalMenus();
			return Menus ? Menus->Get(Menu, Path) : TOptional<CEScript::FScriptValue>();
		};
		Scripts->SetMenuVar = [LocalMenus](const FString& Menu, const FString& Path, const CEScript::FScriptValue& Value)
		{
			FCECustomMenus* Menus = LocalMenus();
			return Menus && Menus->Set(Menu, Path, Value);
		};
		Scripts->InvokeMenu = [LocalMenus](const FString& Menu, const FString& Path, const TArray<CEScript::FScriptValue>& Args)
		{
			FCECustomMenus* Menus = LocalMenus();
			return Menus ? Menus->Invoke(Menu, Path, Args) : TOptional<CEScript::FScriptValue>();
		};
		Scripts->LoadIntoMenu = [LocalMenus](const FString& Menu, const FString& Source, const FString& Asset, TFunction<void(bool, const FString&)> Done)
		{
			FCECustomMenus* Menus = LocalMenus();
			return Menus && Menus->Load(Menu, Source, Asset, MoveTemp(Done));
		};
		Scripts->GetMenuValue = [Host](const FString& Menu, const FString& Path)
		{
			const ACEPlayerController* PC = Host();
			return PC ? PC->GetMenuValue(Menu, Path) : TOptional<FString>();
		};
		Scripts->SetInputDisabled = [ForEachPlayer](const FCEInputDisabled& Disabled)
		{
			ForEachPlayer([&](ACEPlayerController& PC) { PC.ClientSetInputDisabled(Disabled.Flags); });
		};
		Scripts->ForceFirstPerson = [ForEachPlayer](bool bFirstPerson) { ForEachPlayer([&](ACEPlayerController& PC) { PC.ClientForceFirstPerson(bFirstPerson); }); };
		Scripts->ShowQuestUpdate = [ForEachPlayer](const FCEQuestUpdate& Update)
		{
			const FCEQuestNotice Notice(Update);
			ForEachPlayer([&](ACEPlayerController& PC) { PC.ClientQuestNotice(Notice); });
		};
		Scripts->OpenContainerForPlayer = [this](const FFormKey& Reference, const FFormKey& Base)
		{
			ACEPlayerController* PC = Cast<ACEPlayerController>(GetWorld()->GetFirstPlayerController());
			if (!PC) return false;
			UE_LOG(LogCommonwealth, Log, TEXT("Activate: a script opens container %s for the player"), *Reference.ToString());
			PC->OpenContainer(Reference, Base, FVector::ZeroVector, true);
			return true;
		};
		Scripts->TravelThrough = [this](const FFormKey& Door, const FFormKey& TeleportDoor, const FPlacement& Arrival)
		{
			// A newer journey replaces one not begun (a script's MoveTo, then a door, in one go: the door wins).
			if (PendingTravel.IsSet() && PendingTravel->Door == TeleportDoor) return;
			UE_LOG(LogCommonwealth, Log, TEXT("Travel through %s to %s"), *Door.ToString(), *TeleportDoor.ToString());
			// Whoever the door's script acts for goes (a friend alone; the host alone in multiplayer).
			const UCEScriptSubsystem* S = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			APlayerController* Who = S ? ControllerOfScriptPlayer(S->ActingPlayer()) : nullptr;
			if (Who && !Who->IsLocalController())
			{
				FriendTravels.Add(FPendingTravel{ TeleportDoor, Arrival, 0, FFormKey(), Who });
				return;
			}
			PendingTravel = FPendingTravel{ TeleportDoor, Arrival, 0, FFormKey(), Who };
			GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->SetBusy(TEXT("Travelling"));
		};
		Scripts->PlayEffectShader = [Find](const FFormKey& Reference, const FFormKey& Shader, float Seconds)
		{
			if (ACECharacter* Body = Find(Reference)) Body->PlayEffectShader(Shader, Seconds);
		};
		Scripts->PlayArtObject = [Find](const FFormKey& Reference, const FFormKey& Art, float Seconds)
		{
			if (ACECharacter* Body = Find(Reference)) Body->PlayArtObject(Art, Seconds);
		};
		Scripts->ShowTerminal = [this, WeakWorld](const FFormKey& Terminal)
		{
			UWorld* World = WeakWorld.Get();
			if (World) OpenTerminal(Cast<ACEPlayerController>(World->GetFirstPlayerController()), FFormKey(), Terminal);
		};
		Scripts->FireWeaponFrom = [Find, WeakWorld](const FFormKey& Source, const FFormKey& Weapon, const FFormKey& Ammo)
		{
			UWorld* World = WeakWorld.Get();
			UCEWorldSubsystem* Worlds = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
			UCEScriptSubsystem* Scripts = World ? World->GetSubsystem<UCEScriptSubsystem>() : nullptr;
			FString Error;
			const TSharedPtr<const FCEGameData> Data = Worlds ? Worlds->GetGameData(Error) : nullptr;
			if (!Data || !Scripts) return;
			// From: a character's eyes the way it looks, else the reference along its facing.
			FVector From, Dir;
			ACECharacter* Shooter = Find(Source);
			if (Shooter)
			{
				FRotator View;
				Shooter->GetActorEyesViewPoint(From, View);
				Dir = View.Vector();
			}
			else
			{
				FPlacement At;
				if (!Scripts->FindReference(Source, At)) return;
				From = Scripts->ToUnrealAt(Source, At.Position);
				Dir = CEWorld::ToUnrealRotation(At.Rotation).GetForwardVector();
			}
			// What it fires: the weapon's projectile, else its ammo's (the given ammo first).
			FItemRecordInfo W, A;
			CEWorld::ReadItem(*Data, Weapon, W);
			FFormKey Projectile = W.Projectile;
			const FFormKey AmmoForm = Ammo.IsNull() ? W.Ammo : Ammo;
			if (Projectile.IsNull() && !AmmoForm.IsNull() && CEWorld::ReadItem(*Data, AmmoForm, A)) Projectile = A.Projectile;
			FProjectileInfo P;
			FRecordData PR;
			const bool bProjectile = !Projectile.IsNull() && Data->GetDatabase().Read(Projectile, PR, Error) && CEData::DecodeProjectile(PR, P);
			// Where it lands (100 m at most).
			FHitResult Hit;
			FCollisionQueryParams Params(SCENE_QUERY_STAT(ScriptWeaponFire), false, Shooter);
			const FVector End = From + Dir * 10000.0;
			const bool bHit = World->LineTraceSingleByChannel(Hit, From + Dir * 30.0, End, ECC_Visibility, Params);
			const FVector Impact = bHit ? Hit.ImpactPoint : End;
			if (bProjectile && !P.Explosion.IsNull())
			{
				if (UCEFireSystem* Fire = UCEFireSystem::Get(World)) Fire->Explode(Impact, P.Explosion, Shooter, Weapon);
			}
			else if (ACECharacter* Victim = bHit ? Cast<ACECharacter>(Hit.GetActor()) : nullptr)
			{
				Victim->ApplyDamage(float(W.Damage + W.TypedDamage), Shooter, Weapon);
			}
			UE_LOG(LogCommonwealth, Log, TEXT("Scripts: %s fires %s (projectile %s) at %s"), *Source.ToString(), *Weapon.ToString(), *Projectile.ToString(), *Impact.ToString());
		};
		Scripts->FireSpellProjectile = [Find, WeakWorld](const FFormKey& Projectile, const FFormKey& Source, const FFormKey& Target, FFormKey& OutHit) -> bool
		{
			UWorld* World = WeakWorld.Get();
			UCEWorldSubsystem* Worlds = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
			UCEScriptSubsystem* Scripts = World ? World->GetSubsystem<UCEScriptSubsystem>() : nullptr;
			FString Error;
			const TSharedPtr<const FCEGameData> Data = Worlds ? Worlds->GetGameData(Error) : nullptr;
			FProjectileInfo P;
			FRecordData PR;
			if (!Data || !Scripts || !Data->GetDatabase().Read(Projectile, PR, Error) || !CEData::DecodeProjectile(PR, P)) return false;
			// From the source (a character's eyes) through the target, as far as the projectile goes.
			ACECharacter* Shooter = Find(Source);
			ACECharacter* Aimed = Find(Target);
			FVector From, To;
			FPlacement At;
			if (Shooter) { FRotator View; Shooter->GetActorEyesViewPoint(From, View); }
			else if (Scripts->FindReference(Source, At)) From = Scripts->ToUnrealAt(Source, At.Position);
			else return false;
			if (Aimed) To = Aimed->GetActorLocation();
			else if (Scripts->FindReference(Target, At)) To = Scripts->ToUnrealAt(Target, At.Position);
			else return false;
			const FVector Dir = (To - From).GetSafeNormal();
			if (Dir.IsNearlyZero()) return false;
			const double Range = (P.Range > 0.f ? double(P.Range) : 10000.0) * CEWorld::UnitsToCm;
			FHitResult Hit;
			FCollisionQueryParams Params(SCENE_QUERY_STAT(ScriptSpellProjectile), false, Shooter);
			const FVector End = From + Dir * FMath::Max(Range, FVector::Dist(From, To));
			const bool bHit = World->LineTraceSingleByChannel(Hit, From, End, ECC_Visibility, Params);
			const FVector Impact = bHit ? Hit.ImpactPoint : End;
			if (const ACECharacter* Victim = bHit ? Cast<ACECharacter>(Hit.GetActor()) : nullptr) OutHit = Victim->GetScriptReference();
			// (A beam's explosion goes off where it ends even if nothing is there; it only flies so far.)
			if (!P.Explosion.IsNull() && (bHit || (P.Type & FProjectileInfo::Beam)))
			{
				if (UCEFireSystem* Fire = UCEFireSystem::Get(World)) Fire->Explode(Impact, P.Explosion, Shooter, FFormKey(), Source);
			}
			UE_LOG(LogCommonwealth, Verbose, TEXT("Scripts: %s casts %s at %s: lands at %s%s"), *Source.ToString(), *Projectile.ToString(), *Target.ToString(), *Impact.ToString(),
				OutHit.IsNull() ? TEXT("") : *(TEXT(" on ") + OutHit.ToString()));
			return true;
		};
		Scripts->PlayCharacterIdle = [Find, WeakWorld](const FFormKey& Reference, const FFormKey& Idle)
		{
			ACECharacter* Body = Find(Reference);
			UWorld* World = WeakWorld.Get();
			UCEWorldSubsystem* Worlds = World && World->GetGameInstance() ? World->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
			FString Error;
			const TSharedPtr<const FCEGameData> Data = Worlds ? Worlds->GetGameData(Error) : nullptr;
			FRecordData Record;
			if (!Body || !Data || !Data->GetDatabase().Read(Idle, Record, Error)) return false;
			const FString EditorId = Record.GetString(CEData::MakeTag("EDID"));
			if (EditorId.IsEmpty()) return false;
			Body->PlayIdle(EditorId);
			return true;
		};
		// (Unloaded since it was here: its remembered look, which it comes back with.)
		Scripts->ReadAppearance = [Find, WeakThis = TWeakObjectPtr<ACEGameMode>(this)](const FFormKey& Reference, FCEAppearance& Out)
		{
			ACECharacter* Body = Find(Reference);
			if (!Body)
			{
				const FCESavedCharacter* Memory = WeakThis.IsValid() ? WeakThis->RememberedNpcs.Find(Reference) : nullptr;
				if (!Memory || !Memory->bHasAppearance || !Memory->Appearance.IsSet()) return false;
				Out = Memory->Appearance;
				return true;
			}
			if (!Body->GetAppearance().IsSet()) return false;
			Out = Body->GetAppearance();
			return true;
		};
		Scripts->WornHeelHeight = [Find](const FFormKey& Reference)
		{
			const ACECharacter* Body = Find(Reference);
			return Body ? Body->GetWornHeelHeight() : 0.f;
		};
		// NAF scenes: who the actors are, showing their parts, their equipment sets.
		FCENafScenes& Naf = Scripts->GetNafScenes();
		Naf.Host.Describe = [Find](const FFormKey& Reference, FCENafScenes::FActor& Out)
		{
			const ACECharacter* Body = Find(Reference);
			if (!Body) return false;
			const FVector Feet = Body->GetActorLocation() - FVector(0.0, 0.0, Body->GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
			Out.Position = CEWorld::ToGamePosition(Feet);
			// Back from an Unreal yaw to the game's heading (clockwise from north): the inverse of CEWorld::ToUnrealYaw.
			const double Yaw = FMath::DegreesToRadians(Body->GetActorRotation().Yaw);
			Out.Heading = float(FMath::Atan2(FMath::Cos(Yaw), -FMath::Sin(Yaw)));
			Out.bFemale = Body->GetAppearance().bFemale;
			Out.Race = Body->GetAppearance().Race.ToKey();
			Out.bDead = Body->IsDead();
			Out.bInCombat = Body->GetCombatTarget() != nullptr;
			return true;
		};
		Naf.Host.Play = [Find](const FFormKey& Reference, const FCENafPlay* Play)
		{
			if (ACECharacter* Body = Find(Reference)) Body->SetNafPart(Play);
		};
		Naf.Host.ClipExists = [this](const FString& File)
		{
			UCEWorldSubsystem* World = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
			FString Error;
			const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
			return !Data || Data->GetVfs().Exists(File);
		};
		Naf.Host.ClipDuration = [this](const FString& File) -> float
		{
			UCEWorldSubsystem* World = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
			FString Error;
			const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
			UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
			if (!Data || !Cache || !Data->GetVfs().Exists(File)) return 0.f;
			const TSharedPtr<const FCEAnimClip> Clip = Cache->GetAnimation(File, TEXT("meshes/actors/character/characterassets/skeleton.nif"));
			return Clip ? Clip->Duration : 0.f;
		};
		Naf.Host.ApplyEquipmentSet = [Find, Scripts](const FFormKey& Reference, const CENaf::FEquipmentSet& Set)
		{
			ACECharacter* Body = Find(Reference);
			if (Body && Scripts->GetNafScenes().GetData()) Body->ApplyNafEquipmentSet(Set, *Scripts->GetNafScenes().GetData());
		};
		Scripts->FindActorsNear = [WeakWorld](const FVector3f& Center, float Radius, bool bIncludeDead)
		{
			TArray<FFormKey> Out;
			UWorld* World = WeakWorld.Get();
			if (!World) return Out;
			// (In the area of whoever the script acts for: game positions are measured from their area's origin.)
			const UCEScriptSubsystem* S = World->GetSubsystem<UCEScriptSubsystem>();
			const FVector Where = S ? S->ToUnrealAt(S->ActingPlayer(), Center) : CEWorld::ToUnrealPosition(Center);
			const double Reach = double(Radius) * CEWorld::UnitsToCm;
			for (TActorIterator<ACECharacter> It(World); It; ++It)
			{
				if ((!bIncludeDead && It->IsDead()) || FVector::Dist(It->GetActorLocation(), Where) > Reach) continue;
				const FFormKey Key = It->GetScriptReference();
				if (!Key.IsNull()) Out.AddUnique(Key);
			}
			return Out;
		};
		Scripts->IsSwimming = [Find](const FFormKey& Reference)
		{
			const ACECharacter* Body = Find(Reference);
			return Body && Body->GetCharacterMovement() && Body->GetCharacterMovement()->IsSwimming();
		};
		Scripts->WriteAppearance = [Find, WeakThis = TWeakObjectPtr<ACEGameMode>(this)](const FFormKey& Reference, const FCEAppearance& Appearance)
		{
			ACECharacter* Body = Find(Reference);
			if (!Body)
			{
				FCESavedCharacter* Memory = WeakThis.IsValid() ? WeakThis->RememberedNpcs.Find(Reference) : nullptr;
				if (!Memory || !Memory->bHasAppearance) return false;
				Memory->Appearance = Appearance;
				return true;
			}
			Body->SetAppearance(Appearance);
			return true;
		};
		TWeakObjectPtr<ACEGameMode> WeakMode(this);
		Scripts->PlaySound = [WeakMode, Find](const FFormKey& Descriptor, const FFormKey& Source, TFunction<void()> OnDone) -> int32
		{
			ACEGameMode* Mode = WeakMode.Get();
			ACEGameState* State = Mode ? Mode->GetGameState<ACEGameState>() : nullptr;
			UCEScriptSubsystem* S = Mode ? Mode->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
			if (!State) return 0;
			if (ACECharacter* Body = Source.IsNull() ? nullptr : Find(Source)) return State->PlaySoundForAll(Descriptor, nullptr, Body, MoveTemp(OnDone));
			FPlacement At;
			if (S && !Source.IsNull() && S->FindReference(Source, At))
			{
				const FVector Where = S->ToUnrealAt(Source, At.Position);
				return State->PlaySoundForAll(Descriptor, &Where, nullptr, MoveTemp(OnDone));
			}
			return State->PlaySoundForAll(Descriptor, nullptr, nullptr, MoveTemp(OnDone));
		};
		Scripts->SpeakLine = [WeakMode, Find](const FCESpokenLine& Line)
		{
			ACEGameMode* Mode = WeakMode.Get();
			ACEGameState* State = Mode ? Mode->GetGameState<ACEGameState>() : nullptr;
			UCEScriptSubsystem* S = Mode ? Mode->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
			if (!State) return;
			// Who: the speaker's name (its base's), as the subtitle shows it.
			FString Name;
			FString Error;
			UCEWorldSubsystem* WorldData = Mode->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
			const TSharedPtr<const FCEGameData> Data = WorldData ? WorldData->GetGameData(Error) : nullptr;
			ACECharacter* Body = Find(Line.Speaker);
			if (Data && !UCEScriptSubsystem::IsPlayerReference(Line.Speaker))
			{
				FFormKey Base = S && S->ActorBaseOf ? S->ActorBaseOf(Line.Speaker) : FFormKey();
				FRecordData R;
				if (Base.IsNull() && Data->GetDatabase().Read(Line.Speaker, R, Error)) Base = R.GetFormKey(CEData::MakeTag("NAME"));
				// Its name as shown (FULL): one without (the prologue's spouse) is said without a name, never its editor ID.
				FRecordData BaseRecord;
				if (!Base.IsNull() && Data->GetDatabase().Read(Base, BaseRecord, Error)) Name = Data->GetText(BaseRecord, CEData::MakeTag("FULL"));
			}
			if (Body)
			{
				State->SpeakForAll(Line.VoicePath, Name, Line.Subtitle, Line.Seconds, Body, nullptr, Line.OutputModel, Line.Speaker, Line.bToPlayer);
				return;
			}
			FPlacement At;
			if (S && S->FindReference(Line.Speaker, At))
			{
				const FVector Where = S->ToUnrealAt(Line.Speaker, At.Position);
				State->SpeakForAll(Line.VoicePath, Name, Line.Subtitle, Line.Seconds, nullptr, &Where, Line.OutputModel, Line.Speaker);
				return;
			}
			State->SpeakForAll(Line.VoicePath, Name, Line.Subtitle, Line.Seconds, nullptr, nullptr, Line.OutputModel, Line.Speaker);
		};
		Scripts->BroadcastLine = [WeakMode](const FCESpokenLine& Line, const FFormKey& Quest, bool bMusic)
		{
			ACEGameMode* Mode = WeakMode.Get();
			ACEGameState* State = Mode ? Mode->GetGameState<ACEGameState>() : nullptr;
			UCEAudioSubsystem* Audio = Mode ? UCEAudioSubsystem::Get(Mode) : nullptr;
			// The speaker transmits (XRDO): its frequency (a script may have changed it), range, and where it is.
			UCEAudioSubsystem::FBroadcast B;
			if (!State || !Audio || !Audio->DescribeTransmitter(Line.Speaker, Quest, B)) return;
			B.Path = Line.VoicePath;
			B.Seconds = Line.Seconds;
			B.bMusic = bMusic;
			B.Subtitle = Line.Subtitle;
			State->BroadcastForAll(B);
		};
		Scripts->StopSpeaking = [WeakMode](const FFormKey& Speaker)
		{
			if (ACEGameState* State = WeakMode.IsValid() ? WeakMode->GetGameState<ACEGameState>() : nullptr) State->StopSpeakingForAll(Speaker);
		};
		Scripts->StopSound = [WeakMode](int32 Instance)
		{
			if (ACEGameState* State = WeakMode.IsValid() ? WeakMode->GetGameState<ACEGameState>() : nullptr) State->StopSoundForAll(Instance, 0.1f);
		};
		Scripts->SetSoundVolume = [WeakMode](int32 Instance, float Volume)
		{
			if (ACEGameState* State = WeakMode.IsValid() ? WeakMode->GetGameState<ACEGameState>() : nullptr) State->SetSoundVolumeForAll(Instance, Volume);
		};
		Scripts->ChangeMusic = [WeakMode](const FFormKey& Music, bool bAdd)
		{
			if (ACEGameState* State = WeakMode.IsValid() ? WeakMode->GetGameState<ACEGameState>() : nullptr) State->ChangeMusicForAll(Music, bAdd);
		};
		Scripts->FindGround = [World = TWeakObjectPtr<UWorld>(GetWorld())](FVector3f& Position)
		{
			UWorld* W = World.Get();
			if (!W) return false;
			const UCEScriptSubsystem* S = W->GetSubsystem<UCEScriptSubsystem>();
			const FVector At = S ? S->ToUnrealAt(S->ActingPlayer(), Position) : CEWorld::ToUnrealPosition(Position);
			FHitResult Hit;
			FCollisionQueryParams Params(TEXT("CEFindGround"), false);
			if (!W->LineTraceSingleByChannel(Hit, At + FVector(0, 0, 150), At - FVector(0, 0, 400), ECC_WorldStatic, Params)) return false;
			Position.Z = CEWorld::ToGamePosition(Hit.ImpactPoint).Z;
			return true;
		};
		Scripts->LocateCharacter = [Find](const FFormKey& Reference, FPlacement& Out)
		{
			ACECharacter* Body = Find(Reference);
			if (!Body) return false;
			// Game positions are the feet (the capsule's centre is half its height up: AAF scenes placed at an actor, and
			// markers a script put there, floated that high above the ground).
			Out.Position = CEWorld::ToGamePosition(Body->GetActorLocation() - FVector(0.0, 0.0, Body->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()));
			// Game heading (Z) runs clockwise from north; Unreal yaw counter-clockwise from +X with Y mirrored.
			Out.Rotation = FVector3f(0.f, 0.f, FMath::DegreesToRadians(90.f + float(Body->GetActorRotation().Yaw)));
			return true;
		};
		Scripts->LocateCharacterBody = [Find](const FFormKey& Reference, FVector& Out)
		{
			const ACECharacter* Body = Find(Reference);
			if (Body) Out = Body->GetActorLocation();
			return Body != nullptr;
		};
		Scripts->MoveCharacter = [Find](const FFormKey& Reference, const FPlacement& To)
		{
			ACECharacter* Body = Find(Reference);
			if (!Body) return false;
			// Game positions are the feet; the capsule's centre goes half its height above (at the feet it sinks into the
			// ground and TeleportTo refuses: the Vault-Tec rep sent to the vault on the bridge, MQ101). A script's MoveTo
			// always moves, as the game's does: when the spot is still blocked, there anyway.
			// (In the area of the cell it's moved to: MoveTo notes that first.)
			const UCEScriptSubsystem* S = Body->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			const FVector Where = (S ? S->ToUnrealAt(Reference, To.Position) : CEWorld::ToUnrealPosition(To.Position)) + FVector(0, 0, Body->GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
			const FRotator Facing(0.0, CEWorld::ToUnrealYaw(To.Rotation.Z), 0.0);
			// Out of a seat first: teleported seated (collision off), it would land falling with nothing to stop it and
			// drop through the floor (the spouse and Codsworth at MQ101 stage 230, the scene after waiting on them for ever).
			Body->DropOutOfFurniture();
			if (!Body->TeleportTo(Where, Facing))
			{
				Body->TeleportTo(Where, Facing, false, true);
				UE_LOG(LogCommonwealth, Log, TEXT("MoveTo: %s to %s: the spot is blocked, moved anyway"), *Reference.ToString(), *Where.ToString());
			}
			// A corpse: its body goes there, not only where it once stood.
			if (Body->IsLimp()) Body->PlaceLimpBody(Where - FVector(0, 0, Body->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()));
			return true;
		};
		Scripts->MoveToReference = [WeakMode](const FFormKey& Reference, const FFormKey& Target, const FPlacement& To)
		{
			ACEGameMode* Mode = WeakMode.Get();
			if (!Mode || !UCEScriptSubsystem::IsPlayerReference(Reference)) return false;
			FString Error;
			const TSharedPtr<const FCEGameData> Data = Mode->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
			if (!Data) return false;
			// The cell the target is in now: a start mod moves its marker out to the chosen start before sending the player.
			UCEScriptSubsystem* Scripts = Mode->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			const FFormKey Cell = Scripts ? Scripts->CurrentCellOf(Target) : Data->GetDatabase().GetReferenceCell(Target);
			if (Cell.IsNull()) return false;
			const FFormKey World = Data->GetDatabase().GetCellWorld(Cell);
			const bool bHere = World.IsNull() ? (Mode->CellActor && Mode->CellActor->GetCell() == Cell) : (Mode->Exterior && Mode->Exterior->GetWorldSpace() == World);
			if (bHere) return false;
			// Somewhere else: there, as through a load door (next frame: the script that asked is still running).
			UE_LOG(LogCommonwealth, Log, TEXT("MoveTo: the player goes to %s (cell %s)"), *Target.ToString(), *Cell.ToString());
			Mode->PendingTravel = FPendingTravel{ Target, To, 0, Cell };
			return true;
		};
		Scripts->ActorBaseOf = [Find](const FFormKey& Reference)
		{
			ACECharacter* Body = Find(Reference);
			return Body ? Body->GetActorBase() : FFormKey();
		};
		Scripts->ToggleQuickBoy = [WeakMode]()
		{
			ACEPlayerController* PC = WeakMode.IsValid() ? Cast<ACEPlayerController>(WeakMode->GetWorld()->GetFirstPlayerController()) : nullptr;
			if (PC) PC->ToggleQuickBoy();
		};
		Scripts->WaitAnywhere = [WeakMode]()
		{
			ACEPlayerController* PC = WeakMode.IsValid() ? Cast<ACEPlayerController>(WeakMode->GetWorld()->GetFirstPlayerController()) : nullptr;
			if (PC) PC->WaitAnywhere();
		};
		Scripts->UseFurniture = [Find, WeakMode](const FFormKey& Actor, const FFormKey& Furniture, bool bSnap)
		{
			// The player on the way somewhere (a script's MoveTo or door just before): in it once there.
			ACEGameMode* Mode = WeakMode.Get();
			if (Mode && UCEScriptSubsystem::IsPlayerReference(Actor) && (Mode->PendingTravel || Mode->PendingArrival))
			{
				Mode->AfterTravel.Add([Find, Actor, Furniture, bSnap]
				{
					ACECharacter* Body = Find(Actor);
					if (!Body || !Body->UseFurnitureReference(Furniture, bSnap)) UE_LOG(LogCommonwealth, Warning, TEXT("Furniture %s: the player isn't near it after travelling"), *Furniture.ToString());
				});
				return true;
			}
			ACECharacter* Body = Find(Actor);
			// A player sent to a workbench (ECO's Universal Workbench activates its chosen mode's bench for them): its menu.
			ACEPlayerController* Crafter = Body ? Cast<ACEPlayerController>(Body->GetController()) : nullptr;
			const UCEScriptSubsystem* Scripts = Mode ? Mode->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
			if (Crafter && Scripts && !bSnap && Crafter->StartModBench(Furniture, Scripts->ReferenceBase(Furniture), Body->GetActorLocation())) return true;
			return Body && Body->UseFurnitureReference(Furniture, bSnap);
		};
		Scripts->GetUpFrom = [Find](const FFormKey& Actor, const FFormKey& Furniture)
		{
			ACECharacter* Body = Find(Actor);
			if (!Body || !Body->IsUsingFurniture() || Body->GetFurnitureReference() != Furniture) return false;
			UE_LOG(LogCommonwealth, Log, TEXT("Furniture %s: %s gets up (activated by a script)"), *Furniture.ToString(), *Actor.ToString());
			Body->LeaveFurniture();
			return true;
		};
		Scripts->PlayGraphEvent = [Find, WeakWorld](const FFormKey& Reference, const FString& Event)
		{
			ACECharacter* Body = Find(Reference);
			if (!Body && WeakWorld.IsValid())
			{
				for (TActorIterator<ACECharacter> It(WeakWorld.Get()); It && !Body; ++It)
				{
					if (It->GetFurnitureReference() == Reference) Body = *It;
				}
			}
			if (!Body) return false;
			Body->PlayGraphEvent(FName(*Event));
			return true;
		};
	}

	CESim::FSimServer::FConfig Config;
	Config.SharedMods = CENet::SharedModsFromCommandLine();

	Server = MakeUnique<CESim::FSimServer>(MoveTemp(Config),
		[this](uint32 Connection, TArray<uint8>&& Message)
		{
			if (ACEPlayerController* Controller = FindController(Connection))
			{
				Controller->SendMessageToClient(Message);
			}
		},
		[this](uint32 Connection, const FString& Reason)
		{
			if (ACEPlayerController* Controller = FindController(Connection))
			{
				UE_LOG(LogCommonwealth, Log, TEXT("Kicking connection %u: %s"), Connection, *Reason);
				++NumKicked;
				PendingKicks.Add({ Controller, FPlatformTime::Seconds() + 1.0 });
			}
		});

	FParse::Value(FCommandLine::Get(), TEXT("CENetTest="), NetTest);
	NetTestStart = FPlatformTime::Seconds();
	UE_LOG(LogCommonwealth, Log, TEXT("Session server started (%d shared mods)%s"), CENet::SharedModsFromCommandLine().Num(),
		NetTest.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(", net test '%s'"), *NetTest));
}

void ACEGameMode::LevelNpc(ACECharacter& Character, const FFormKey& Base, const FFormKey& Reference, const FFormKey& Cell)
{
	UCEWorldSubsystem* WorldData = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = WorldData ? WorldData->GetGameData(Error) : nullptr;
	if (!Data) return;
	const FFormKey Zone = FCELeveling::ZoneOf(*Data, Reference, Cell);
	const int32 ZoneLevel = Leveling.ZoneLevel(*Data, Zone, GetWorld());
	const int32 ListLevel = FCELeveling::ListLevel(*Data, Reference, ZoneLevel, GetWorld());
	const int32 ActorLevel = FCELeveling::ActorLevel(*Data, Base, GetTypeHash(Reference), ListLevel, ZoneLevel);
	Character.SetLevels(ListLevel, ActorLevel);
	UE_LOG(LogCommonwealth, Verbose, TEXT("Leveling: %s (%s): zone level %d, list level %d, level %d"), *Reference.ToString(), *Base.ToString(), ZoneLevel, ListLevel, ActorLevel);
}

void ACEGameMode::StartPlay()
{
	// What to play: asked on the setup screen (the data waits for it), else as the settings say. Before the actors'
	// BeginPlay (Super), so the player's front end sees which.
	if (UCEWorldSubsystem* WorldData = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>(); WorldData && !WorldData->HasBegunLoad())
	{
		const bool bAsk = FCESettings::ShouldAskSetup();
		WorldData->HoldLoad(bAsk);
		if (!bAsk) FCESettings::ChooseSetupFromSettings();
	}
	Super::StartPlay();

	FString CellName;
	// -CELoad=<slot> (tests, shortcuts): straight into a save, as Continue does.
	static bool bCommandLineLoadDone = false;
	FString CommandLineLoad;
	if (!bCommandLineLoadDone && FParse::Value(FCommandLine::Get(), TEXT("CELoad="), CommandLineLoad))
	{
		bCommandLineLoadDone = true;
		GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->BeginLoadGameData();
		PendingLoadSlot = CommandLineLoad;
	}
	else if (GetWorld()->URL.HasOption(TEXT("CELoad")))
	{
		// Loading a save: the data loads behind the loading screen, then the save (TickPendingLoads).
		GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->BeginLoadGameData();
		PendingLoadSlot = GetWorld()->URL.GetOption(TEXT("CELoad="), TEXT(""));
		PendingLoadSlot.ReplaceCharInline(TEXT('+'), TEXT(' ')); // (slot names are letters, digits, spaces, - and _)
	}
	else if (FParse::Value(FCommandLine::Get(), TEXT("CECell="), CellName) || FParse::Value(FCommandLine::Get(), TEXT("CEWorldSpace="), CellName))
	{
		// The game data loads in the background; the start cell when it's in (TickPendingLoads), with the loading screen up.
		GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->BeginLoadGameData();
		PendingStartCell = CellName;
	}
	else
	{
		// The main menu: the game data loads behind it, ready for New.
		GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->BeginLoadGameData();
		bFrontEnd = true;
	}
}

void ACEGameMode::NewGame(const FString& CellName)
{
	Leveling.Zones.Reset(); // a new world: no place has been leveled yet
	if (ACEGameState* State = GetGameState<ACEGameState>())
	{
		State->RestoreDoors({}); // nor any door touched
		State->RestoreAnimations({}); // nor anything animated by scripts
		State->SetModifiers(FCEGameModifiers::ForNewGame()); // and the rules chosen for it (the New Game screen's)
	}
	if (CVarPrologue.GetValueOnGameThread() && CellName.IsEmpty())
	{
		if (!CellActor && !Exterior)
		{
			bPendingPrologue = true; // TickPendingLoads, once the data is in
			return;
		}
		if (NewGameFromPrologue()) return;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("New game in %s"), *CellName);
	if (!CellActor && !Exterior)
	{
		PendingStartCell = CellName; // TickPendingLoads, once the data is in
		return;
	}
	const FString Result = CenterOnCell(CellName);
	UE_LOG(LogCommonwealth, Log, TEXT("New game: %s"), *Result);
}

namespace
{
	FFormKey WorldStartForm(const TCHAR* Key)
	{
		FString Entry;
		GConfig->GetString(TEXT("CommonwealthEngine.WorldStart"), Key, Entry, GGameIni);
		return CEData::ParseFormKey(Entry);
	}
}

bool ACEGameMode::StartAtReference(const FFormKey& Reference, FString& OutError, TFunction<void()> OnArrived)
{
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(OutError);
	if (!Data) return false;
	FRecordData R;
	FPlacedReference Placed;
	if (!Data->GetDatabase().Read(Reference, R, OutError) || !CEData::DecodeReference(R, Placed))
	{
		OutError = FString::Printf(TEXT("%s isn't a placed reference"), *Reference.ToString());
		return false;
	}
	const FFormKey Cell = Data->GetDatabase().GetReferenceCell(Reference);
	const FFormKey World = Cell.IsNull() ? FFormKey() : Data->GetDatabase().GetCellWorld(Cell);
	const FVector Location = CEWorld::ToUnrealPosition(Placed.Placement.Position);
	const FRotator Facing(0.f, CEWorld::ToUnrealRotation(Placed.Placement.Rotation).Rotator().Yaw, 0.f);
	if (!World.IsNull())
	{
		if (!SwitchToExterior(World, Location, OutError, false)) return false;
		FPendingArrival Arrival;
		Arrival.Location = Location;
		Arrival.Facing = Facing;
		Arrival.Name = Reference.ToString();
		Arrival.Start = FPlatformTime::Seconds();
		Arrival.OnArrived = MoveTemp(OnArrived);
		PendingArrival = MoveTemp(Arrival);
		return true;
	}
	if (Cell.IsNull() || !SwitchToCell(Cell, OutError)) return false;
	PlacePlayers(Location, Facing, false, false);
	if (OnArrived) OnArrived();
	return true;
}

bool ACEGameMode::NewGameFromPrologue()
{
	const FFormKey Quest = WorldStartForm(TEXT("PrologueQuest"));
	const FFormKey Start = WorldStartForm(TEXT("PrologueStart"));
	if (Quest.IsNull() || Start.IsNull()) return false;
	FString Error;
	TWeakObjectPtr<ACEGameMode> Self(this);
	const bool bOk = StartAtReference(Start, Error, [Self, Quest]
	{
		// The quest takes it from here: its scenes and stages (the mirror, character creation, the knock at the door...).
		UCEScriptSubsystem* Scripts = Self.IsValid() ? Self->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		// Before the vault there's no Pip-Boy on the arm: it's taken from the floor of Vault 111 (its pickup clip puts it on).
		if (Self.IsValid())
		{
			for (FConstPlayerControllerIterator It = Self->GetWorld()->GetPlayerControllerIterator(); It; ++It)
			{
				if (ACECharacter* Body = It->IsValid() ? Cast<ACECharacter>((*It)->GetPawn()) : nullptr) Body->SetPipboyHidden(true);
			}
		}
		const bool bStarted = Scripts && Scripts->StartQuest(Quest);
		UE_LOG(LogCommonwealth, Log, TEXT("Prologue: %s %s"), *Quest.ToString(), bStarted ? TEXT("started") : TEXT("didn't start"));
	});
	if (!bOk) UE_LOG(LogCommonwealth, Warning, TEXT("Prologue: can't start at %s: %s"), *Start.ToString(), *Error);
	return bOk;
}

bool ACEGameMode::IsProloguePlaying() const
{
	// From the quests (so a saved game knows too): the prologue's quest runs and the one after it hasn't begun.
	const FFormKey Quest = WorldStartForm(TEXT("PrologueQuest"));
	const FFormKey End = WorldStartForm(TEXT("PrologueEndQuest"));
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FCEQuests* Quests = Scripts ? Scripts->GetQuests() : nullptr;
	if (Quest.IsNull() || !Quests || !Quests->IsRunning(Quest)) return false;
	return End.IsNull() || (!Quests->IsRunning(End) && Quests->GetStage(End) <= 0);
}

APawn* ACEGameMode::SpawnDefaultPawnFor_Implementation(AController* NewPlayer, AActor* StartSpot)
{
	// Joining while the host is still arriving (outside streaming in): where everyone is about to be put (PlacePlayers
	// takes them along). Beside the host now would be the spot it waits at, and their client would load round that.
	if (const FVector* Arriving = StartCenter ? &*StartCenter : PendingArrival ? &PendingArrival->Location : nullptr)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Joining player placed where the host is arriving (%s)"), *Arriving->ToCompactString());
		return SpawnDefaultPawnAtTransform(NewPlayer, FTransform(*Arriving));
	}
	// A player already about (the host's first): the newcomer stands beside or behind them, on the floor, clear of things.
	const ACECharacter* Beside = nullptr;
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It && !Beside; ++It)
	{
		const APlayerController* Other = It->Get();
		if (Other && Other != NewPlayer) Beside = Cast<ACECharacter>(Other->GetPawn());
	}
	if (!Beside || !Beside->GetCapsuleComponent()) return Super::SpawnDefaultPawnFor_Implementation(NewPlayer, StartSpot);
	const float Radius = Beside->GetCapsuleComponent()->GetScaledCapsuleRadius();
	const float HalfHeight = Beside->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const FVector Centre = Beside->GetActorLocation();
	const FRotator Facing(0.0, Beside->GetActorRotation().Yaw, 0.0);
	const FVector Forward = Facing.Vector(), Right = FRotationMatrix(Facing).GetUnitAxis(EAxis::Y);
	const FCollisionShape Capsule = FCollisionShape::MakeCapsule(Radius, HalfHeight);
	FCollisionQueryParams Params(TEXT("JoinSpot"), false, Beside);
	for (const FVector& Offset : { -Forward * 120.0, Right * 120.0, -Right * 120.0, Forward * 120.0, -Forward * 220.0, Right * 220.0, -Right * 220.0 })
	{
		// Within reach of them (no wall between), with a floor under it and room to stand.
		const FVector Spot = Centre + Offset;
		FHitResult Hit;
		if (GetWorld()->SweepSingleByChannel(Hit, Centre, Spot, FQuat::Identity, ECC_Pawn, FCollisionShape::MakeSphere(Radius), Params)) continue;
		if (!GetWorld()->LineTraceSingleByChannel(Hit, Spot, Spot - FVector(0, 0, HalfHeight + 150.0), ECC_Pawn, Params)) continue;
		const FVector Stand = Hit.Location + FVector(0, 0, HalfHeight + 2.0);
		if (GetWorld()->OverlapBlockingTestByChannel(Stand, FQuat::Identity, ECC_Pawn, Capsule, Params)) continue;
		UE_LOG(LogCommonwealth, Log, TEXT("Joining player placed beside %s at %s"), *Beside->GetName(), *Stand.ToString());
		return SpawnDefaultPawnAtTransform(NewPlayer, FTransform(Facing, Stand));
	}
	// Nowhere clear round them: where they stand (the capsules push apart).
	UE_LOG(LogCommonwealth, Log, TEXT("Joining player placed on %s (no clear spot beside)"), *Beside->GetName());
	return SpawnDefaultPawnAtTransform(NewPlayer, FTransform(Facing, Centre + FVector(0, 0, 10.0)));
}

void ACEGameMode::PreLogin(const FString& Options, const FString& Address, const FUniqueNetIdRepl& UniqueId, FString& ErrorMessage)
{
	Super::PreLogin(Options, Address, UniqueId, ErrorMessage);
	if (ErrorMessage.IsEmpty() && GetNumPlayers() > 0 && IsProloguePlaying())
	{
		ErrorMessage = TEXT("The host is still in the prologue. Join once they're out of the cryo pod.");
	}
}

void ACEGameMode::TickPendingLoads()
{
	UCEWorldSubsystem* Subsystem = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	if (!PendingLoadSlot.IsEmpty() && Subsystem->IsGameDataReady())
	{
		const FString Slot = MoveTemp(PendingLoadSlot);
		PendingLoadSlot.Reset();
		BeginLoadedGame(Slot);
	}
	if (!LoadedPlayers.IsEmpty() || !LoadedHostName.IsEmpty()) TickLoadedPlayers();
	if (bAutosavePending && !PendingArrival && !PendingTravel && !StartCenter)
	{
		bAutosavePending = false;
		if (CVarAutosave.GetValueOnGameThread()) SaveGame(TEXT("Autosave"), true);
	}
	if (bPendingPrologue && Subsystem->IsGameDataReady())
	{
		bPendingPrologue = false;
		if (!NewGameFromPrologue()) LoadStartCell(TEXT("Vault111Cryo"));
	}
	if (!PendingStartCell.IsEmpty() && Subsystem->IsGameDataReady())
	{
		const FString Cell = MoveTemp(PendingStartCell);
		PendingStartCell.Reset();
		LoadStartCell(Cell);
	}
	if (StartCenter && (!Exterior || (Exterior->IsLoadedAround(*StartCenter) && Exterior->IsLodReady())))
	{
		StartCenter.Reset();
		if (Exterior)
		{
			FinishStartCell();
			Exterior->ReleaseFocus();
		}
	}
	if (PendingArrival && (!Exterior || (Exterior->IsLoadedAround(PendingArrival->Location) && Exterior->IsLodReady())))
	{
		const FPendingArrival Arrival = *PendingArrival;
		PendingArrival.Reset();
		if (Exterior)
		{
			PlacePlayers(Arrival.Location, Arrival.Facing, false, Arrival.bFree, Arrival.Only.Get());
			Exterior->ReleaseFocus();
			UE_LOG(LogCommonwealth, Log, TEXT("Travelled to %s in %.2f s"), *Arrival.Name, FPlatformTime::Seconds() - Arrival.Start);
		}
		if (Arrival.OnArrived) Arrival.OnArrived();
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->NotifyPlayerTeleport();
	}
	if (!AfterTravel.IsEmpty() && !PendingTravel && !PendingArrival && !StartCenter)
	{
		TArray<TFunction<void()>> Run = MoveTemp(AfterTravel);
		AfterTravel.Reset();
		for (TFunction<void()>& F : Run) F();
	}
	if (PendingTravel && ++PendingTravel->Frames > 2)
	{
		const FPendingTravel Travel = *PendingTravel;
		PendingTravel.Reset();
		// A script's fade (a lift ride down) ends with the journey: the loading screen takes over.
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			if (APlayerCameraManager* Camera = It->IsValid() ? (*It)->PlayerCameraManager : nullptr) Camera->StopCameraFade();
		}
		FString Error;
		if (!TravelThroughDoor(Travel.Door, Travel.Arrival, Error, Travel.Cell, Travel.Who.Get()))
		{
			UE_LOG(LogCommonwealth, Warning, TEXT("Load door: %s"), *Error);
		}
		else
		{
			bAutosavePending = true;
		}
		Subsystem->SetBusy(FString());
		if (const APlayerController* First = GetWorld()->GetFirstPlayerController(); First && !ShotPath.IsEmpty())
		{
			ShotBaseRotation = First->GetControlRotation(); // the door turned the player to face into the new cell
		}
	}
}

void ACEGameMode::LoadStartCell(const FString& CellName)
{
	UCEWorldSubsystem* Subsystem = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = Subsystem->GetGameData(Error);
	if (!Data)
	{
		UE_LOG(LogCommonwealth, Error, TEXT("Cannot load cell '%s': %s"), *CellName, *Error);
		return;
	}

	// -CEWorldSpace=Commonwealth: start outside, at -CEView or the middle of -CEGrid=X,Y (default 0,0).
	FString WorldName;
	const bool bExterior = FParse::Value(FCommandLine::Get(), TEXT("CEWorldSpace="), WorldName);

	// "Plugin.esm:01ABCD" or an editor ID.
	FFormKey Cell;
	FString Plugin, Id;
	if (bExterior)
	{
		const FFormKey World = Data->GetDatabase().FindWorldByEditorId(WorldName);
		FIntPoint Grid(0, 0);
		FString GridText, ViewText;
		if (FParse::Value(FCommandLine::Get(), TEXT("CEGrid="), GridText, false))
		{
			FString X, Y;
			GridText.Split(TEXT(","), &X, &Y);
			Grid = FIntPoint(FCString::Atoi(*X), FCString::Atoi(*Y));
		}
		FVector Center = CEWorld::ToUnrealPosition(FVector3f((Grid.X + 0.5f) * FFormDatabase::CellSize, (Grid.Y + 0.5f) * FFormDatabase::CellSize, 0.f));
		if (FParse::Value(FCommandLine::Get(), TEXT("CEView="), ViewText, false))
		{
			TArray<FString> P;
			ViewText.ParseIntoArray(P, TEXT(","));
			if (P.Num() >= 2)
			{
				Center = CEWorld::ToUnrealPosition(FVector3f(FCString::Atof(*P[0]), FCString::Atof(*P[1]), 0.f));
			}
		}
		if (World.IsNull() || !SwitchToExterior(World, Center, Error, false))
		{
			UE_LOG(LogCommonwealth, Error, TEXT("Worldspace '%s' failed: %s"), *WorldName, World.IsNull() ? TEXT("not found") : *Error);
			return;
		}
		StartCenter = Center; // FinishStartCell once it's in (TickPendingLoads)
		return;
	}
	else
	{
		if (CellName.Split(TEXT(":"), &Plugin, &Id))
		{
			Cell = FFormKey(FName(*Plugin), FParse::HexNumber(*Id) & 0xFFFFFF);
		}
		else
		{
			Cell = Data->GetDatabase().FindCellByEditorId(CellName);
		}
		if (Cell.IsNull())
		{
			UE_LOG(LogCommonwealth, Error, TEXT("No cell '%s'"), *CellName);
			return;
		}
		if (!SwitchToCell(Cell, Error))
		{
			UE_LOG(LogCommonwealth, Error, TEXT("Cell '%s' failed: %s"), *CellName, *Error);
			return;
		}
	}
	FinishStartCell();
}

void ACEGameMode::FinishStartCell()
{
	FVector Location = FVector::ZeroVector;
	FRotator Rotation = FRotator::ZeroRotator;
	bool bHaveView = false;
	if (CellActor)
	{
		bHaveView = CellActor->GetEntryPoint(Location, Rotation);
	}
	else if (Exterior)
	{
		// Outside without a view: stand on the ground in the middle of the start square.
		FString GridText;
		FIntPoint Grid(0, 0);
		if (FParse::Value(FCommandLine::Get(), TEXT("CEGrid="), GridText, false))
		{
			FString X, Y;
			GridText.Split(TEXT(","), &X, &Y);
			Grid = FIntPoint(FCString::Atoi(*X), FCString::Atoi(*Y));
		}
		Location = GroundBelow(CEWorld::ToUnrealPosition(FVector3f((Grid.X + 0.5f) * FFormDatabase::CellSize, (Grid.Y + 0.5f) * FFormDatabase::CellSize, 0.f)));
		bHaveView = true;
	}
	bool bEyes = false; // Location is the eyes (-CEView), not the feet
	// -CEView=X,Y,Z,Yaw[,Pitch]: start somewhere else (game units; Unreal yaw and pitch in degrees), for debugging and screenshots.
	FString View;
	if (FParse::Value(FCommandLine::Get(), TEXT("CEView="), View, false))
	{
		TArray<FString> Parts;
		View.ParseIntoArray(Parts, TEXT(","));
		if (Parts.Num() >= 3)
		{
			Location = CEWorld::ToUnrealPosition(FVector3f(FCString::Atof(*Parts[0]), FCString::Atof(*Parts[1]), FCString::Atof(*Parts[2])));
			Rotation = FRotator(Parts.Num() > 4 ? FCString::Atof(*Parts[4]) : 0.f, Parts.Num() > 3 ? FCString::Atof(*Parts[3]) : 0.f, 0);
			bHaveView = true;
			bEyes = true;
		}
	}
	if (bHaveView)
	{
		// Screenshot and -CEView runs keep a free camera exactly where it was put; otherwise walk.
		// -CEWalk keeps a screenshot run on foot (to check collision).
		FString Unused;
		const bool bFree = !FParse::Param(FCommandLine::Get(), TEXT("CEWalk")) && (bEyes || FParse::Value(FCommandLine::Get(), TEXT("CEShot="), Unused));
		PlacePlayers(Location, Rotation, bEyes, bFree);
	}

	// -CEActivate: use what the start view looks at (as pressing E would), e.g. to screenshot a door opening.
	if (bHaveView && FParse::Param(FCommandLine::Get(), TEXT("CEActivate")))
	{
		APlayerController* First = GetWorld()->GetFirstPlayerController();
		FVector Eyes = Location;
		FRotator Unused;
		if (First && First->GetPawn())
		{
			// The pawn's eyes: the camera's view point is last frame's until it updates (from before the player was placed).
			First->GetPawn()->GetActorEyesViewPoint(Eyes, Unused);
		}
		UE_LOG(LogCommonwealth, Log, TEXT("Activate at start"));
		Activate(First, Eyes, Rotation.Vector());
		if (First)
		{
			Rotation = First->GetControlRotation(); // a load door turns the player to face into the new cell
		}
	}

	if (FParse::Value(FCommandLine::Get(), TEXT("CEShot="), ShotPath))
	{
		double Delay = 10.0; // -CEShotDelay=<seconds>: e.g. a short one to capture the loading screen
		FParse::Value(FCommandLine::Get(), TEXT("CEShotDelay="), Delay);
		ShotTime = FPlatformTime::Seconds() + Delay;
		ShotBaseRotation = Rotation;
		ExposureProbe = FSceneViewExtensions::NewExtension<FCEExposureProbe>();
	}
}

bool ACEGameMode::SwitchToCell(const FFormKey& Cell, FString& OutError)
{
	ACECellActor::ClearStartupLighting(GetWorld());
	if (ReplaceHostArea(Cell))
	{
		if (ACEGameState* State = GetGameState<ACEGameState>()) State->SetCell(Cell);
		return true; // (a friend's place already: the host joins it)
	}
	ACECellActor* NewCell = GetWorld()->SpawnActor<ACECellActor>();
	NewCell->SetAreaSlot(HostSlot);
	if (!NewCell->LoadCell(Cell, OutError))
	{
		NewCell->Destroy();
		return false;
	}
	CellActor = NewCell;
	if (ACEGameState* State = GetGameState<ACEGameState>())
	{
		State->SetCell(Cell); // clients load it too
	}
	return true;
}

bool ACEGameMode::SwitchToExterior(const FFormKey& World, const FVector& Center, FString& OutError, bool bBlocking)
{
	ACECellActor::ClearStartupLighting(GetWorld());
	if (ReplaceHostArea(World))
	{
		if (ACEGameState* State = GetGameState<ACEGameState>()) State->SetExterior(World);
		return true;
	}
	// (Center is measured in the place itself: the slot's origin goes on it.)
	ACEExteriorActor* NewExterior = GetWorld()->SpawnActor<ACEExteriorActor>();
	NewExterior->SetAreaSlot(HostSlot);
	if (!NewExterior->LoadWorld(World, Center + CEWorld::AreaOrigin(HostSlot), OutError, bBlocking))
	{
		NewExterior->Destroy();
		return false;
	}
	Exterior = NewExterior;
	if (ACEGameState* State = GetGameState<ACEGameState>())
	{
		State->SetExterior(World); // clients load the exterior around themselves
	}
	return true;
}

FVector ACEGameMode::GroundBelow(const FVector& Location) const
{
	// Terrain tops out well under 100,000 units.
	const FVector Top(Location.X, Location.Y, 150000.0);
	FHitResult Hit;
	if (GetWorld()->LineTraceSingleByChannel(Hit, Top, FVector(Location.X, Location.Y, -150000.0), ECC_Visibility))
	{
		return Hit.ImpactPoint;
	}
	return Location;
}

bool ACEGameMode::SetDoorOpen(const FFormKey& Door, bool bOpen)
{
	// The interior, or whichever exterior cell has it.
	bool bFound = false;
	for (TActorIterator<ACECellActor> It(GetWorld()); It && !bFound; ++It) bFound = It->SetDoorOpen(Door, bOpen, true);
	if (!bFound)
	{
		return false;
	}
	if (ACEGameState* State = GetGameState<ACEGameState>())
	{
		State->SetDoor(Door, bOpen);
	}
	return true;
}

void ACEGameMode::PlacePlayers(const FVector& Location, const FRotator& Rotation, bool bEyes, bool bFree, APlayerController* Only)
{
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* Controller = It->Get();
		if (!Controller || (Only && Controller != Only))
		{
			continue;
		}
		if (ACECharacter* Character = Cast<ACECharacter>(Controller->GetPawn()))
		{
			Character->SetNoClip(bFree);
			Character->GetCharacterMovement()->StopMovementImmediately();
			if (bEyes)
			{
				Character->PlaceEyesAt(Location);
			}
			else
			{
				Character->PlaceFeetAt(Location);
			}
		}
		else if (APawn* Pawn = Controller->GetPawn())
		{
			Pawn->SetActorLocation(Location, false, nullptr, ETeleportType::TeleportPhysics);
		}
		Controller->SetControlRotation(Rotation);
		Controller->ClientSetRotation(Rotation);
	}
}

bool ACEGameMode::TravelThroughDoor(const FFormKey& DestinationDoor, const FPlacement& Arrival, FString& OutError, const FFormKey& InCell, APlayerController* Who)
{
	// In multiplayer a player's own door takes only them (SPEC "Separate areas"); the host's place stays for friends.
	APlayerController* Only = Who && GetNetMode() != NM_Standalone ? Who : nullptr;
	bHostOnlyTravel = Only != nullptr;
	ON_SCOPE_EXIT { bHostOnlyTravel = false; };
	PendingArrival.Reset();
	UCEWorldSubsystem* Subsystem = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	const TSharedPtr<const FCEGameData> Data = Subsystem->GetGameData(OutError);
	if (!Data)
	{
		return false;
	}
	const FFormDatabase& Database = Data->GetDatabase();
	const FFormKey Cell = InCell.IsNull() ? Database.GetReferenceCell(DestinationDoor) : InCell;
	FRecordData Record;
	FCellInfo Info;
	if (Cell.IsNull() || !Database.Read(Cell, Record, OutError) || !CEData::DecodeCell(Record, Info))
	{
		OutError = FString::Printf(TEXT("no cell for door %s %s"), *DestinationDoor.ToString(), *OutError);
		return false;
	}
	const double Start = FPlatformTime::Seconds();
	if (Info.bInterior ? !SwitchToCell(Cell, OutError)
		: !SwitchToExterior(Database.GetCellWorld(Cell), CEWorld::ToUnrealPosition(Arrival.Position), OutError, false))
	{
		return false;
	}
	const FRotator Facing(0, CEWorld::ToUnrealYaw(Arrival.Rotation.Z), 0);
	const FVector At = CEWorld::ToUnrealPosition(Arrival.Position) + CEWorld::AreaOrigin(HostSlot);
	// Keep each player's no-clip state as it was.
	bool bFree = false;
	if (APlayerController* First = Only ? Only : GetWorld()->GetFirstPlayerController())
	{
		const ACECharacter* Character = Cast<ACECharacter>(First->GetPawn());
		bFree = Character && Character->IsNoClip();
	}
	if (!Info.bInterior)
	{
		// Outside streams in behind the loading screen; hold the players there meanwhile (TickPendingLoads).
		PlacePlayers(At, Facing, false, true, Only);
		PendingArrival = FPendingArrival{ At, Facing, bFree, Info.EditorId.IsEmpty() ? Cell.ToString() : Info.EditorId, Start, nullptr, Only };
		return true;
	}
	PlacePlayers(At, Facing, false, bFree, Only);
	UE_LOG(LogCommonwealth, Log, TEXT("Travelled to %s (%s) in %.2f s"), *Info.EditorId, *Cell.ToString(), FPlatformTime::Seconds() - Start);
	return true;
}

void ACEGameMode::MessageBoxChosen(int32 Id, int32 Button)
{
	TFunction<void(int32)> OnChosen;
	if (MessageBoxes.RemoveAndCopyValue(Id, OnChosen) && OnChosen) OnChosen(Button);
}

static TAutoConsoleVariable<bool> CVarDrinkWater(TEXT("ce.Water.Drink"), true, TEXT("Water in activation reach can be drunk (its WATR XNAM spell on the drinker)."));

void ACEGameMode::Activate(APlayerController* Who, const FVector& Start, const FVector& Direction)
{	// Who activates, to scripts (PlayerRef for the host, a friend their own reference).
	const ACEPlayerController* Activator = Cast<ACEPlayerController>(Who);
	const FFormKey ActivatorRef = Activator ? Activator->MyScriptReference() : UCEScriptSubsystem::PlayerReference();

	if (!CellActor && !Exterior)
	{
		return;
	}
	const double TimingStart = FPlatformTime::Seconds();
	ON_SCOPE_EXIT
	{
		static const IConsoleVariable* Timing = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.UI.MenuTiming"));
		if (Timing && Timing->GetBool()) UE_LOG(LogCommonwealth, Log, TEXT("Menu timing: activation took %.1f ms"), (FPlatformTime::Seconds() - TimingStart) * 1000.0);
	};
	// Using furniture, E gets up.
	if (ACECharacter* User = Who ? Cast<ACECharacter>(Who->GetPawn()) : nullptr; User && User->IsUsingFurniture())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Activate: getting up from furniture"));
		User->LeaveFurniture();
		return;
	}
	// The game's activation reach: about 180 units.
	constexpr float Reach = 180.f * 1.4286f;
	// A body in front: searched (its scripts hear it activated first, as the game's do).
	if (ACEPlayerController* Searcher = Cast<ACEPlayerController>(Who))
	{
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEActivateBody), true, Who->GetPawn());
		ACECharacter* Body = GetWorld()->LineTraceSingleByChannel(Hit, Start, Start + Direction * Reach, ECC_Visibility, Params) ? Cast<ACECharacter>(Hit.GetActor()) : nullptr;
		if (Body && Body->IsDead() && Body != Who->GetPawn())
		{
			UE_LOG(LogCommonwealth, Log, TEXT("Activate: the body of %s"), *Body->GetScriptReference().ToString());
			if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>(); Scripts && !Body->GetActorReference().IsNull())
			{
				Scripts->OnActivated(Body->GetActorReference(), ActivatorRef);
			}
			Searcher->OpenContainer(Body);
			return;
		}
		// Someone alive, looked at (living capsules don't stop the ray): the nearest whose capsule (with a little room
		// for arms and heads outside it) the line of sight passes through before it meets anything solid. Only that
		// close: an NPC standing near what's looked at (a follower beside a mailbox) mustn't take the activation.
		if (!Body || Body->IsDead())
		{
			Body = nullptr;
			const double Limit = Hit.bBlockingHit ? FMath::Min<double>(Reach, Hit.Distance + 15.0) : Reach;
			const FVector End = Start + Direction * Limit;
			double Best = TNumericLimits<double>::Max();
			for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
			{
				if (*It == Who->GetPawn() || It->IsDead() || It->GetActorReference().IsNull()) continue;
				const UCapsuleComponent* Capsule = It->GetCapsuleComponent();
				const double Radius = Capsule->GetScaledCapsuleRadius();
				const double Half = FMath::Max(0.0, double(Capsule->GetScaledCapsuleHalfHeight()) - Radius);
				const FVector Middle = It->GetActorLocation();
				FVector OnRay, OnAxis;
				FMath::SegmentDistToSegmentSafe(Start, End, Middle - FVector(0, 0, Half), Middle + FVector(0, 0, Half), OnRay, OnAxis);
				if (FVector::Dist(OnRay, OnAxis) > Radius + 20.0) continue;
				const double Along = (OnRay - Start) | Direction;
				if (Along <= 0.0 || Along >= Best) continue;
				Best = Along;
				Body = *It;
			}
		}
		if (Body && !Body->IsDead() && Body != Who->GetPawn() && !Body->GetActorReference().IsNull())
		{
			// Sneaking up on someone: their pockets instead.
			if (Searcher->StartPickpocket(Body)) return;
			UE_LOG(LogCommonwealth, Log, TEXT("Activate: talking to %s"), *Body->GetActorReference().ToString());
			if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
			{
				Scripts->OnActivated(Body->GetActorReference(), ActivatorRef);
				Scripts->Greet(Body->GetActorReference(), nullptr);
			}
			return;
		}
	}
	// Something built in a settlement, nearer than anything else in reach: its door swings, its furniture is used.
	if (UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>())
	{
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEActivateBuilt), true, Who ? Who->GetPawn() : nullptr);
		GetWorld()->LineTraceSingleByChannel(Hit, Start, Start + Direction * Reach, ECC_Visibility, Params);
		const FFormKey Built = Ws->ItemAlong(Start, Direction, Reach, &Hit);
		UE_LOG(LogCommonwealth, Verbose, TEXT("Activate: ray hits %s at %.0f cm; built: %s"), Hit.GetActor() ? *Hit.GetActor()->GetName() : TEXT("nothing"),
			Hit.bBlockingHit ? Hit.Distance : -1.f, *Built.ToString());
		if (const FCEWorkshopItem* Item = Built.IsNull() ? nullptr : Ws->GetItems().Find(Built))
		{
			const uint32 Type = Ws->TypeOf(Item->Base);
			UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			// Something dropped, or an item a script put there (a machine's output): picked up.
			if (const int32 Dropped = Scripts && Item->Workbench.IsNull() ? Scripts->GetPickupCount(Built) : 0)
			{
				if (ACECharacter* Taker = Who ? Cast<ACECharacter>(Who->GetPawn()) : nullptr)
				{
					const FFormKey Base = Item->Base;
					Taker->AddItem(Base, Dropped);
					Taker->PlayItemSound(Base, true);
					if (ACEPlayerController* PC = Cast<ACEPlayerController>(Who)) PC->NoteAcquired(Base);
					if (Scripts->GetDroppedCount(Built) > 0 && !Ws->IsScriptPlaced(Built)) Ws->HostRemove(Built);
					else Ws->HostTake(Built);
					UE_LOG(LogCommonwealth, Log, TEXT("Activate: picked up %d of %s (%s)"), Dropped, *Base.ToString(), *Built.ToString());
				}
				return;
			}
			if (Scripts) Scripts->OnActivated(Built, ActivatorRef);
			if (Type == CEData::MakeTag("DOOR"))
			{
				const bool bOpen = !Ws->IsDoorOpen(Built).Get(false);
				if (Ws->SetDoorOpen(Built, bOpen))
				{
					if (ACEGameState* State = GetGameState<ACEGameState>()) State->SetDoor(Built, bOpen);
					UE_LOG(LogCommonwealth, Log, TEXT("Activate: built door %s %s"), *Built.ToString(), bOpen ? TEXT("opened") : TEXT("shut"));
				}
				return;
			}
			if (Type == CEData::MakeTag("FURN"))
			{
				// A weapons or armour workbench: its menu.
				if (ACEPlayerController* Crafter = Cast<ACEPlayerController>(Who); Crafter && Crafter->StartModBench(Built, Item->Base, Ws->ItemPosition(*Item))) return;
				ACECharacter* User = Who ? Cast<ACECharacter>(Who->GetPawn()) : nullptr;
				for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
				{
					if (*It != User && It->GetFurnitureReference() == Built)
					{
						UE_LOG(LogCommonwealth, Log, TEXT("Activate: built %s is in use by %s"), *Built.ToString(), *It->GetScriptReference().ToString());
						return;
					}
				}
				if (User)
				{
					UE_LOG(LogCommonwealth, Log, TEXT("Activate: using built furniture %s"), *Built.ToString());
					User->UseFurniture(Item->Base, Ws->ItemTransform(*Item), Built);
				}
				return;
			}
			if (Type == CEData::MakeTag("TERM"))
			{
				// A terminal built in the settlement (its own menu, and the panels of machines on its power grid).
				UE_LOG(LogCommonwealth, Log, TEXT("Activate: built terminal %s"), *Built.ToString());
				OpenTerminal(Cast<ACEPlayerController>(Who), Built, Item->Base);
				return;
			}
			if (Type == CEData::MakeTag("CONT"))
			{
				UE_LOG(LogCommonwealth, Log, TEXT("Activate: built container %s"), *Built.ToString());
				if (ACEPlayerController* Searcher = Cast<ACEPlayerController>(Who)) Searcher->OpenContainer(Built, Item->Base, Ws->ItemPosition(*Item));
				return;
			}
			UE_LOG(LogCommonwealth, Log, TEXT("Activate: built %s (%s)"), *Built.ToString(), *Item->Base.ToString());
			return;
		}
	}
	const ACECellActor::FActivation Result = CellActor ? CellActor->ActivateAlong(Start, Direction, Reach, Who ? Who->GetPawn() : nullptr)
		: Exterior->ActivateAlong(Start, Direction, Reach, Who ? Who->GetPawn() : nullptr);
	if (Result.Description.IsEmpty())
	{
		// Water in reach (a lake, a puddle, a placed pool): a drink of it, as the game's.
		CEWaterUse::FDrinkable Water;
		if (ACECharacter* Drinker = Who ? Cast<ACECharacter>(Who->GetPawn()) : nullptr;
			Drinker && CVarDrinkWater.GetValueOnGameThread() && CEWaterUse::DrinkableAlong(GetWorld(), Start, Direction, Reach, Drinker, Water))
		{
			CEWaterUse::Drink(*Drinker, Water);
			return;
		}
		UE_LOG(LogCommonwealth, Log, TEXT("Activate: nothing in reach"));
		return;
	}
	// Blocked with its activate text hidden: the player can't use it at all (no OnActivate either), as in the game
	// (MQ101's front door until the doorbell: its alias script would open it to the salesman early).
	if (const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>(); Scripts && !Result.Reference.IsNull() && Scripts->IsActivationHidden(Result.Reference))
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Activate: %s can't be used now (blocked by script, prompt hidden)"), *Result.Reference.ToString());
		return;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Activate: %s"), *Result.Description);
	// A settlement's workbench: workshop mode (the game's own activation of workbenches).
	if (ACEPlayerController* Builder = Cast<ACEPlayerController>(Who); Builder && !Result.Reference.IsNull())
	{
		UCEWorkshopSubsystem* Workshops = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
		const CEWorkshop::FWorkshop* W = Workshops ? Workshops->GetWorkshop(Result.Reference) : nullptr;
		if (W && ACEPlayerController::WorkshopFor(Who->GetPawn(), Result.Reference))
		{
			if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnActivated(Result.Reference, ActivatorRef);
			Builder->ClientEnterWorkshop(FCEFormRef(Result.Reference));
			Builder->ServerWorkshopStockFor(Result.Reference);
			return;
		}
	}
	if (Result.bLocked)
	{
		// Its key opens it (then it's used as if unlocked); otherwise the lock is to be picked.
		ACEPlayerController* PC = Cast<ACEPlayerController>(Who);
		if (PC && PC->TryLocked(Result.Reference)) Activate(Who, Start, Direction);
		return;
	}
	if (!Result.Reference.IsNull())
	{
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
		{
			Scripts->OnActivated(Result.Reference, ActivatorRef);
			// An activator's own sound (ACTI VNAM: switches, buttons, levers), where it stands.
			FString Error;
			const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
			FRecordData RefRecord, BaseRecord;
			FPlacedReference Ref;
			FPlacement At;
			if (Data && Data->GetDatabase().Read(Result.Reference, RefRecord, Error) && CEData::DecodeReference(RefRecord, Ref)
				&& Data->GetDatabase().Read(Ref.Base, BaseRecord, Error) && BaseRecord.Type == CEData::MakeTag("ACTI") && Scripts->FindReference(Result.Reference, At))
			{
				const FFormKey Sound = BaseRecord.GetFormKey(CEData::MakeTag("VNAM"));
				const FVector Where = Scripts->ToUnrealAt(Result.Reference, At.Position);
				if (ACEGameState* State = GetGameState<ACEGameState>(); State && !Sound.IsNull()) State->PlaySoundForAll(Sound, &Where, nullptr);
			}
		}
	}
	if (!Result.PickupBase.IsNull())
	{
		// Taken: into the taker's inventory, and gone from the world (to scripts, a disabled reference).
		if (ACECharacter* User = Who ? Cast<ACECharacter>(Who->GetPawn()) : nullptr)
		{
			User->AddItem(Result.PickupBase, Result.PickupCount);
			User->PlayItemSound(Result.PickupBase, true);
			if (ACEPlayerController* Taker = Cast<ACEPlayerController>(Who)) Taker->NoteAcquired(Result.PickupBase);
			// Someone else's: stolen (a crime if someone who cares sees it).
			{
				FString OwnError;
				const TSharedPtr<const FCEGameData> OwnData = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(OwnError);
				CECrime::FOwnership Own;
				FItemRecordInfo Info;
				if (OwnData && CECrime::IsStealing(GetWorld(), *OwnData, Result.Reference, &Own))
				{
					User->NoteStolen(Result.PickupBase, Own.Owner, Result.PickupCount);
					if (!User->CommitCrime(ECrimeType::Steal, Own.Owner, nullptr, CEWorld::ReadItem(*OwnData, Result.PickupBase, Info) ? Info.Value * Result.PickupCount : 0))
					{
						User->RewardTheft(Result.PickupBase, Result.PickupCount, false); // Slick Fingers
					}
				}
			}
			if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->SetEnabled(Result.Reference, false);
			FString Error;
			const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
			const FString Name = Data ? CEInterface::WithoutTags(Data->GetDisplayName(Result.PickupBase)) : FString();
			if (ACEPlayerController* PC = Cast<ACEPlayerController>(Who); PC && !Name.IsEmpty())
			{
				PC->ClientNotification(Result.PickupCount > 1 ? FString::Printf(TEXT("%s (%d) added"), *Name, Result.PickupCount) : FString::Printf(TEXT("%s added"), *Name));
			}
		}
	}
	if (!Result.ContainerBase.IsNull())
	{
		if (ACEPlayerController* Searcher = Cast<ACEPlayerController>(Who)) Searcher->OpenContainer(Result.Reference, Result.ContainerBase, Result.ContainerLocation);
	}
	if (!Result.TerminalBase.IsNull())
	{
		OpenTerminal(Cast<ACEPlayerController>(Who), Result.Reference, Result.TerminalBase);
	}
	if (!Result.FurnitureBase.IsNull())
	{
		// A power armour frame: stepped into.
		if (ACEPlayerController* Wearer = Cast<ACEPlayerController>(Who); Wearer && Wearer->EnterPowerArmor(Result.Reference, Result.FurnitureBase)) return;
		if (ACEPlayerController* Crafter = Cast<ACEPlayerController>(Who); Crafter && Crafter->StartModBench(Result.Reference, Result.FurnitureBase, Result.FurnitureTransform.GetLocation())) return;
		ACECharacter* User = Who ? Cast<ACECharacter>(Who->GetPawn()) : nullptr;
		const ACECharacter* Taken = nullptr;
		for (TActorIterator<ACECharacter> It(GetWorld()); It && !Result.Reference.IsNull() && !Taken; ++It)
		{
			if (*It != User && It->GetFurnitureReference() == Result.Reference) Taken = *It;
		}
		if (Taken)
		{
			UE_LOG(LogCommonwealth, Log, TEXT("Activate: %s is in use by %s"), *Result.Reference.ToString(), *Taken->GetScriptReference().ToString());
		}
		else if (User) User->UseFurniture(Result.FurnitureBase, Result.FurnitureTransform, Result.Reference);
	}
	if (!Result.Toggled.IsNull())
	{
		if (ACEGameState* State = GetGameState<ACEGameState>())
		{
			State->SetDoor(Result.Toggled, Result.bNowOpen);
		}
	}
	if (Result.bTeleport)
	{
		// A friend's door takes only them, now (nothing for the host to wait on: no loading screen here).
		if (Who && !Who->IsLocalController())
		{
			FriendTravels.Add(FPendingTravel{ Result.TeleportDoor, Result.Arrival, 0, FFormKey(), Who });
			return;
		}
		PendingTravel = FPendingTravel{ Result.TeleportDoor, Result.Arrival, 0, FFormKey(), Who };
		GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->SetBusy(TEXT("Travelling"));
	}
}

FString ACEGameMode::CenterOnCell(const FString& CellName)
{
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	if (!Data)
	{
		return Error;
	}
	FString Plugin, Id;
	const FFormKey Cell = CellName.Split(TEXT(":"), &Plugin, &Id) ? FFormKey(FName(*Plugin), FParse::HexNumber(*Id) & 0xFFFFFF)
		: Data->GetDatabase().FindCellByEditorId(CellName);
	if (Cell.IsNull())
	{
		return FString::Printf(TEXT("No cell '%s'"), *CellName);
	}
	const FFormKey World = Data->GetDatabase().GetCellWorld(Cell);
	if (!World.IsNull())
	{
		FIntPoint Grid;
		return Data->GetDatabase().GetCellGrid(Cell, Grid) ? CenterOnWorld(World.ToString(), Grid.X, Grid.Y) : TEXT("Exterior cell without a grid square");
	}
	if (!SwitchToCell(Cell, Error))
	{
		return FString::Printf(TEXT("Cell '%s' failed: %s"), *CellName, *Error);
	}
	FVector Location = FVector::ZeroVector;
	FRotator Rotation = FRotator::ZeroRotator;
	CellActor->GetEntryPoint(Location, Rotation);
	PlacePlayers(Location, Rotation, false, false);
	return FString::Printf(TEXT("Moved to %s"), *Cell.ToString());
}

FString ACEGameMode::CenterOnWorld(const FString& WorldName, int32 X, int32 Y)
{
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	if (!Data)
	{
		return Error;
	}
	FString Plugin, Id;
	const FFormKey World = WorldName.Split(TEXT(":"), &Plugin, &Id) ? FFormKey(FName(*Plugin), FParse::HexNumber(*Id) & 0xFFFFFF)
		: Data->GetDatabase().FindWorldByEditorId(WorldName);
	if (World.IsNull())
	{
		return FString::Printf(TEXT("No worldspace '%s'"), *WorldName);
	}
	const FVector Center = CEWorld::ToUnrealPosition(FVector3f((X + 0.5f) * FFormDatabase::CellSize, (Y + 0.5f) * FFormDatabase::CellSize, 0.f));
	if (!SwitchToExterior(World, Center, Error))
	{
		return FString::Printf(TEXT("Worldspace '%s' failed: %s"), *WorldName, *Error);
	}
	const FVector Ground = GroundBelow(Center);
	PlacePlayers(Ground, FRotator::ZeroRotator, false, false);
	return FString::Printf(TEXT("Moved to %s (%d, %d), ground at %s"), *World.ToString(), X, Y, *Ground.ToCompactString());
}

void ACEGameMode::TickScript()
{
	// Once per process: a map change (hosting a game) makes a new game mode, which carries on with the steps left.
	static bool bParsedOnce = false;
	static TArray<TPair<double, FString>> Remaining;
	if (!bScriptParsed)
	{
		bScriptParsed = true;
		if (bParsedOnce)
		{
			Script = MoveTemp(Remaining);
		}
	}
	if (!bParsedOnce)
	{
		bParsedOnce = true;
		FString Text;
		if (FParse::Value(FCommandLine::Get(), TEXT("CERun="), Text, false))
		{
			TArray<FString> Steps;
			Text.ParseIntoArray(Steps, TEXT("|"));
			for (const FString& Step : Steps)
			{
				FString At, Command;
				if (Step.Split(TEXT(":"), &At, &Command))
				{
					Script.Emplace(FCString::Atod(*At), Command);
				}
			}
		}
	}
	APlayerController* Controller = GetWorld()->GetFirstPlayerController();
	while (Script.Num() > 0 && Controller && ScriptClock >= Script[0].Key)
	{
		// "waitstage <quest> <stage>": holds the rest until the quest has done that stage (or 10 minutes have passed),
		// then runs it at the same spacing from then on (test runs whose loading and frame rates vary).
		if (Script[0].Value.StartsWith(TEXT("waitstage ")))
		{
			TArray<FString> Parts;
			Script[0].Value.ParseIntoArrayWS(Parts);
			UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			const FFormKey Quest = Scripts && Parts.Num() >= 3 ? Scripts->FindQuest(Parts[1]) : FFormKey();
			const bool bDone = !Scripts || !Scripts->GetQuests() || Quest.IsNull() || Scripts->GetQuests()->IsStageDone(Quest, FCString::Atoi(*Parts[2]))
				|| ScriptClock - Script[0].Key > 600.0;
			if (!bDone) break;
			const double Late = ScriptClock - Script[0].Key;
			UE_LOG(LogCommonwealth, Log, TEXT("Script: %s (after %.1f s)"), *Script[0].Value, Late);
			Script.RemoveAt(0);
			for (TPair<double, FString>& Step : Script) Step.Key += Late;
			Remaining = Script;
			continue;
		}
		UE_LOG(LogCommonwealth, Log, TEXT("Script: %s"), *Script[0].Value);
		const FString Command = Script[0].Value;
		Script.RemoveAt(0);
		Remaining = Script; // what's left, should this command change the map
		Controller->ConsoleCommand(Command);
	}
}

void ACEGameMode::TickScreenshot()
{
	if (ShotPath.IsEmpty())
	{
		return;
	}
	if (FPlatformTime::Seconds() < ShotTime)
	{
		// Time frames during the settle period (after the first view, to skip loading hitches).
		if (ShotIndex > 0 || bShotPending)
		{
			ShotFrameSeconds += FApp::GetDeltaTime();
			ShotGpuMs += FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles());
			++ShotFrames;
		}
		return;
	}
	// Wait for first-run shader compilation so materials aren't placeholders.
	if (GShaderCompilingManager && GShaderCompilingManager->IsCompiling())
	{
		ShotTime = FPlatformTime::Seconds() + 5.0;
		UE_LOG(LogCommonwealth, Log, TEXT("Screenshot waiting for %d shader jobs"), GShaderCompilingManager->GetNumRemainingJobs());
		return;
	}
	// Four views from the entry point (ahead, right, behind, left), then quit.
	if (bShotPending)
	{
		bShotPending = false;
		if (++ShotIndex >= 4)
		{
			FPlatformMisc::RequestExit(false, TEXT("CEShot"));
			return;
		}
		if (APlayerController* Controller = GetWorld()->GetFirstPlayerController())
		{
			float Turn = 90.f; // -CEShotTurn=0: the same view four times (to see what changes over time)
			FParse::Value(FCommandLine::Get(), TEXT("CEShotTurn="), Turn);
			Controller->SetControlRotation(ShotBaseRotation + FRotator(0, Turn * ShotIndex, 0));
		}
		ShotTime = FPlatformTime::Seconds() + 3.0; // let Lumen settle on the new view
		return;
	}
	const FString Path = FPaths::GetPath(ShotPath) / FString::Printf(TEXT("%s_%d.png"), *FPaths::GetBaseFilename(ShotPath), ShotIndex);
	FScreenshotRequest::RequestScreenshot(Path, FParse::Param(FCommandLine::Get(), TEXT("CEShotUI")), false); // -CEShotUI: include the UI (loading screen, HUD)
	UE_LOG(LogCommonwealth, Log, TEXT("Screenshot requested: %s (frame %.1f ms, GPU %.1f ms over %d frames; exposure %.2f, average luminance %.4f)"), *Path,
		ShotFrames ? 1000.0 * ShotFrameSeconds / ShotFrames : 0.0, ShotFrames ? ShotGpuMs / ShotFrames : 0.0, ShotFrames,
		ExposureProbe ? ExposureProbe->Exposure : 0.f, ExposureProbe ? ExposureProbe->Luminance : 0.f);
	if (const APlayerController* Controller = GetWorld()->GetFirstPlayerController())
	{
		if (const ACECharacter* Body = Cast<ACECharacter>(Controller->GetPawn()))
		{
			const FVector Feet = Body->GetActorLocation() - FVector(0, 0, Body->GetSimpleCollisionHalfHeight());
			UE_LOG(LogCommonwealth, Log, TEXT("Player feet at %s (game units %s), %s"), *Feet.ToString(),
				*FVector(CEWorld::ToGamePosition(Feet)).ToString(), Body->IsNoClip() ? TEXT("no-clip") : *Body->GetCharacterMovement()->GetMovementName());
			if (FParse::Param(FCommandLine::Get(), TEXT("CEWalk")))
			{
				// Collision check: sweep the player's capsule out in eight directions and report what stops it.
				FString Hits;
				const FCollisionShape Capsule = FCollisionShape::MakeCapsule(Body->GetSimpleCollisionRadius(), Body->GetSimpleCollisionHalfHeight());
				FCollisionQueryParams Params(SCENE_QUERY_STAT(CEWalkProbe), false, Body);
				const FVector Start = Body->GetActorLocation() + FVector(0, 0, 10);
				for (int32 d = 0; d < 8; ++d)
				{
					const FVector Dir = FRotator(0, d * 45.f, 0).Vector();
					FHitResult Hit;
					const bool bHit = GetWorld()->SweepSingleByChannel(Hit, Start, Start + Dir * 2000.f, FQuat::Identity, ECC_Pawn, Capsule, Params);
					Hits += FString::Printf(TEXT(" %d:%s"), d * 45, bHit ? *FString::Printf(TEXT("%.0f"), Hit.Distance) : TEXT("open"));
				}
				UE_LOG(LogCommonwealth, Log, TEXT("Walk probe (cm to first block, by yaw):%s"), *Hits);
			}
		}
	}
	ShotFrameSeconds = ShotGpuMs = 0;
	ShotFrames = 0;
	bShotPending = true;
	ShotTime = FPlatformTime::Seconds() + 2.0;
}

uint32 ACEGameMode::GetOrCreateConnection(ACEPlayerController* Controller)
{
	if (const uint32* Existing = Connections.Find(Controller))
	{
		return *Existing;
	}
	const uint32 Connection = NextConnection++;
	Connections.Add(Controller, Connection);
	Server->OnConnected(Connection);
	return Connection;
}

ACEPlayerController* ACEGameMode::FindController(uint32 Connection) const
{
	for (const TPair<TWeakObjectPtr<ACEPlayerController>, uint32>& Pair : Connections)
	{
		if (Pair.Value == Connection)
		{
			return Pair.Key.Get();
		}
	}
	return nullptr;
}

void ACEGameMode::ReceiveFrame(ACEPlayerController* From, const TArray<uint8>& Frame)
{
	if (!Server || !From)
	{
		return;
	}
	const uint32 Connection = GetOrCreateConnection(From);
	TArray<uint8> Message;
	if (Assemblers.FindOrAdd(Connection).Add(Frame, Message))
	{
		Server->OnMessage(Connection, Message);
	}
}

void ACEGameMode::Logout(AController* Exiting)
{
	if (ACEPlayerController* Controller = Cast<ACEPlayerController>(Exiting))
	{
		if (const uint32* Connection = Connections.Find(Controller))
		{
			Server->OnDisconnected(*Connection);
			Assemblers.Remove(*Connection);
			Connections.Remove(Controller);
		}
	}
	Super::Logout(Exiting);
}

void ACEGameMode::Tick(float DeltaSeconds)
{
	if (GetWorld()->IsPaused()) PausedSeconds += FMath::Min(FApp::GetDeltaTime(), 0.1);
	ScriptClock = GetWorld()->GetTimeSeconds() + PausedSeconds;
	Super::Tick(DeltaSeconds);
	if (bFrontEnd && !CellActor && !Exterior)
	{
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			ACECharacter* Body = It->Get() ? Cast<ACECharacter>(It->Get()->GetPawn()) : nullptr;
			if (Body && !Body->IsNoClip()) Body->SetNoClip(true);
		}
	}
	// -CEQuitAfter=<seconds>: timed runs for diagnostics (e.g. streaming with ce.Debug.AutoFly).
	static const double QuitAfter = [] { double Seconds = 0; FParse::Value(FCommandLine::Get(), TEXT("CEQuitAfter="), Seconds); return Seconds; }();
	if (QuitAfter > 0 && ScriptClock > QuitAfter)
	{
		if (const APlayerController* Controller = GetWorld()->GetFirstPlayerController(); Controller && Controller->GetPawn())
		{
			UE_LOG(LogCommonwealth, Log, TEXT("Quit: pawn at %s"), *Controller->GetPawn()->GetActorLocation().ToString());
		}
		FPlatformMisc::RequestExit(false, TEXT("CEQuitAfter"));
	}
	TickPendingLoads();
	TickAreas();
	TickActors();
	TickReinforcements();
	TickScreenshot();
	TickScript();
	TickMapMarkers();
	// Let go of what's no longer drawn (it throttles itself), when not mid-journey.
	// Not while cells are still streaming in either: a texture the old place used and a cell being built wants again
	// would go before that cell's meshes hold it (the wasteland drew white rocks and ground on leaving the vault).
	if (!PendingTravel && !PendingArrival && (CellActor || Exterior) && !(Exterior && Exterior->IsStreaming() && !CVarTrimWhileStreaming.GetValueOnGameThread()))
	{
		if (UCEAssetCache* Cache = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetAssetCache()) Cache->Trim(GetWorld());
	}
	if (!Server)
	{
		return;
	}

	Server->Flush();

	const double Now = FPlatformTime::Seconds();
	for (int32 i = PendingKicks.Num() - 1; i >= 0; --i)
	{
		if (Now >= PendingKicks[i].Value)
		{
			if (ACEPlayerController* Controller = PendingKicks[i].Key.Get(); Controller && GameSession)
			{
				GameSession->KickPlayer(Controller, FText::FromString(TEXT("Rejected by server")));
			}
			PendingKicks.RemoveAt(i);
		}
	}

	if (!NetTest.IsEmpty())
	{
		TickNetTest();
	}
}

namespace
{
	/** Where scripts have put a reference, if they have. */
	TOptional<FVector3f> MovedPosition(const UCEScriptSubsystem* Scripts, const FFormKey& Reference)
	{
		FPlacement Moved;
		return Scripts && Scripts->GetMovedPlacement(Reference, Moved) ? TOptional<FVector3f>(Moved.Position) : TOptional<FVector3f>();
	}

	/** Where an actor's record puts it (false: made by a script, or its plugin is gone). */
	bool HomePlacement(const FFormDatabase& Db, const FFormKey& Reference, FPlacement& Out)
	{
		FString Error;
		FRecordData Record;
		FPlacedReference Placed;
		if (Db.GetReferenceCell(Reference).IsNull() || !Db.Read(Reference, Record, Error) || Record.Type != CEData::MakeTag("ACHR") || !CEData::DecodeReference(Record, Placed)) return false;
		Out = Placed.Placement;
		return true;
	}

	/** The cell a placement is in, given its space (an interior, a worldspace or a cell of one); null if none. */
	FFormKey CellOf(const FFormDatabase& Db, const FFormKey& Space, const FVector3f& Position)
	{
		const FFormDatabase::FLocation* Form = Db.Find(Space);
		if (!Form) return FFormKey();
		const FFormKey World = Form->Type == CEData::MakeTag("WRLD") ? Space : Db.GetCellWorld(Space);
		return World.IsNull() ? Space : Db.FindExteriorCell(World, CEPlacedActors::GridOf(Position));
	}

	/** Can a player get to a cell? Outside, or indoors with a load door (holding cells have none). Reads the interior's references. */
	bool IsReachable(const FFormDatabase& Db, const FFormKey& Cell)
	{
		if (Cell.IsNull()) return false;
		if (!Db.GetCellWorld(Cell).IsNull()) return true;
		FString Error;
		for (const FFormKey& Reference : Db.GetCellReferences(Cell))
		{
			const FFormDatabase::FLocation* Form = Db.Find(Reference);
			if (!Form || Form->bDeleted || Form->Type != CEData::MakeTag("REFR")) continue;
			FRecordData Record;
			FPlacedReference Placed;
			if (Db.Read(Reference, Record, Error) && CEData::DecodeReference(Record, Placed) && Placed.bHasTeleport && !Placed.bDeleted) return true;
		}
		return false;
	}
}

FFormKey ACEGameMode::CellUnder(const FVector& At) const
{
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	if (!Data) return FFormKey();
	const FFormDatabase& Db = Data->GetDatabase();
	const int32 Slot = CEWorld::AreaSlotAt(At);
	for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It)
	{
		if (It->GetAreaSlot() == Slot && !It->GetWorldSpace().IsNull()) return Db.FindExteriorCell(It->GetWorldSpace(), ACEExteriorActor::GridAt(At));
	}
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (It->GetAreaSlot() == Slot && Db.GetCellWorld(It->GetCell()).IsNull()) return It->GetCell();
	}
	return FFormKey();
}

FFormKey ACEGameMode::CellStoodIn(const FFormKey& Reference, const ACECharacter& Body) const
{
	FString Error;
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	if (!Data) return FFormKey();
	const FFormDatabase& Db = Data->GetDatabase();
	const CEPlacedActors::FReturning* Leaving = Returning.Find(Reference);
	// (Someone dismissed is noted where they're going, not where they are.)
	const FFormKey In = Leaving ? Leaving->StoodIn : Scripts ? Scripts->GetMovedCells().FindRef(Reference) : FFormKey();
	if (!In.IsNull() && Db.GetCellWorld(In).IsNull()) return In;
	const FVector At = Body.GetActorLocation();
	const CEPlacedActors::FStanding* Stood = PlacedStandings.Find(Reference);
	if (Stood && !Stood->World.IsNull() && (Leaving || !CEPlacedActors::WasMoved(Stood->Feet, CEWorld::ToGamePosition(At)))) return Db.FindExteriorCell(Stood->World, ACEExteriorActor::GridAt(At));
	return CellUnder(At);
}

bool ACEGameMode::IsStranded(const FFormKey& Reference, const ACECharacter& Body, const TSet<FFormKey>& LoadedCells) const
{
	FString Error;
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	if (!Scripts || !Data) return false;
	const FFormDatabase& Db = Data->GetDatabase();
	const FVector At = Body.GetActorLocation();
	const CEPlacedActors::FReturning* Leaving = Returning.Find(Reference);
	const CEPlacedActors::FStanding* Stood = PlacedStandings.Find(Reference);
	FFormKey Interior, StoodWorld = Stood ? Stood->World : FFormKey();
	if (Leaving)
	{
		const FFormKey World = Db.GetCellWorld(Leaving->StoodIn);
		if (World.IsNull()) Interior = Leaving->StoodIn;
		else if (StoodWorld.IsNull()) StoodWorld = World;
	}
	else
	{
		// A script sent it on since it last stood there: it's where it was sent already.
		if (!Stood || CEPlacedActors::WasMoved(Stood->Feet, CEWorld::ToGamePosition(At))) return false;
		if (const FFormKey* Noted = Scripts->GetMovedCells().Find(Reference); Noted && Db.GetCellWorld(*Noted).IsNull()) return false;
	}
	FFormKey WorldHere;
	const int32 Slot = CEWorld::AreaSlotAt(At);
	for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) if (It->GetAreaSlot() == Slot && !It->GetWorldSpace().IsNull()) WorldHere = It->GetWorldSpace();
	const FFormKey Under = WorldHere.IsNull() ? FFormKey() : Db.FindExteriorCell(WorldHere, ACEExteriorActor::GridAt(At));
	return CEPlacedActors::IsStranded(Interior, LoadedCells.Contains(Interior), StoodWorld, WorldHere, Under.IsNull() || LoadedCells.Contains(Under),
		CEPlacedActors::GoesWithGround(Body.GetCharacterMovement()->MovementMode == MOVE_Flying, Body.IsDead(),
			Leaving || Scripts->IsPlayerTeammate(Reference)));
}

void ACEGameMode::PlaceHere(const FFormKey& Reference, const ACECharacter& Body)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FPlacement Here, Was;
	const FFormKey Cell = CellStoodIn(Reference, Body);
	if (!Scripts || Cell.IsNull() || !Scripts->GetReferencePlacement(Reference, Here)) return;
	Here.Scale = Scripts->GetMovedPlacement(Reference, Was) ? Was.Scale : Body.PlacedScale;
	Scripts->SetMovedPlacement(Reference, Here);
	Scripts->NoteMovedIntoCell(Reference, Cell);
}

void ACEGameMode::TickFollowing()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
	if (!Scripts || !Data) return;
	const FFormDatabase& Db = Data->GetDatabase();
	for (const TPair<FFormKey, TWeakObjectPtr<ACECharacter>>& Pair : PlacedCharacters)
	{
		const ACECharacter* Body = Pair.Value.Get();
		if (!Body || Following.Contains(Pair.Key) || !Scripts->IsPlayerTeammate(Pair.Key)) continue;
		CEPlacedActors::FFollowing& Joined = Following.Add(Pair.Key);
		Joined.bKnown = true;
		FPlacement Before;
		if (Scripts->GetMovedPlacement(Pair.Key, Before))
		{
			Joined.Before = Before;
			Joined.BeforeCell = CellOf(Db, CEPlacedActors::SpaceOf(Scripts->GetMovedCells().FindRef(Pair.Key), Db.GetCellWorld(CellStoodIn(Pair.Key, *Body)),
				Db.GetReferenceCell(Pair.Key)), Before.Position);
		}
		// Back before they had gone: they're here, not where they were going.
		if (Returning.Contains(Pair.Key))
		{
			PlaceHere(Pair.Key, *Body);
			Returning.Remove(Pair.Key);
		}
	}
	for (auto It = Following.CreateIterator(); It; ++It)
	{
		const FFormKey Reference = It->Key;
		CEPlacedActors::FFollowing& Was = It->Value;
		const TOptional<FVector3f> Now = MovedPosition(Scripts, Reference);
		if (Scripts->IsPlayerTeammate(Reference))
		{
			Was.Last = Now;
			continue;
		}
		if (!Scripts->IsActorDead(Reference))
		{
			const ACECharacter* Body = PlacedCharacters.FindRef(Reference).Get();
			FPlacement Home;
			const FFormKey HomeCell = HomePlacement(Db, Reference, Home) ? CellOf(Db, Db.GetReferenceCell(Reference), Home.Position) : FFormKey();
			CEPlacedActors::EDismissed Then = CEPlacedActors::AfterDismissal(Was, Now, true, true);
			// (Whether they can be got to means reading the cells: only if it matters.)
			if (Then != CEPlacedActors::EDismissed::Leave) Then = CEPlacedActors::AfterDismissal(Was, Now, IsReachable(Db, Was.BeforeCell), IsReachable(Db, HomeCell));
			bool bGoes = true;
			if (Then == CEPlacedActors::EDismissed::Before || Then == CEPlacedActors::EDismissed::Home)
			{
				const bool bBefore = Then == CEPlacedActors::EDismissed::Before;
				FPlacement To = bBefore ? *Was.Before : Home, Stale;
				const FFormKey ToCell = bBefore ? Was.BeforeCell : HomeCell;
				if (Scripts->GetMovedPlacement(Reference, Stale)) To.Scale = Stale.Scale;
				// (Only where they start next time: anyone here walks on from where they are. Noted now, so a save has it.)
				if (Body) Returning.Add(Reference, { To.Position, ToCell, CellStoodIn(Reference, *Body) });
				Scripts->SetMovedPlacement(Reference, To);
				Scripts->NoteMovedIntoCell(Reference, ToCell);
				UE_LOG(LogCommonwealth, Log, TEXT("Actors: %s was dismissed: %s, cell %s at game (%.0f %.0f %.0f), once out of sight"), *Reference.ToString(),
					bBefore ? TEXT("back where a script had them") : TEXT("home"), *ToCell.ToString(), To.Position.X, To.Position.Y, To.Position.Z);
			}
			else if (Then == CEPlacedActors::EDismissed::Stay)
			{
				if (Body) PlaceHere(Reference, *Body);
				bGoes = false;
				const FVector3f Stays = MovedPosition(Scripts, Reference).Get(FVector3f::ZeroVector);
				UE_LOG(LogCommonwealth, Log, TEXT("Actors: %s was dismissed: stays at game (%.0f %.0f %.0f), as nobody can get to its home cell %s"), *Reference.ToString(),
					Stays.X, Stays.Y, Stays.Z, *HomeCell.ToString());
			}
			else if (!Body && !Now.IsSet()) bGoes = IsReachable(Db, HomeCell); // (where it's remembered, if home's no use)
			if (FCESavedCharacter* Memory = Body || !bGoes ? nullptr : RememberedNpcs.Find(Reference)) Memory->bKeepPlace = false;
		}
		It.RemoveCurrent();
	}
	for (auto It = Returning.CreateIterator(); It; ++It)
	{
		const ACECharacter* Body = PlacedCharacters.FindRef(It->Key).Get();
		const TOptional<FVector3f> Now = MovedPosition(Scripts, It->Key);
		const bool bSent = !CEPlacedActors::IsSamePlace(It->Value.To, Now) || Scripts->GetMovedCells().FindRef(It->Key) != It->Value.ToCell;
		if (Body && !bSent && !Body->IsDead()) continue;
		if (Body && !bSent) PlaceHere(It->Key, *Body); // it died before it had gone: its body is here
		It.RemoveCurrent();
	}
}

void ACEGameMode::TickActors()
{
	static TAutoConsoleVariable<int32> CVarActors(TEXT("ce.World.Actors"), 64,
		TEXT("Placed actors (NPCs) to spawn from the loaded cells, nearest the players first (0: none)."));
	const double Now = FPlatformTime::Seconds();
	if (Now < NextActorSync) return;
	NextActorSync = Now + 0.5;
	UCEWorldSubsystem* WorldData = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	if (!WorldData || !WorldData->IsGameDataReady()) return;

	// What the loaded cells place, nearest a player first, up to the limit.
	struct FWanted { const FCellRenderList::FActor* Actor; double Distance; FFormKey Cell; FVector Origin; };
	TArray<FWanted> Wanted;
	TArray<FVector> Players;
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		if (const APawn* Pawn = It->Get() ? It->Get()->GetPawn() : nullptr) Players.Add(Pawn->GetActorLocation());
	}
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	TickFollowing();
	TSet<FFormKey> LoadedCells;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) LoadedCells.Add(It->GetCell());
	// The worldspaces laid out now, and the cell under a point of one (null where it has none).
	FString DataError;
	const TSharedPtr<const FCEGameData> GameData = WorldData->GetGameData(DataError);
	if (!GameData) return;
	const FFormDatabase& Db = GameData->GetDatabase();
	TArray<const ACEExteriorActor*> Outsides;
	for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) if (!It->GetWorldSpace().IsNull()) Outsides.Add(*It);
	auto OutsideAt = [&Outsides](const FVector& At) -> const ACEExteriorActor*
	{
		const int32 Slot = CEWorld::AreaSlotAt(At);
		const ACEExteriorActor* const* Found = Outsides.FindByPredicate([Slot](const ACEExteriorActor* E) { return E->GetAreaSlot() == Slot; });
		return Found ? *Found : nullptr;
	};
	auto IsGroundLoaded = [&](const ACEExteriorActor& Outside, const FVector& At)
	{
		const FFormKey Under = Db.FindExteriorCell(Outside.GetWorldSpace(), ACEExteriorActor::GridAt(At));
		return Under.IsNull() || LoadedCells.Contains(Under);
	};
	// Where someone with no character belongs, and the spot (in no area's slot yet) unless that's home.
	auto PlaceToBe = [&](const FFormKey& Reference, FVector& OutAt)
	{
		const TOptional<FVector3f> Moved = MovedPosition(Scripts, Reference);
		const FCESavedCharacter* Memory = RememberedNpcs.Find(Reference);
		const CEPlacedActors::EPlace Place = CEPlacedActors::PlaceOf(Memory && Memory->bKeepPlace, Memory ? Memory->MovedWas : TOptional<FVector3f>(), Moved);
		if (Place == CEPlacedActors::EPlace::Remembered) OutAt = Memory->Location;
		else if (Place == CEPlacedActors::EPlace::Scripted) OutAt = CEWorld::ToUnrealPosition(*Moved);
		return Place;
	};
	// The laid out worldspace with that spot loaded, if it's the one they're in.
	auto GroundFor = [&](const FFormKey& Reference, const FVector& At) -> const ACEExteriorActor*
	{
		for (const ACEExteriorActor* Outside : Outsides)
		{
			// (Whether it's loaded first: that's cheap, and false for nearly everyone.)
			if (Outside->IsLoadedAround(At + CEWorld::AreaOrigin(Outside->GetAreaSlot())) && Db.GetCellWorld(Scripts->CurrentCellOf(Reference)) == Outside->GetWorldSpace()) return Outside;
		}
		return nullptr;
	};
	// Sent into an interior by a script. (Someone back in a home cell outside is noted there the same way.)
	auto IsSentIndoors = [&](const FFormKey& Reference)
	{
		const FFormKey* Cell = Scripts ? Scripts->GetMovedCells().Find(Reference) : nullptr;
		return Cell && Db.GetCellWorld(*Cell).IsNull() && !Returning.Contains(Reference); // (dismissed: not gone yet)
	};
	// The living waiting where a save or the limit left them, and the ground there isn't loaded or coming: home, as anyone.
	if (Scripts && !Waiting.IsEmpty())
	{
		static const IConsoleVariable* RadiusVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Exterior.Radius"));
		static const IConsoleVariable* FriendVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Exterior.FriendRadius"));
		const int32 Radius = RadiusVar ? RadiusVar->GetInt() : 2, FriendRadius = FMath::Min(Radius, FriendVar ? FriendVar->GetInt() : 2);
		// (A loaded save's players are put where they were only once it's in round there.)
		const bool bArrived = !PendingArrival && !PendingTravel && !StartCenter && !LoadedPlayers.Contains(TEXT("\x01host"));
		for (auto It = Waiting.CreateIterator(); It; ++It)
		{
			FCESavedCharacter* Memory = RememberedNpcs.Find(*It);
			if (Memory && Memory->bKeepPlace && !Scripts->IsActorDead(*It))
			{
				const FFormKey Cell = Scripts->CurrentCellOf(*It), World = Db.GetCellWorld(Cell);
				const FIntPoint Square = ACEExteriorActor::GridAt(Memory->Location);
				const FFormKey Under = World.IsNull() ? Cell : Db.FindExteriorCell(World, Square);
				TArray<CEPlacedActors::FViewer> Viewers;
				for (FConstPlayerControllerIterator Player = GetWorld()->GetPlayerControllerIterator(); Player && !World.IsNull(); ++Player)
				{
					const APawn* Pawn = Player->Get() ? Player->Get()->GetPawn() : nullptr;
					const ACEExteriorActor* Outside = Pawn ? OutsideAt(Pawn->GetActorLocation()) : nullptr;
					if (Outside && Outside->GetWorldSpace() == World) Viewers.Add({ ACEExteriorActor::GridAt(Pawn->GetActorLocation()), Player->Get()->IsLocalController() ? Radius : FriendRadius });
				}
				if (CEPlacedActors::KeepsWaiting(bArrived, !Under.IsNull() && LoadedCells.Contains(Under), Viewers, Square)) continue;
				Memory->bKeepPlace = false;
				UE_LOG(LogCommonwealth, Log, TEXT("Actors: %s isn't waited for where it was (the ground there isn't loaded): back to its place"), *It->ToString());
			}
			It.RemoveCurrent();
		}
	}
	// Actors scripts moved into a loaded cell from elsewhere (the spouse into the Kellogg memory).
	TArray<FCellRenderList::FActor> Arrived;
	TArray<FVector> ArrivedOrigins; // (each one's area: CEWorld::AreaOrigin)
	if (Scripts)
	{
		FString Error;
		const TSharedPtr<const FCEGameData> Data = WorldData->GetGameData(Error);
		for (const TPair<FFormKey, FFormKey>& Moved : Scripts->GetMovedCells())
		{
			if (UCEScriptSubsystem::IsPlayerReference(Moved.Key) || !LoadedCells.Contains(Moved.Value) || !Data) continue;
			if (Data->GetDatabase().GetReferenceCell(Moved.Key) == Moved.Value) continue; // home: placed as usual
			// (Noted back in its home cell outside, and somewhere else again since: listed there, below.)
			if (const FFormKey World = Db.GetCellWorld(Moved.Value); !World.IsNull())
			{
				FVector There = FVector::ZeroVector;
				PlaceToBe(Moved.Key, There);
				if (Db.FindExteriorCell(World, ACEExteriorActor::GridAt(There)) != Moved.Value) continue;
				// (Once the ground there is all in, as below: a corpse is limp from the start, and dropped through.)
				if (!PlacedCharacters.FindRef(Moved.Key).IsValid() && !GroundFor(Moved.Key, There)) continue;
			}
			FRecordData Record;
			FCellRenderList::FActor Actor;
			if (!Data->GetDatabase().Read(Moved.Key, Record, Error) || Record.Type != CEData::MakeTag("ACHR") || !Scripts->GetMovedPlacement(Moved.Key, Actor.Placement)) continue;
			Actor.Reference = Moved.Key;
			Actor.Base = Record.GetFormKey(CEData::MakeTag("NAME"));
			Arrived.Add(Actor);
			ArrivedOrigins.Add(WorldData->GetCellOrigin(Moved.Value));
		}
	}
	// Actors scripts created (PlaceAtMe of an NPC: ambushes, spawned creatures, mods' companions), where they were put,
	// when a player is within 200 m of them.
	if (Scripts)
	{
		TArray<FFormKey> Worlds;
		for (const ACEExteriorActor* Outside : Outsides) Worlds.AddUnique(Outside->GetWorldSpace());
		for (const TPair<FFormKey, FFormKey>& Created : Scripts->GetCreatedActors())
		{
			FCellRenderList::FActor Actor;
			if (!Scripts->GetMovedPlacement(Created.Key, Actor.Placement)) continue;
			// The cell its character is in, noted while that's loaded.
			FFormKey Cell;
			const ACECharacter* Body = PlacedCharacters.FindRef(Created.Key).Get();
			if (Body)
			{
				const TOptional<FVector3f> Moved = Actor.Placement.Position;
				CEPlacedActors::FMadeHere* Noted = MadeHere.Find(Created.Key);
				if (!Noted || !CEPlacedActors::IsSamePlace(Noted->Moved, Moved))
				{
					CEPlacedActors::FMadeHere Here;
					Here.Cell = CellUnder(Body->GetActorLocation());
					Here.Moved = Moved;
					Noted = &MadeHere.Add(Created.Key, Here);
				}
				Cell = Noted->Cell;
			}
			const FVector Origin = Scripts->GetReferenceOrigin(Created.Key);
			FVector At = CEWorld::ToUnrealPosition(Actor.Placement.Position) + Origin;
			// (Or where it fell, or was as the game was saved.)
			if (FVector There = FVector::ZeroVector; !Body && PlaceToBe(Created.Key, There) == CEPlacedActors::EPlace::Remembered) At = There + Origin;
			bool bNear = false;
			for (const FVector& P : Players) bNear |= FVector::DistSquared(P, At) < FMath::Square(20000.0);
			if (!bNear) continue;
			// (In a place that isn't loaded: not here, for all its numbers may match.)
			if (!Body) Cell = Scripts->CurrentCellOf(Created.Key);
			if (!CEPlacedActors::IsSpaceLoaded(Cell, Db.GetCellWorld(Cell), LoadedCells, Worlds)) continue;
			// Outside, once there's ground there: 200 m is further than cells load, and they fell through.
			const bool bIndoors = !Cell.IsNull() && Db.GetCellWorld(Cell).IsNull();
			if (const ACEExteriorActor* Outside = Body || bIndoors ? nullptr : OutsideAt(At); Outside && !Outside->IsLoadedAround(At)) continue;
			Actor.Reference = Created.Key;
			Actor.Base = Created.Value;
			Arrived.Add(Actor);
			ArrivedOrigins.Add(Origin);
		}
	}
	// Things scripts placed that aren't actors (furniture, props, flags): drawn by the workshop, near a player.
	if (UCEWorkshopSubsystem* Ws = Scripts ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr)
	{
		TArray<FCEWorkshopItem> Placed;
		// In a loaded interior, or out in a loaded worldspace near a player.
		TSet<FFormKey> Spaces = LoadedCells;
		FString Error;
		if (const TSharedPtr<const FCEGameData> Data = WorldData->GetGameData(Error))
		{
			for (const FFormKey& Cell : LoadedCells) if (const FFormKey World = Data->GetDatabase().GetCellWorld(Cell); !World.IsNull()) Spaces.Add(World);
		}
		for (const UCEScriptSubsystem::FCreatedObject& O : Scripts->GetCreatedObjects())
		{
			if (!Spaces.Contains(O.Space)) continue;
			const FVector At = Scripts->ToUnrealAt(O.Reference, O.Placement.Position);
			bool bNear = false;
			for (const FVector& P : Players) bNear |= FVector::DistSquared(P, At) < FMath::Square(20000.0);
			if (bNear) { FCEWorkshopItem& I = Placed.Add_GetRef({ O.Reference, O.Base, FFormKey(), O.Placement }); I.Space = O.Space; }
		}
		Ws->HostSyncScriptPlaced(Placed);
	}
	// Actors built in settlements (turrets): placed like the rest, where the workshop has them.
	TMap<FFormKey, FPlacement> Built;
	if (UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>())
	{
		for (const TPair<FFormKey, FCEWorkshopItem>& Item : Ws->GetItems())
		{
			if (!Ws->IsActorBase(Item.Value.Base)) continue;
			FCellRenderList::FActor& Actor = Arrived.AddDefaulted_GetRef();
			Actor.Reference = Item.Key;
			Actor.Base = Item.Value.Base;
			Actor.Placement = Item.Value.Placement;
			ArrivedOrigins.Add(Ws->OriginOf(Item.Value)); // (where the settlement's place is laid out)
			Built.Add(Item.Key, Item.Value.Placement);
		}
	}
	// Moved in workshop mode since it was placed: there now.
	for (const TPair<FFormKey, FPlacement>& B : Built)
	{
		ACECharacter* Character = PlacedCharacters.FindRef(B.Key).Get();
		const FPlacement* Was = BuiltActorPlacements.Find(B.Key);
		if (Character && Was && !Was->Position.Equals(B.Value.Position, 0.5f))
		{
			FTransform Place = CEWorld::ToUnrealTransform(B.Value);
			UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
			if (const FCEWorkshopItem* I = Ws ? Ws->GetItems().Find(B.Key) : nullptr) Place.AddToTranslation(Ws->OriginOf(*I));
			Character->SetActorRotation(FRotator(0.0, Place.Rotator().Yaw - 90.0, 0.0));
			Character->PlaceFeetAt(Place.GetLocation());
		}
		BuiltActorPlacements.Add(B.Key, B.Value);
	}
	{
		TSet<FFormKey> Listed, Created;
		for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) for (const FCellRenderList::FActor& Actor : It->GetPlacedActors())
		{
			if (CEPlacedActors::IsListedBy(It->GetCell(), Scripts ? Scripts->GetMovedCells().FindRef(Actor.Reference) : FFormKey())) Listed.Add(Actor.Reference);
		}
		for (const FCellRenderList::FActor& Actor : Arrived) Listed.Add(Actor.Reference);
		if (Scripts) for (const TPair<FFormKey, FFormKey>& C : Scripts->GetCreatedActors()) Created.Add(C.Key);
		static const FName Runtime(TEXT("<runtime>"));
		// Those out here whose own cells have unloaded: still here while the ground they stand on is. (A companion
		// vanished beside the player, four cells from its home.)
		for (const TPair<FFormKey, TWeakObjectPtr<ACECharacter>>& Pair : PlacedCharacters)
		{
			const ACECharacter* Body = Pair.Value.Get();
			const CEPlacedActors::FStanding* Stood = PlacedStandings.Find(Pair.Key);
			if (!Body || Listed.Contains(Pair.Key)) continue;
			if (Pair.Key.Plugin == Runtime && !Created.Contains(Pair.Key)) continue; // deleted, or scrapped
			const FVector At = Body->GetActorLocation();
			const CEPlacedActors::FReturning* Leaving = Returning.Find(Pair.Key);
			if (Leaving && !Leaving->StoodIn.IsNull() && Db.GetCellWorld(Leaving->StoodIn).IsNull())
			{
				if (!LoadedCells.Contains(Leaving->StoodIn)) continue; // dismissed indoors: here while that is
			}
			else
			{
				if (!Stood || IsSentIndoors(Pair.Key)) continue;
				const ACEExteriorActor* Outside = OutsideAt(At);
				if (!Outside || !CEPlacedActors::StaysOutside(Stood->World, Outside->GetWorldSpace(), IsGroundLoaded(*Outside, At))) continue;
			}
			FCellRenderList::FActor& Actor = Arrived.AddDefaulted_GetRef();
			Actor.Reference = Pair.Key;
			Actor.Placement.Position = CEWorld::ToGamePosition(At);
			ArrivedOrigins.Add(CEWorld::AreaOrigin(CEWorld::AreaSlotAt(At)));
			Listed.Add(Pair.Key);
		}
		// Those with no character who belong somewhere other than home, once the ground there is loaded: corpses, a
		// loaded save's characters, those a script moved, companions left behind. (Listed by home too: Consider has them.)
		auto ListAway = [&](const FFormKey& Reference)
		{
			FVector At = FVector::ZeroVector;
			if (Reference.Plugin == Runtime || PlaceToBe(Reference, At) == CEPlacedActors::EPlace::Home) return;
			const ACEExteriorActor* Outside = GroundFor(Reference, At);
			if (!Outside || Listed.Contains(Reference) || PlacedCharacters.FindRef(Reference).IsValid() || IsSentIndoors(Reference) || Scripts->IsDisabled(Reference)) return;
			// (Its base is read only if it's spawned.)
			FCellRenderList::FActor& Actor = Arrived.AddDefaulted_GetRef();
			Actor.Reference = Reference;
			Actor.Placement.Position = CEWorld::ToGamePosition(At);
			ArrivedOrigins.Add(CEWorld::AreaOrigin(Outside->GetAreaSlot()));
			Listed.Add(Reference);
		};
		if (Scripts && Outsides.Num())
		{
			for (const TPair<FFormKey, FCESavedCharacter>& Pair : RememberedNpcs) ListAway(Pair.Key);
			// (Those never met too: moved out of a cell that hasn't been loaded. The odd look regardless is for one taking
			// another's place in the same half second.)
			const bool bAnyway = Now >= NextMovedLook;
			if (bAnyway) NextMovedLook = Now + 10.0;
			Scripts->GetMovedActors(MovedActors, MovedCount, bAnyway);
			for (const FFormKey& Reference : MovedActors) ListAway(Reference);
		}
	}
	TSet<FFormKey> Considered; // (one place each, whoever lists them)
	auto Consider = [&](const FCellRenderList::FActor& Actor, const FFormKey& Cell, FVector Origin)
	{
		if (Considered.Contains(Actor.Reference)) return;
		// Disabled (from the start, or by a script since), or moved elsewhere by a script: not here.
		if (Scripts ? Scripts->IsDisabled(Actor.Reference) : Actor.bStartsDisabled) return;
		if (Scripts && !Cell.IsNull() && !CEPlacedActors::IsListedBy(Cell, Scripts->GetMovedCells().FindRef(Actor.Reference))) return;
		FVector At = CEWorld::ToUnrealPosition(Actor.Placement.Position) + Origin;
		const ACECharacter* Body = PlacedCharacters.FindRef(Actor.Reference).Get();
		if (Body)
		{
			At = Body->GetActorLocation();
			// Its place is gone, though what lists it is loaded: let go of, to be where it belongs next time. (Its ground
			// unloaded, or everyone went through a door into the home of someone still outside.)
			// Not what's built in a settlement: that's listed wherever everyone is, and would only be built again there.
			if (!Built.Contains(Actor.Reference) && IsStranded(Actor.Reference, *Body, LoadedCells)) return;
		}
		else if (FVector There = FVector::ZeroVector; Scripts)
		{
			const CEPlacedActors::EPlace Place = PlaceToBe(Actor.Reference, There);
			if (Cell.IsNull())
			{
				if (Place == CEPlacedActors::EPlace::Remembered) At = There + Origin;
			}
			else if (Place != CEPlacedActors::EPlace::Home)
			{
				// Its own cell is here, but it belongs elsewhere: there, once that's loaded (it fell through the missing
				// ground). In its own cell or its own interior, that's now.
				const FFormKey HomeWorld = Db.GetCellWorld(Cell), World = Db.GetCellWorld(Scripts->CurrentCellOf(Actor.Reference));
				const bool bHere = World == HomeWorld && (World.IsNull() || Db.FindExteriorCell(World, ACEExteriorActor::GridAt(There)) == Cell);
				const ACEExteriorActor* Outside = bHere ? nullptr : GroundFor(Actor.Reference, There);
				if (bHere && !World.IsNull() && Scripts->IsActorDead(Actor.Reference) && !GroundFor(Actor.Reference, There)) return; // (a corpse: not before its ground)
				if (CEPlacedActors::Show(Place, true, bHere || Outside) == CEPlacedActors::EShown::Nowhere) return;
				if (Outside) Origin = CEWorld::AreaOrigin(Outside->GetAreaSlot());
				At = There + Origin;
			}
		}
		double Nearest = Players.IsEmpty() ? 0.0 : TNumericLimits<double>::Max();
		for (const FVector& P : Players) Nearest = FMath::Min(Nearest, FVector::DistSquared(P, At));
		Considered.Add(Actor.Reference);
		Wanted.Add({ &Actor, CEPlacedActors::Rank(Nearest, Body != nullptr), Cell, Origin });
	};
	for (int32 i = 0; i < Arrived.Num(); ++i) Consider(Arrived[i], FFormKey(), ArrivedOrigins.IsValidIndex(i) ? ArrivedOrigins[i] : FVector::ZeroVector);
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const FCellRenderList::FActor& Actor : It->GetPlacedActors())
		{
			Consider(Actor, It->GetCell(), It->GetOrigin());
		}
	}
	Wanted.Sort([](const FWanted& A, const FWanted& B) { return A.Distance < B.Distance; });
	const int32 Limit = FMath::Min(Wanted.Num(), FMath::Max(0, CVarActors.GetValueOnGameThread()));
	TSet<FFormKey> Keep, Crowded;
	for (int32 i = Limit; i < Wanted.Num(); ++i) Crowded.Add(Wanted[i].Actor->Reference);
	Wanted.SetNum(Limit);

	int32 Spawned = 0;
	for (const FWanted& W : Wanted)
	{
		Keep.Add(W.Actor->Reference);
		if (const TWeakObjectPtr<ACECharacter>* Have = PlacedCharacters.Find(W.Actor->Reference); Have && Have->IsValid()) continue;
		if (Spawned >= 8) continue; // a few a tick: each builds a body and a behaviour
		FCellRenderList::FActor Actor = *W.Actor;
		if (Actor.Base.IsNull())
		{
			// Listed for where it is, not by its cell: the rest from its record.
			FRecordData Record;
			FPlacedReference Placed;
			if (!Db.Read(Actor.Reference, Record, DataError) || Record.Type != CEData::MakeTag("ACHR") || !CEData::DecodeReference(Record, Placed)) continue;
			Actor.Base = Placed.Base;
			Placed.Placement.Position = Actor.Placement.Position;
			Actor.Placement = Placed.Placement;
		}
		FVector There = FVector::ZeroVector;
		const bool bRemembered = PlaceToBe(Actor.Reference, There) == CEPlacedActors::EPlace::Remembered;
		// Feet at the placement, facing its heading (the game's actors face +Y: a quarter turn from the transform).
		// Where a script last put it (MoveTo while it wasn't built, or before its cell reloaded), else its editor spot.
		FPlacement Where = Actor.Placement;
		if (Scripts) Scripts->GetMovedPlacement(Actor.Reference, Where);
		if (bRemembered) Where.Position = CEWorld::ToGamePosition(There); // (from the start: a corpse goes limp where it's spawned)
		FTransform Place = CEWorld::ToUnrealTransform(Where);
		Place.AddToTranslation(W.Origin);
		const FRotator Facing(0.0, Place.Rotator().Yaw - 90.0, 0.0);
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.bDeferConstruction = true;
		ACECharacter* Character = GetWorld()->SpawnActor<ACECharacter>(DefaultPawnClass ? *DefaultPawnClass : ACECharacter::StaticClass(),
			Place.GetLocation(), Facing, Params);
		if (!Character) continue;
		LevelNpc(*Character, Actor.Base, Actor.Reference, W.Cell);
		Character->InitAsNpc(Actor.Base, Actor.Reference);
		Character->PlacedScale = Actor.Placement.Scale;
		Character->SetOnPlayerSide(Built.Contains(Actor.Reference));
		Character->FinishSpawning(FTransform(Facing, Place.GetLocation()));
		Character->PlaceFeetAt(Place.GetLocation());
		if (UCEScriptSubsystem* Events = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Events->NotifyCreatedActorLoaded(Actor.Reference, true);
		// Placed as a corpse, lying as the reference saved it (XRGD); or killed since (it stays dead).
		const bool bKilled = !Actor.bStartsDead && Scripts && Scripts->IsActorDead(Actor.Reference);
		if (Actor.bStartsDead || bKilled)
		{
			if (Actor.bStartsDead) Character->SetCorpsePose(Actor.Placement, Actor.RagdollPose);
			Character->StartDead();
			UE_LOG(LogCommonwealth, Log, TEXT("Actor %s %s (%d saved ragdoll entries)"), *Actor.Reference.ToString(), bKilled ? TEXT("was killed") : TEXT("starts dead"),
				Actor.RagdollPose.Num());
		}
		PlacedCharacters.Add(Actor.Reference, Character);
		// Reinforcements arrive fighting.
		if (TWeakObjectPtr<ACECharacter> Foe; ReinforcementTargets.RemoveAndCopyValue(Actor.Reference, Foe) && Foe.IsValid() && !Character->IsDead())
		{
			Reinforced.Add(Character);
			Character->StartCombatWith(Foe.Get());
		}
		// Effect shaders scripts started on it before it was here (OnLoad can run first).
		if (const UCEScriptSubsystem* ShaderScripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
		{
			for (const TPair<FFormKey, float>& Shader : ShaderScripts->GetEffectShaders(Actor.Reference)) Character->PlayEffectShader(Shader.Key, Shader.Value);
			for (const TPair<FFormKey, float>& Art : ShaderScripts->GetArtObjects(Actor.Reference)) Character->PlayArtObject(Art.Key, Art.Value);
		}
		// Been here before (a loaded save, or its cell unloaded since): where it was, what it carried, how hurt.
		FCESavedCharacter Saved;
		if (RememberedNpcs.RemoveAndCopyValue(Actor.Reference, Saved))
		{
			Saved.bKeepPlace = bRemembered; // (not if a script has moved it since)
			Character->RestoreFrom(Saved);
		}
		Waiting.Remove(Actor.Reference);
		UE_LOG(LogCommonwealth, Verbose, TEXT("Actor %s (base %s) at game (%.0f %.0f %.0f)"), *Actor.Reference.ToString(), *Actor.Base.ToString(),
			Actor.Placement.Position.X, Actor.Placement.Position.Y, Actor.Placement.Position.Z);
		++Spawned;
	}
	// Where they stand outside, while there's ground under them.
	for (const TPair<FFormKey, TWeakObjectPtr<ACECharacter>>& Pair : PlacedCharacters)
	{
		const ACECharacter* Body = Pair.Value.Get();
		if (!Body || !Keep.Contains(Pair.Key)) continue;
		const FVector At = Body->GetActorLocation();
		const ACEExteriorActor* Outside = IsSentIndoors(Pair.Key) ? nullptr : OutsideAt(At);
		if (!Outside) PlacedStandings.Remove(Pair.Key);
		else if (IsGroundLoaded(*Outside, At))
		{
			CEPlacedActors::FStanding& Stood = PlacedStandings.FindOrAdd(Pair.Key);
			Stood.World = Outside->GetWorldSpace();
			Stood.Feet = CEWorld::ToGamePosition(Body->GetFeetToKeep());
			Stood.Rotation = FVector3f(0.f, 0.f, FMath::DegreesToRadians(90.f + float(Body->GetActorRotation().Yaw)));
		}
	}
	for (auto It = PlacedCharacters.CreateIterator(); It; ++It)
	{
		if (Keep.Contains(It->Key) && It->Value.IsValid()) continue;
		CEPlacedActors::FStanding Stood;
		PlacedStandings.RemoveAndCopyValue(It->Key, Stood);
		if (ACECharacter* Gone = It->Value.Get())
		{
			// Remembered as it is (a looted corpse stays looted); the living go back to their places.
			FCESavedCharacter& Memory = RememberedNpcs.Add(It->Key);
			Gone->SaveTo(Memory);
			const bool bTeammate = Scripts && Scripts->IsPlayerTeammate(It->Key), bCrowded = Crowded.Contains(It->Key) && !Returning.Contains(It->Key);
			// Where it last stood, not where it has fallen to since the ground went. (Sent indoors, or after the player to
			// ground not loaded yet, it's where it was sent: noted already.)
			const bool bStood = !Stood.World.IsNull() && !IsSentIndoors(It->Key) && !CEPlacedActors::WasMoved(Stood.Feet, CEWorld::ToGamePosition(Gone->GetFeetToKeep()));
			if (bStood) Memory.Location = CEWorld::ToUnrealPosition(Stood.Feet);
			// (A companion waits where it was; as a placement, which its quest's script can still change.)
			if (bStood && bTeammate && !Gone->IsDead())
			{
				FPlacement Where;
				if (!Scripts->GetMovedPlacement(It->Key, Where)) Where.Scale = Gone->PlacedScale;
				Where.Position = Stood.Feet;
				Where.Rotation = Stood.Rotation;
				Scripts->SetReferencePlacement(It->Key, Where);
				if (CEPlacedActors::FFollowing* Followed = Following.Find(It->Key)) Followed->Last = Where.Position;
				UE_LOG(LogCommonwealth, Log, TEXT("Actors: companion %s left at game (%.0f %.0f %.0f)"), *It->Key.ToString(), Where.Position.X, Where.Position.Y, Where.Position.Z);
			}
			Memory.bKeepPlace = CEPlacedActors::KeepsPlace(Gone->IsDead(), bCrowded);
			Memory.MovedWas = MovedPosition(Scripts, It->Key);
			if (bCrowded && !Gone->IsDead()) Waiting.Add(It->Key);
			Gone->Destroy();
			if (UCEScriptSubsystem* Events = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Events->NotifyCreatedActorLoaded(It->Key, false);
		}
		Returning.Remove(It->Key);
		MadeHere.Remove(It->Key);
		It.RemoveCurrent();
	}
	if (Spawned) UE_LOG(LogCommonwealth, Log, TEXT("Actors: %d spawned, %d placed in all"), Spawned, PlacedCharacters.Num());
}

void ACEGameMode::TickNetTest()
{
	auto Finish = [this](bool bPass, const FString& Detail)
	{
		UE_LOG(LogCommonwealth, Display, TEXT("%s %s"), bPass ? TEXT("CE_NETTEST_SERVER_PASS") : TEXT("CE_NETTEST_SERVER_FAIL"), *Detail);
		NetTest.Reset();
		FPlatformMisc::RequestExitWithStatus(false, bPass ? 0 : 1);
	};

	if (FPlatformTime::Seconds() - NetTestStart > (NetTest.EndsWith(TEXT("roam")) || NetTest.EndsWith(TEXT("areas")) || NetTest.EndsWith(TEXT("build")) ? 660.0 : NetTest.EndsWith(TEXT("weather")) ? 450.0 : 90.0)) // (outdoors loads for minutes)
	{
		Finish(false, TEXT("timed out"));
		return;
	}

	if (NetTest == TEXT("server"))
	{
		// Pass once the remote player (2) has joined, changed the quest stage and left,
		// and the host's own client mirror shows that change credited to player 2.
		bNetTestSawRemoteJoin |= Server->NumJoined() >= 2;
		const CESim::FFieldKey Key = CENet::TestQuestStage();
		const ACEPlayerController* HostController = nullptr;
		for (const TPair<TWeakObjectPtr<ACEPlayerController>, uint32>& Pair : Connections)
		{
			if (Pair.Key.IsValid() && Pair.Key->IsLocalController())
			{
				HostController = Pair.Key.Get();
			}
		}
		const CESim::FSimClient* HostMirror = HostController ? HostController->GetSimClient() : nullptr;
		if (bNetTestSawRemoteJoin && Server->NumJoined() == 1 && HostMirror
			&& HostMirror->GetValue(Key).Get(-1) == 20 && HostMirror->GetLastChangedBy(Key) == 2)
		{
			Finish(true, TEXT("host mirror shows stage 20 by player 2 after the remote client left"));
		}
	}
	else if (NetTest == TEXT("server_door"))
	{
		// Once the remote player has joined, open the first vault door (Vault111Cryo 001977); pass when
		// that player has seen it open (they leave) and the door is still open here.
		const FFormKey Door(TEXT("Fallout4.esm"), 0x001977);
		if (!bNetTestWorldSet && CellActor)
		{
			// Before anyone joins: an item taken (disabled) and an object animated, as scripts would.
			bNetTestWorldSet = true;
			UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			FFormKey Taken, Moving;
			FString Sequence;
			for (const FCellRenderList::FItem& Item : CellActor->GetPlacedItems())
			{
				if (Item.Reference == Door) continue;
				if (Taken.IsNull() && !Item.bStartsDisabled && !CellActor->HasAnimated(Item.Reference) && Scripts && !Scripts->IsDisabled(Item.Reference)) Taken = Item.Reference;
				if (Moving.IsNull() && CellActor->HasAnimated(Item.Reference))
				{
					const TArray<FString> Names = CellActor->GetAnimationNames(Item.Reference);
					if (Names.Num()) { Moving = Item.Reference; Names[0].Split(TEXT(" ("), &Sequence, nullptr); }
				}
			}
			if (Scripts && !Taken.IsNull()) Scripts->SetEnabled(Taken, false);
			const bool bPlayed = !Moving.IsNull() && CellActor->PlayAnimation(Moving, Sequence);
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: disabled %s, played %s on %s: %s"), *Taken.ToString(), *Sequence, *Moving.ToString(), bPlayed ? TEXT("yes") : TEXT("no"));
		}
		if (!bNetTestSawRemoteJoin && Server->NumJoined() >= 2)
		{
			bNetTestSawRemoteJoin = true;
			NetTestDoorTime = FPlatformTime::Seconds() + 1.0;
		}
		if (NetTestDoorTime > 0 && FPlatformTime::Seconds() > NetTestDoorTime)
		{
			NetTestDoorTime = 0;
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: opening %s"), *Door.ToString());
			if (!SetDoorOpen(Door, true))
			{
				Finish(false, TEXT("no door to open (is -CECell=Vault111Cryo set?)"));
				return;
			}
		}
		if (bNetTestSawRemoteJoin && NetTestDoorTime == 0 && Server->NumJoined() == 1)
		{
			Finish(CellActor && CellActor->IsDoorOpen(Door).Get(false), TEXT("remote player joined and left; door open on the host"));
		}
	}
	else if (NetTest == TEXT("server_prop"))
	{
		// Once the remote player has joined (and has the cell), break a vault chair (Vault111Cryo 0B0F3B); pass when
		// that player has seen it broken (they leave) and the host draws it broken too.
		const FFormKey Chair(TEXT("Fallout4.esm"), 0x0B0F3B);
		UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this);
		if (!bNetTestSawRemoteJoin && Server->NumJoined() >= 2)
		{
			bNetTestSawRemoteJoin = true;
			NetTestDoorTime = FPlatformTime::Seconds() + 5.0;
		}
		if (NetTestDoorTime > 0 && FPlatformTime::Seconds() > NetTestDoorTime)
		{
			NetTestDoorTime = 0;
			const bool bBroke = Breaking && Breaking->DamageProp(Chair, 10000.f, FVector::ZeroVector, FVector(0, 0, -1));
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: breaking %s: %s"), *Chair.ToString(), bBroke ? TEXT("yes") : TEXT("no"));
			if (!bBroke)
			{
				Finish(false, TEXT("chair not breakable (is -CECell=Vault111Cryo set?)"));
				return;
			}
		}
		if (bNetTestSawRemoteJoin && NetTestDoorTime == 0 && Server->NumJoined() == 1)
		{
			Finish(Breaking && Breaking->GetShownPropStage(Chair) == 2, TEXT("remote player joined and left; chair broken on the host"));
		}
	}
	else if (NetTest == TEXT("server_areas"))
	{
		// Separate areas: the host stays in the vault; the friend is sent alone to another interior (a slot of its
		// own). Pass when the friend stood there, the host still saw only the vault, and the friend's place unloaded
		// once they left.
		ACECharacter* Friend = nullptr;
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			if (It->Get() && !It->Get()->IsLocalController()) Friend = Cast<ACECharacter>(It->Get()->GetPawn());
		}
		const double Now = FPlatformTime::Seconds();
		if (Server->NumJoined() >= 2 && Friend && CellActor)
		{
			if (!bNetTestSawRemoteJoin) { bNetTestSawRemoteJoin = true; NetTestRoamAt = Now + 5.0; }
			const FNetworkPredictionData_Server_Character* Moves = Friend->GetCharacterMovement()->HasPredictionData_Server()
				? Friend->GetCharacterMovement()->GetPredictionData_Server_Character() : nullptr;
			const bool bMoving = Moves && Moves->ServerTimeStampLastServerMove > 0 && GetWorld()->GetTimeSeconds() - Moves->ServerTimeStampLastServerMove < 1.0;
			if (!bMoving) NetTestRoamAt = FMath::Max(NetTestRoamAt, Now + (NetTestRoamStep == 0 ? 5.0 : 8.0));
			if (NetTestRoamStep == 0 && Now > NetTestRoamAt)
			{
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: %s"), *SendFriendToCell(TEXT("ConcordSpeakeasy")));
				NetTestRoamStep = 1;
				NetTestRoamAt = Now + 8.0;
			}
			else if (NetTestRoamStep == 1 && Now > NetTestRoamAt)
			{
				const int32 FriendSlot = CEWorld::AreaSlotAt(Friend->GetActorLocation());
				const FHostArea* Theirs = OtherAreas.FindByPredicate([&](const FHostArea& A) { return A.Slot == FriendSlot; });
				const bool bStanding = Friend->GetCharacterMovement()->IsMovingOnGround() && FMath::Abs(Friend->GetVelocity().Z) < 50.0;
				const bool bTheirsHidden = Theirs && Theirs->Cell.IsValid() && Theirs->Cell->IsHidden() && !Theirs->Cell->IsViewed();
				const bool bHostHome = CellActor->IsViewed(); // (still the vault, seen)
				bNetTestRoamOk = FriendSlot != HostSlot && Theirs && bStanding && bTheirsHidden && bHostHome && !CellActor->IsHidden();
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: friend in slot %d (host %d), %s, their place %s; host's place %s"), FriendSlot, HostSlot,
					bStanding ? TEXT("standing") : TEXT("not standing"), bTheirsHidden ? TEXT("hidden here") : TEXT("shown here!"), CellActor->IsHidden() ? TEXT("hidden!") : TEXT("shown"));
				NetTestRoamStep = 2;
				NetTestRoamAt = Now + 2.0;
			}
			else if (NetTestRoamStep == 2 && Now > NetTestRoamAt)
			{
				// The host goes alone to the friend's place: joins it (their slot); the vault, empty now, goes.
				const int32 FriendSlot = CEWorld::AreaSlotAt(Friend->GetActorLocation());
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: %s"), *SendHostToCell(TEXT("ConcordSpeakeasy")));
				const bool bJoined = HostSlot == FriendSlot && CellActor && CellActor->IsViewed() && !CellActor->IsHidden() && OtherAreas.IsEmpty();
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: host in slot %d, friend's %d, %d other place(s)"), HostSlot, FriendSlot, OtherAreas.Num());
				bNetTestRoamOk &= bJoined;
				NetTestRoamStep = 3;
				NetTestRoamAt = Now + 5.0;
			}
			else if (NetTestRoamStep == 3 && Now > NetTestRoamAt)
			{
				// The friend goes outside alone: the Commonwealth streams in in a slot of its own, and they land on it.
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: %s"), *SendFriendToCell(NetTestOutsideCell()));
				NetTestRoamStep = 4;
				NetTestRoamAt = Now + 15.0;
			}
			else if (NetTestRoamStep == 4 && Now > NetTestRoamAt && FriendArrivals.IsEmpty())
			{
				const int32 FriendSlot = CEWorld::AreaSlotAt(Friend->GetActorLocation());
				const FHostArea* Theirs = OtherAreas.FindByPredicate([&](const FHostArea& A) { return A.Slot == FriendSlot; });
				const bool bOutside = Theirs && Theirs->bExterior && Theirs->Exterior.IsValid() && !Theirs->Exterior->IsViewed();
				const bool bStanding = (Friend->GetCharacterMovement()->IsMovingOnGround() || Friend->GetCharacterMovement()->IsSwimming()) && FMath::Abs(Friend->GetVelocity().Z) < 50.0;
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: friend outside in slot %d (host %d): %s, %s"), FriendSlot, HostSlot,
					bOutside ? TEXT("their own unseen exterior") : TEXT("no exterior of their own!"), bStanding ? TEXT("standing") : TEXT("not standing"));
				bNetTestRoamOk &= bOutside && bStanding && FriendSlot != HostSlot;
				NetTestRoamStep = 5;
			}
		}
		if (bNetTestSawRemoteJoin && Server->NumJoined() == 1)
		{
			if (NetTestDoorTime == 0) NetTestDoorTime = Now;
			// Their place goes once they've left.
			if (OtherAreas.IsEmpty()) Finish(bNetTestRoamOk && NetTestRoamStep == 5, TEXT("friend stood alone in their own interior, the host joined them, the friend went outside alone; their place unloaded after they left"));
			else if (Now - NetTestDoorTime > 10.0) Finish(false, TEXT("the friend's place stayed loaded after they left"));
		}
	}
	else if (NetTest == TEXT("server_build"))
	{
		// Settlement building in a slot of its own: the host stays in the vault (slot 0); the friend goes outside alone
		// (the Commonwealth in another slot), is put by the nearest settlement's workbench, and builds there. Pass when
		// the built thing is where they put it, in their slot, and they left.
		APlayerController* FriendPC = nullptr;
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			if (It->Get() && !It->Get()->IsLocalController()) FriendPC = It->Get();
		}
		ACECharacter* Friend = FriendPC ? Cast<ACECharacter>(FriendPC->GetPawn()) : nullptr;
		UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
		const double Now = FPlatformTime::Seconds();
		if (Server->NumJoined() >= 2 && Friend && Ws)
		{
			if (!bNetTestSawRemoteJoin) { bNetTestSawRemoteJoin = true; NetTestRoamAt = Now + 5.0; }
			const FNetworkPredictionData_Server_Character* Moves = Friend->GetCharacterMovement()->HasPredictionData_Server()
				? Friend->GetCharacterMovement()->GetPredictionData_Server_Character() : nullptr;
			const bool bMoving = Moves && Moves->ServerTimeStampLastServerMove > 0 && GetWorld()->GetTimeSeconds() - Moves->ServerTimeStampLastServerMove < 1.0;
			if (!bMoving) NetTestRoamAt = FMath::Max(NetTestRoamAt, Now + 3.0);
			const int32 FriendSlot = CEWorld::AreaSlotAt(Friend->GetActorLocation());
			const FHostArea* Theirs = OtherAreas.FindByPredicate([&](const FHostArea& A) { return A.Slot == FriendSlot; });
			if (NetTestRoamStep == 0 && Now > NetTestRoamAt)
			{
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: %s"), *SendFriendToCell(NetTestOutsideCell()));
				NetTestRoamStep = 1;
				NetTestRoamAt = Now + 15.0;
			}
			else if (NetTestRoamStep == 1 && Now > NetTestRoamAt && FriendArrivals.IsEmpty() && Theirs && Theirs->bExterior && FriendSlot != HostSlot)
			{
				const CEWorkshop::FWorkshop* W = Ws->NearestOutdoorWorkshop(Friend->GetActorLocation());
				if (!W) { Finish(false, TEXT("no settlement near the friend")); return; }
				NetTestBench = W->Workbench;
				// Beside its workbench (2 m off), held up until the ground there has loaded.
				NetTestRoamTarget = W->WorldLocation() + FVector(200.0, 0.0, 300.0);
				Friend->SetNoClip(true);
				Friend->SetActorLocation(NetTestRoamTarget, false, nullptr, ETeleportType::TeleportPhysics);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: friend in slot %d (host %d) put by workbench %s at %s"), FriendSlot, HostSlot, *NetTestBench.ToString(), *NetTestRoamTarget.ToCompactString());
				NetTestRoamStep = 2;
			}
			else if (NetTestRoamStep == 2 && Theirs && Theirs->Exterior.IsValid() && Theirs->Exterior->IsLoadedAround(NetTestRoamTarget))
			{
				const FVector Ground = GroundBelow(NetTestRoamTarget);
				Friend->SetNoClip(false);
				Friend->PlaceFeetAt(Ground + FVector(0, 0, 20));
				NetTestRoamAt = Now + 5.0;
				NetTestRoamStep = 3;
			}
			else if (NetTestRoamStep == 3 && Now > NetTestRoamAt)
			{
				// A recipe anyone may build outdoors, built (free) a metre and a half in front of the friend, as their client asks.
				const CEWorkshop::FCatalog* Catalog = Ws->GetCatalog();
				const CEWorkshop::FRecipe* Recipe = Catalog ? Catalog->Recipes.FindByPredicate([&](const CEWorkshop::FRecipe& R)
				{
					return R.Conditions.IsEmpty() && Catalog->IsForWorkshop(R, false) && Ws->TypeOf(R.Created) == CEData::MakeTag("STAT");
				}) : nullptr;
				if (!Recipe) { Finish(false, TEXT("no recipe to build")); return; }
				NetTestBuildAt = GroundBelow(Friend->GetActorLocation() + Friend->GetActorForwardVector() * 150.0 + FVector(0, 0, 100));
				TSet<FFormKey> Before;
				Ws->GetItems().GetKeys(Before);
				if (ACEPlayerController* PC = Cast<ACEPlayerController>(FriendPC)) PC->ServerWorkshopBuild_Implementation(FCEFormRef(Recipe->Recipe), FCEFormRef(NetTestBench), NetTestBuildAt, 0.f);
				for (const TPair<FFormKey, FCEWorkshopItem>& I : Ws->GetItems()) if (!Before.Contains(I.Key)) NetTestBuilt = I.Key;
				const FCEWorkshopItem* Built = Ws->GetItems().Find(NetTestBuilt);
				const FVector At = Built ? Ws->ItemPosition(*Built) : FVector::ZeroVector;
				bNetTestRoamOk = Built && FVector::Dist(At, NetTestBuildAt) < 5.0 && CEWorld::AreaSlotAt(At) == FriendSlot && FriendSlot != 0;
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: built %s (%s) for the friend: at %s, wanted %s, slot %d"), *NetTestBuilt.ToString(), *Recipe->Name,
					*At.ToCompactString(), *NetTestBuildAt.ToCompactString(), CEWorld::AreaSlotAt(At));
				NetTestRoamStep = 4;
			}
		}
		if (bNetTestSawRemoteJoin && Server->NumJoined() == 1)
		{
			Finish(bNetTestRoamOk && NetTestRoamStep == 4, TEXT("the friend built in their own outdoor slot; it stood where they put it"));
		}
	}
	else if (NetTest == TEXT("server_roam"))
	{
		// Outdoors: the friend is put three cells east, beyond what the host loads round itself. The host must load the
		// ground there for them (they'd fall through otherwise). Pass when they stood there and left.
		ACECharacter* Friend = nullptr;
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			if (It->Get() && !It->Get()->IsLocalController()) Friend = Cast<ACECharacter>(It->Get()->GetPawn());
		}
		const double Now = FPlatformTime::Seconds();
		if (Server->NumJoined() >= 2 && Friend && Exterior)
		{
			if (!bNetTestSawRemoteJoin) { bNetTestSawRemoteJoin = true; NetTestRoamAt = Now + 5.0; }
			// Only once their client is in and moving them (it can take minutes to load outdoors): till then nothing
			// moves their body here, so they'd hang where put.
			const FNetworkPredictionData_Server_Character* Moves = Friend->GetCharacterMovement()->HasPredictionData_Server()
				? Friend->GetCharacterMovement()->GetPredictionData_Server_Character() : nullptr;
			const bool bMoving = Moves && Moves->ServerTimeStampLastServerMove > 0 && GetWorld()->GetTimeSeconds() - Moves->ServerTimeStampLastServerMove < 1.0;
			if (NetTestRoamStep == 0 && !bMoving) NetTestRoamAt = Now + 5.0;
			if (NetTestRoamStep == 2 && !bMoving) NetTestRoamAt = Now + 3.0; // (their client stalled loading: wait)
			if (NetTestRoamStep == 0 && Now > NetTestRoamAt)
			{
				NetTestRoamTarget = Friend->GetActorLocation() + FVector(3 * 4096 * CEWorld::UnitsToCm, 0, 0);
				Friend->SetNoClip(true);
				Friend->SetActorLocation(NetTestRoamTarget, false, nullptr, ETeleportType::TeleportPhysics);
				NetTestRoamStep = 1;
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: friend held three cells east, at %s (%d cells loaded)"), *NetTestRoamTarget.ToCompactString(), Exterior->NumLoadedCells());
			}
			else if (NetTestRoamStep == 1 && Exterior->IsLoadedAround(NetTestRoamTarget))
			{
				const FVector Ground = GroundBelow(NetTestRoamTarget);
				Friend->SetNoClip(false);
				Friend->PlaceFeetAt(Ground + FVector(0, 0, 20));
				NetTestRoamTarget = Ground;
				NetTestRoamAt = Now + 3.0;
				NetTestRoamStep = 2;
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: ground loaded round the friend (%d cells loaded); placed on it"), Exterior->NumLoadedCells());
			}
			else if (NetTestRoamStep == 2 && Now > NetTestRoamAt)
			{
				const FVector At = Friend->GetActorLocation();
				// Held up by what the host loaded: on the ground, or swimming in its water (fallen through, they'd be far
				// below the ground and falling).
				const UCharacterMovementComponent* Moving = Friend->GetCharacterMovement();
				bNetTestRoamOk = FVector::Dist2D(At, NetTestRoamTarget) < 2000.0 && At.Z > NetTestRoamTarget.Z - 100.0
					&& (Moving->IsMovingOnGround() || Moving->IsSwimming());
				NetTestRoamStep = 3;
				const UCharacterMovementComponent* Move = Friend->GetCharacterMovement();
				const UPrimitiveComponent* Floor = Move->CurrentFloor.HitResult.GetComponent();
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: friend %s at %s (%.0f cm from where placed, %.0f cm above the bottom; mode %d, on %s, no-clip %d)"),
					bNetTestRoamOk ? TEXT("standing") : TEXT("lost"), *At.ToCompactString(), FVector::Dist2D(At, NetTestRoamTarget), At.Z - NetTestRoamTarget.Z,
					int32(Move->MovementMode), Floor ? *Floor->GetReadableName() : TEXT("nothing"), Friend->IsNoClip());
			}
		}
		if (bNetTestSawRemoteJoin && Server->NumJoined() == 1)
		{
			Finish(bNetTestRoamOk, TEXT("friend stood on ground the host loaded round them, then left"));
		}
	}
	else if (NetTest == TEXT("server_weather"))
	{
		// Outdoors: snow and wet lying on the host before the remote player joins (and while they're here) are the
		// client's too. Pass when they've seen it (they leave).
		if (Exterior && !bNetTestSawRemoteJoin)
		{
			FCESurfaceState S;
			S.Snow = 0.6f;
			S.Wet = 0.3f;
			S.Drift = FVector2D(0, 1);
			S.DriftStrength = 0.8f;
			Exterior->SetSurfaceState(S);
		}
		if (!bNetTestSawRemoteJoin && Server->NumJoined() >= 2)
		{
			bNetTestSawRemoteJoin = true;
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: snow 0.6 and wet 0.3 lying on the host as the friend joins (%s)"), Exterior ? TEXT("outdoors") : TEXT("no exterior!"));
		}
		if (bNetTestSawRemoteJoin && Server->NumJoined() == 1)
		{
			Finish(Exterior != nullptr, TEXT("remote player joined and left; host outdoors with snow lying"));
		}
	}
	else if (NetTest == TEXT("server_sync"))
	{
		// What a player sees of the world and of the host, from the host's scripts. Before anyone joins (for the late
		// joiner): a mod scripts fitted to an item the host carries, a screen effect scripts put on, a fire. After the
		// remote player joins: the vault door's activation blocked. Pass when that player has seen it all (they leave).
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		ACECharacter* Host = GetWorld()->GetFirstPlayerController() ? Cast<ACECharacter>(GetWorld()->GetFirstPlayerController()->GetPawn()) : nullptr;
		if (!bNetTestWorldSet && CellActor && Host && Scripts)
		{
			bNetTestWorldSet = true;
			Scripts->AttachHeldItemMod(UCEScriptSubsystem::PlayerReference(), FFormKey(TEXT("Fallout4.esm"), 0x004822), FFormKey(TEXT("Fallout4.esm"), 0x0F0001));
			// A held screen effect (not one that plays through and ends).
			FFormKey Imad, Sound, Music;
			FString Error;
			UCEWorldSubsystem* WorldData = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
			if (const TSharedPtr<const FCEGameData> Data = WorldData ? WorldData->GetGameData(Error) : nullptr)
			{
				const FFormDatabase& Db = Data->GetDatabase();
				Db.ForEachForm([&](const FFormKey& Key, const FFormDatabase::FLocation& At)
				{
					if (At.bDeleted) return;
					if (Sound.IsNull() && At.Type == CEData::MakeTag("SNDR")) Sound = Key;
					if (Music.IsNull() && At.Type == CEData::MakeTag("MUSC")) Music = Key;
					if (NetTestShader.IsNull() && At.Type == CEData::MakeTag("EFSH") && Key.Plugin == FName(TEXT("Fallout4.esm"))) NetTestShader = Key;
					if (NetTestSwapped.IsNull() && At.Type == CEData::MakeTag("STAT") && Key.Plugin == FName(TEXT("Fallout4.esm")))
					{
						FRecordData S;
						if (Db.Read(Key, S, Error) && !S.GetFormKey(CEData::MakeTag("MODS")).IsNull() && !S.GetString(CEData::MakeTag("MODL")).IsEmpty())
						{
							NetTestSwapped = Key;
							NetTestSwap = S.GetFormKey(CEData::MakeTag("MODS"));
						}
					}
					if (!Imad.IsNull() || At.Type != CEData::MakeTag("IMAD")) return;
					FRecordData R;
					FImageSpaceModifier M;
					if (Db.Read(Key, R, Error) && CEData::DecodeImageSpaceModifier(R, M) && !M.bAnimated) Imad = Key;
				});
			}
			if (!Imad.IsNull()) Scripts->SetImageSpaceModifier(FName(*(TEXT("script:") + Imad.ToString())), Imad);
			NetTestImad = Imad;
			if (UCEFireSystem* Fire = UCEFireSystem::Get(this)) Fire->StartFire(Host->GetActorLocation() + Host->GetActorForwardVector() * 300.0, 150.f, 600.f, 0.f, nullptr);
			// The host knocked down and kept down till after the friend joins: they should find the host lying there.
			NetTestKnockPending = true;
			// Clutter the host's physics knocked over (a sideways shove and up).
			NetTestClutter = CellActor->GetLooseBodyReference(0);
			if (UStaticMeshComponent* Body = CellActor->FindLooseBody(NetTestClutter))
			{
				Body->WakeRigidBody();
				Body->AddImpulse(FVector(150.f, 80.f, 250.f), NAME_None, true);
			}
			// A sound still going when the friend joins, and music scripts pushed.
			if (ACEGameState* World = GetGameState<ACEGameState>())
			{
				const FVector At = Host->GetActorLocation();
				if (!Sound.IsNull()) World->PlaySoundForAll(Sound, &At, nullptr, [] {});
				if (!Music.IsNull()) World->ChangeMusicForAll(Music, true);
				// A radio line two minutes long, on air (a made-up transmitter: the host's own reference).
				UCEAudioSubsystem::FBroadcast Line;
				Line.Transmitter = FFormKey(TEXT("Fallout4.esm"), 0x0001977);
				Line.Station = TEXT("NetTest Radio");
				Line.Frequency = 99.9f;
				Line.Path = TEXT("Sound\\NetTest\\none.xwm");
				Line.Seconds = 120.f;
				World->BroadcastForAll(Line);
			}
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: host's script item mod, screen effect %s, a fire, sound %s, music %s, clutter %s knocked"), *Imad.ToString(), *Sound.ToString(), *Music.ToString(), *NetTestClutter.ToString());
		}
		if (!bNetTestSawRemoteJoin && Server->NumJoined() >= 2)
		{
			bNetTestSawRemoteJoin = true;
			NetTestDoorTime = FPlatformTime::Seconds() + 3.0;
		}
		if (NetTestDoorTime > 0 && FPlatformTime::Seconds() > NetTestDoorTime && Scripts)
		{
			NetTestDoorTime = 0;
			Scripts->BlockActivation(FFormKey(TEXT("Fallout4.esm"), 0x001977), true, true);
			// A script's own word for activating something (SetActivateTextOverride): the friend's prompt says it too.
			Scripts->SetActivateTextOverride(FFormKey(TEXT("Fallout4.esm"), 0x0019F8), TEXT("NetTest Prompt"));
			// A static scripts place by the host (PlaceAtMe), given a material swap and an effect shader: drawn so for all.
			if (!NetTestSwapped.IsNull())
			{
				NetTestPlaced = Scripts->TestPlaceWithLook(NetTestSwapped, UCEScriptSubsystem::PlayerReference(), NetTestSwap, NetTestShader);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: placed %s (%s) with swap %s and shader %s"), *NetTestPlaced.ToString(), *NetTestSwapped.ToString(), *NetTestSwap.ToString(), *NetTestShader.ToString());
			}
			// The host made bigger and see-through (SetScale, SetAlpha).
			Scripts->SetReferenceScale(UCEScriptSubsystem::PlayerReference(), 1.25f);
			Scripts->SetActorAlpha(UCEScriptSubsystem::PlayerReference(), 0.5f);
			// And a placed object made twice its size (SetScale).
			if (CellActor)
			{
				const FFormKey Object = CellActor->GetPlainObjectReference(0);
				Scripts->SetReferenceScale(Object, 2.f);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: %s scaled 2"), *Object.ToString());
				// An animated model scaled 2 and a loose clutter body 1.5 (SetScale): their own parts take it.
				NetTestAnimated = CellActor->GetAnimatedReference(0);
				NetTestLoose = CellActor->GetLooseBodyReference(1);
				if (!NetTestAnimated.IsNull()) Scripts->SetReferenceScale(NetTestAnimated, 2.f);
				if (!NetTestLoose.IsNull()) Scripts->SetReferenceScale(NetTestLoose, 1.5f);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: animated %s scaled 2, loose %s scaled 1.5"), *NetTestAnimated.ToString(), *NetTestLoose.ToString());
				// An animated model with physics parts (a chain, a flap) moved 30 units along (SetPosition): they go with it. (Up
				// put these hanging parts into the ceiling, and physics threw them out.)
				NetTestPhysics = CellActor->GetPhysicsAnimatedReference();
				FPlacement Raised;
				if (!NetTestPhysics.IsNull() && NetTestPhysics != NetTestAnimated && Scripts->GetReferencePlacement(NetTestPhysics, Raised))
				{
					const double Before = CellActor->GetPhysicsPartDrift(NetTestPhysics);
					Raised.Position.X += 30.f;
					Scripts->SetReferencePlacement(NetTestPhysics, Raised);
					NetTestPhysicsAt = FPlatformTime::Seconds();
					NetTestPhysicsControl = CellActor->GetPhysicsAnimatedReference(NetTestPhysics);
					if (!NetTestPhysicsControl.IsNull()) CellActor->TestRestartPhysics(NetTestPhysicsControl);
					UE_LOG(LogCommonwealth, Display, TEXT("Net test: physics model %s moved 30 along (its parts %.1f cm from rest before)"), *NetTestPhysics.ToString(), Before);
				}
				else
				{
					UE_LOG(LogCommonwealth, Display, TEXT("Net test: no animated model with physics parts here (%s)"), *NetTestPhysics.ToString());
					NetTestPhysics = FFormKey();
				}
				// Another glides up 200 units over 20 s (TranslateTo).
				const FFormKey Glider = CellActor->GetPlainObjectReference(1);
				FPlacement Up;
				if (!Glider.IsNull() && Scripts->GetReferencePlacement(Glider, Up))
				{
					Up.Position.Z += 200.f;
					Scripts->StartTranslation(Glider, Up, 10.f, 0.f);
					UE_LOG(LogCommonwealth, Display, TEXT("Net test: %s glides up 200"), *Glider.ToString());
				}
			}
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: vault door's activation blocked; host scaled 1.25, alpha 0.5"));
			// The friend's own script state: what scripts running for them set is theirs (Game.GetPlayer() is them).
			for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
			{
				const ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get());
				if (!PC || PC->IsLocalController()) continue;
				const FFormKey Friend = PC->MyScriptReference();
				FFormKey Player;
				{
					UCEScriptSubsystem::FScopedActingPlayer As(Scripts, Friend);
					Player = Scripts->ActingPlayer();
				}
				Scripts->AttachHeldItemMod(Player, FFormKey(TEXT("Fallout4.esm"), 0x004822), FFormKey(TEXT("Fallout4.esm"), 0x0F0002));
				// Scripts make the friend a ghoul (SetRace), and set a graph variable on the host (SetAnimationVariableFloat).
				FString Error;
				UCEWorldSubsystem* Places = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
				if (const TSharedPtr<const FCEGameData> Data = Places ? Places->GetGameData(Error) : nullptr)
				{
					// (Their combat worked out first, as a human: SetRace must change it.)
					if (ACECharacter* Body = Cast<ACECharacter>(PC->GetPawn()))
					{
						NetTestHumanRace = Body->GetCombatRace();
						// A perk with an activate choice (Cannibal: Eat, on a dead human): the friend gets it on the host's body.
						Body->ChangePerk(FFormKey(TEXT("Fallout4.esm"), 0x04B259), true);
					}
					NetTestGhoulRace = Data->GetDatabase().FindByEditorId(CEData::MakeTag("RACE"), TEXT("GhoulRace"));
					Scripts->SetScriptRace(Friend, NetTestGhoulRace);
				}
				if (Scripts->SetActorGraphVariable) Scripts->SetActorGraphVariable(UCEScriptSubsystem::PlayerReference(), TEXT("NetTestVariable"), 0, 0.42f);
				Scripts->SetFaceExpression(Player, TArray<uint8>{ 0, 60 });
				// Sound categories: the host's scripts turn the music down for the host; ones running for the friend mute
				// it for them. Each hears their own.
				const FFormKey Music(TEXT("Fallout4.esm"), 0x071E64);
				Scripts->ControlSoundCategory(Music, [](UCEScriptSubsystem::FSoundCategoryControl& S) { S.Volume = 0.3f; });
				{
					UCEScriptSubsystem::FScopedActingPlayer As(Scripts, Friend);
					Scripts->ControlSoundCategory(Music, [](UCEScriptSubsystem::FSoundCategoryControl& S) { S.bMuted = true; });
				}
				// A magic effect's screen effect on them: their view alone.
				if (!NetTestImad.IsNull()) Scripts->SetImageSpaceModifier(TEXT("effect_nettest"), NetTestImad, 1.f, 0.f, Player);
				// Scripts find the friend's character by it (where it stands, as Find has it).
				const FString Where = Scripts->DescribeWhere(Friend);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: the friend is %s to scripts (acting as them: %s); their own item mod and face; where: %s"), *Friend.ToString(), *Player.ToString(), *Where);
				if (Player != Friend)
				{
					Finish(false, TEXT("scripts acting for the friend didn't have them as the player"));
					return;
				}
			}
		}
		if (NetTestKnockPending && Host && Host->HasBody() && Host->GetGameTimeSinceCreation() > 3.f && Server->NumJoined() < 2)
		{
			Host->bTestStayDown = true;
			Host->KnockDown(FVector(0.0, 0.0, 300.0));
			NetTestKnockPending = !Host->IsKnockedDown();
			if (!NetTestKnockPending) UE_LOG(LogCommonwealth, Display, TEXT("Net test: host knocked down and held before the friend joins"));
		}
		// The host killed now and then (up again 6 s later), the body flung: the friend's copy of it should come to rest
		// where the host's does.
		if (bNetTestSawRemoteJoin && NetTestDoorTime == 0 && Host && !Host->IsDead() && FPlatformTime::Seconds() > NetTestKnockAt)
		{
			if (NetTestKnockAt > 0)
			{
				Host->bTestStayDown = false;
				Host->Kill(nullptr);
				Host->KnockDown((-Host->GetActorForwardVector() + FVector(0.0, 0.0, 0.5)).GetSafeNormal() * 500.0);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: host killed and flung"));
			}
			NetTestKnockAt = FPlatformTime::Seconds() + 12.0;
		}
		// A friend's perk activate choice: Cannibal (given them on joining) on a dead NPC here, answered for them. The NPC
		// (a plain human: not unique, no template) placed by the host and killed once its character is built.
		if (bNetTestSawRemoteJoin && Scripts && !bNetTestPerkNpcTried)
		{
			bNetTestPerkNpcTried = true;
			FString Error;
			UCEWorldSubsystem* WorldData = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
			if (const TSharedPtr<const FCEGameData> Data = WorldData ? WorldData->GetGameData(Error) : nullptr)
			{
				const FFormDatabase& Db = Data->GetDatabase();
				const FFormKey Human = Db.FindByEditorId(CEData::MakeTag("RACE"), TEXT("HumanRace"));
				FFormKey Base;
				Db.ForEachForm([&](const FFormKey& Key, const FFormDatabase::FLocation& At)
				{
					if (!Base.IsNull() || At.bDeleted || At.Type != CEData::MakeTag("NPC_") || Key.Plugin != FName(TEXT("Fallout4.esm"))) return;
					FRecordData R;
					uint32 Flags = 0;
					if (!Db.Read(Key, R, Error) || R.GetFormKey(CEData::MakeTag("RNAM")) != Human || !R.GetFormKey(CEData::MakeTag("TPLT")).IsNull()) return;
					if (!R.Read(CEData::MakeTag("ACBS"), 0, Flags) || (Flags & 0x20)) return;
					Base = Key;
				});
				if (ACEPlayerController* HostPC = Cast<ACEPlayerController>(GetWorld()->GetFirstPlayerController()); HostPC && !Base.IsNull())
				{
					HostPC->placeatme(Base.ToString(), 200.f, 0.f);
					NetTestPerkNpc = HostPC->LastPlaced;
					UE_LOG(LogCommonwealth, Display, TEXT("Net test: human %s placed as %s, to be killed"), *Base.ToString(), *NetTestPerkNpc.ToString());
				}
			}
		}
		if (!NetTestPerkNpc.IsNull() && !bNetTestPerkNpcKilled)
		{
			for (TActorIterator<ACECharacter> C(GetWorld()); C; ++C)
			{
				if (C->GetActorReference() != NetTestPerkNpc || !C->HasBody()) continue;
				C->Kill(nullptr);
				bNetTestPerkNpcKilled = true;
				if (Host) Host->ChangePerk(FFormKey(TEXT("Fallout4.esm"), 0x04B259), true); // (control)
				NetTestPerkProbeAt = FPlatformTime::Seconds() + 2.0;
			}
		}
		if (bNetTestPerkNpcKilled && Scripts && NetTestPerkProbes < 3 && FPlatformTime::Seconds() > NetTestPerkProbeAt)
		{
			NetTestPerkProbeAt = FPlatformTime::Seconds() + 5.0;
			++NetTestPerkProbes;
			for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
			{
				const ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get());
				if (!PC || PC->IsLocalController()) continue;
				int32 Dead = 0, With = 0;
				FString First;
				for (TActorIterator<ACECharacter> C(GetWorld()); C; ++C)
				{
					if (!C->IsNpc() || !C->IsDead()) continue;
					++Dead;
					const TArray<UCEScriptSubsystem::FPerkActivateChoice> Choices = Scripts->GetPerkActivateChoices(PC->MyScriptReference(), C->GetActorReference());
					if (Choices.ContainsByPredicate([](const UCEScriptSubsystem::FPerkActivateChoice& X) { return X.Perk == FFormKey(TEXT("Fallout4.esm"), 0x04B259); }))
					{
						if (!With++) { First = C->GetActorReference().ToString(); NetTestPerkCorpse = C->GetActorReference(); }
					}
				}
				const int32 HostChoices = NetTestPerkNpc.IsNull() ? -1 : Scripts->GetPerkActivateChoices(UCEScriptSubsystem::PlayerReference(), NetTestPerkNpc).Num();
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: host has %d choices on %s"), HostChoices, *NetTestPerkNpc.ToString());
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: friend %s (Cannibal01 %d, host has it %d): %d dead NPCs here, %d with their Cannibal choice (first %s)"), *PC->MyScriptReference().ToString(),
					Scripts->HasPerk(PC->MyScriptReference(), FFormKey(TEXT("Fallout4.esm"), 0x04B259)), Scripts->HasPerk(UCEScriptSubsystem::PlayerReference(), FFormKey(TEXT("Fallout4.esm"), 0x04B259)), Dead, With, *First);
			}
		}
		// The moved physics model: its parts went with it here (within a swing of where its rest puts them).
		if (!NetTestPhysics.IsNull() && CellActor && NetTestPhysicsSamples < 5)
		{
			static const double At[] = { 0.1, 0.5, 1.5, 3.0, 6.0 };
			if (FPlatformTime::Seconds() > NetTestPhysicsAt + At[NetTestPhysicsSamples])
			{
				FVector Off;
				const double Drift = CellActor->GetPhysicsPartDrift(NetTestPhysics, &Off);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: %.1f s: moved physics model %s parts %.1f cm (%s) from their rest at its new place; unmoved restarted %s %.1f cm"), At[NetTestPhysicsSamples],
					*NetTestPhysics.ToString(), Drift, *Off.ToCompactString(), *NetTestPhysicsControl.ToString(), CellActor->GetPhysicsPartDrift(NetTestPhysicsControl));
				++NetTestPhysicsSamples;
			}
		}
		// The friend made a ghoul: their combat (fists, hit locations) follows on the host.
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			ACECharacter* Body = It->Get() && !It->Get()->IsLocalController() ? Cast<ACECharacter>(It->Get()->GetPawn()) : nullptr;
			if (!Body || NetTestGhoulRace.IsNull() || bNetTestCombatRace || Body->GetCombatRace() != NetTestGhoulRace) continue;
			bNetTestCombatRace = true;
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: the friend's combat follows SetRace: %s -> %s, %d body parts, fists %s"), *NetTestHumanRace.ToString(),
				*Body->GetCombatRace().ToString(), Body->GetCombatBodyPartCount(), *Body->GetCombatUnarmedWeapon().ToString());
		}
		if (bNetTestSawRemoteJoin && NetTestDoorTime == 0 && Server->NumJoined() == 1)
		{
			Finish(bNetTestCombatRace, bNetTestCombatRace ? TEXT("remote player joined and left") : TEXT("the friend's combat didn't follow their script race"));
		}
	}
	else if (NetTest == TEXT("server_sneak"))
	{
		// The host sneaks unnoticed (the remote player should see a shimmer), is then noticed at once (seen as is), stands
		// and takes Vault 111's Pip-Boy (the remote player should see the arms follow the first-person pickup).
		ACECharacter* Host = GetWorld()->GetFirstPlayerController() ? Cast<ACECharacter>(GetWorld()->GetFirstPlayerController()->GetPawn()) : nullptr;
		IConsoleVariable* Rate = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Stealth.Rate"));
		const double Now = FPlatformTime::Seconds();
		if (!bNetTestSawRemoteJoin && Server->NumJoined() >= 2)
		{
			bNetTestSawRemoteJoin = true;
			NetTestSneakAt = Now + 4.0;
		}
		if (bNetTestSawRemoteJoin && Host && Rate && NetTestSneakStep < 4 && Now >= NetTestSneakAt)
		{
			switch (NetTestSneakStep++)
			{
			case 0:
				Rate->Set(0.f, ECVF_SetByConsole);
				Host->SetSneaking(true);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: host sneaks, unnoticed"));
				NetTestSneakAt = Now + 10.0;
				break;
			case 1:
				Rate->Set(1000.f, ECVF_SetByConsole);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: host is noticed"));
				NetTestSneakAt = Now + 10.0;
				break;
			case 2:
				Rate->Set(1.5f, ECVF_SetByConsole);
				Host->SetSneaking(false);
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: host takes the Pip-Boy: %s"),
					Host->UseFurnitureReference(FFormKey(TEXT("Fallout4.esm"), 0x075039)) ? TEXT("in the furniture") : TEXT("no furniture"));
				NetTestSneakAt = Now + 8.0;
				break;
			default:
				// A light shot out: dark for the remote player too.
				if (ACEPlayerController* PC = Cast<ACEPlayerController>(GetWorld()->GetFirstPlayerController())) PC->breaklight();
				break;
			}
		}
		if (bNetTestSawRemoteJoin && NetTestSneakStep >= 4 && Server->NumJoined() == 1)
		{
			Finish(true, TEXT("remote player joined, watched the host sneak, take the Pip-Boy and break a light, and left"));
		}
	}
	else if (NetTest == TEXT("server_reject"))
	{
		if (NumKicked >= 1 && Server->NumJoined() == 1)
		{
			Finish(true, TEXT("mismatched client was rejected and kicked; host still joined"));
		}
	}
}

void ACEGameMode::PostLogin(APlayerController* NewPlayer)
{
	Super::PostLogin(NewPlayer);
	ACEPlayerController* PC = Cast<ACEPlayerController>(NewPlayer);
	// Who they are to scripts: the host PlayerRef; a friend an id of their own, the same whenever they join this world
	// (from their account, else the name they play under), so what scripts gave them is theirs again.
	if (PC && !PC->IsLocalController())
	{
		FString Who = PC->PlayerState && PC->PlayerState->GetUniqueId().IsValid() ? PC->PlayerState->GetUniqueId()->ToString() : FString();
		if (Who.IsEmpty() && PC->PlayerState) Who = PC->PlayerState->GetPlayerName();
		// (Within a form id's 24 bits; 0 and 1 are the host's.)
		uint32 Id = FMath::Max(FCrc::StrCrc32(*Who) & 0x00FFFFFFu, 2u);
		// (Two in the session can't share one.)
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			const ACEPlayerController* Other = Cast<ACEPlayerController>(It->Get());
			if (Other && Other != PC && Other->ScriptPlayerId == Id) Id = FMath::Max((Id + 1) & 0x00FFFFFFu, 2u);
		}
		PC->ScriptPlayerId = Id;
		UE_LOG(LogCommonwealth, Log, TEXT("Player %s is %s to scripts"), *Who, *UCEScriptSubsystem::PlayerReferenceFor(Id).ToString());
	}
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!PC || !Scripts) return;
	for (const FCEQuestNotice& Notice : FCEJournal::Snapshot(Scripts->GetJournal())) PC->ClientQuestNotice(Notice);
}
