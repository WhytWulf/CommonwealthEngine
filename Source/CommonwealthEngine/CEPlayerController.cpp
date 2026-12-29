// SPDX-License-Identifier: MIT
#include "CEPlayerController.h"
#include "CEData/NamingRules.h"
#include "Components/LocalLightComponent.h"
#include "UObject/UObjectIterator.h"
#include "CEFire.h"
#include "CEWorld/CEInputCodes.h"
#include "CEData/McmPresets.h"
#include "CEWorkshopMode.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "CEScript/PexFile.h"
#include "CEData/SceneRecords.h"
#include "CEData/Conditions.h"
#include "CEData/NifFile.h"
#include "CEData/HavokPhysics.h"
#include "CEData/LoadOrder.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEAudio.h"
#include "AudioMixerBlueprintLibrary.h"
#include "Sound/AudioSettings.h"
#include "Sound/SoundSubmix.h"
#include "CESaveGame.h"
#include "Components/CapsuleComponent.h"
#include "CESettings.h"
#include "CEDestruction.h"
#include "CEData/LooksMenuPresets.h"
#include "CEData/LooksMenuOverlays.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CELoadingScreen.h"
#include "CEFrontEnd.h"
#include "CECustomMenus.h"
#include "CEUI/As3Player.h"
#include "CEHud.h"
#include "CEUI/SwfInstance.h"
#include "CEUI/SwfLibrary.h"
#include "CEInterface.h"
#include "HAL/IConsoleManager.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CECharGen.h"
#include "CEWorld/CEGameData.h"
#include "CEPipBoyTabs.h"
#include "CEData/RenderRecords.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "EngineUtils.h"
#include "Engine/GameViewportClient.h"
#include "GameFramework/InputSettings.h"
#include "Engine/Console.h"
#include "Framework/Application/IInputProcessor.h"
#include "HAL/PlatformApplicationMisc.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "InputKeyEventArgs.h"
#include "Framework/Application/SlateApplication.h"
#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <Windows.h>
#include "Windows/HideWindowsPlatformTypes.h"
#endif
#include "Engine/Engine.h"
#include "CECharacter.h"
#include "CEGameMode.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEInventory.h"
#include "CEData/ItemRecords.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEData/McmConfig.h"
#include "GameFramework/PlayerState.h"
#include "CEWorld/CEQuests.h"
#include "CEGameState.h"
#include "CEData/Packages.h"
#include "Misc/FileHelper.h"
#include "CENetConfig.h"
#include "CommonwealthEngine.h"

#include "CESim/SimClient.h"
#include "Engine/World.h"
#include "Engine/NetDriver.h"

ACEPlayerController::ACEPlayerController()
{
	PrimaryActorTick.bCanEverTick = true;
}

namespace
{
	/**
	 * The game opens its console with the key left of 1 whatever the keyboard layout. Unreal binds the
	 * console to the character that key types (Tilde), which fails where it's a dead key: on the NZ
	 * Aotearoa layout it adds a macron to the next letter, and Unreal never sees a Tilde. Unreal also
	 * ignores the key with Shift held, i.e. typing "~". This watches for the key by its physical position
	 * (scan code 0x29) instead and handles it before Unreal does.
	 */
	class FConsoleKeyProcessor : public IInputProcessor
	{
	public:
		virtual void Tick(const float, FSlateApplication&, TSharedRef<ICursor>) override {}

		virtual bool HandleKeyDownEvent(FSlateApplication&, const FKeyEvent& Event) override
		{
#if PLATFORM_WINDOWS
			if (Event.IsRepeat() || MapVirtualKeyW(Event.GetKeyCode(), MAPVK_VK_TO_VSC) != 0x29)
			{
				return false;
			}
			UConsole* Console = GEngine && GEngine->GameViewport ? GEngine->GameViewport->ViewportConsole.Get() : nullptr;
			if (!Console)
			{
				return false;
			}
			// Drop the pending dead key, or the first letter typed would come out with a macron.
			BYTE State[256] = {};
			WCHAR Chars[8];
			ToUnicode(VK_SPACE, MapVirtualKeyW(VK_SPACE, MAPVK_VK_TO_VSC), State, Chars, 8, 0);
			// Toggle like the game: open (typing) if closed, otherwise close; Shift (typing "~") counts too,
			// where Unreal's own handling ignores the key with a modifier held.
			Console->FakeGotoState(Console->ConsoleActive() ? NAME_None : FName(TEXT("Typing")));
			UE_LOG(LogTemp, Verbose, TEXT("Console key: console now %s"), Console->ConsoleActive() ? TEXT("open") : TEXT("closed"));
			return true;
#else
			return false;
#endif
		}

		virtual const TCHAR* GetDebugName() const override { return TEXT("CEConsoleKey"); }
	};

static TAutoConsoleVariable<int32> CVarTestAutoDialogue(TEXT("ce.Test.AutoDialogue"), -1, TEXT("Test runs: pick this dialogue choice by itself 1.5 s after the choices show (-1 off)."));
	TAutoConsoleVariable<float> CVarPipboyLightHold(TEXT("ce.PipboyLight.HoldTime"), 0.4f, TEXT("Seconds Tab is held to switch the Pip-Boy light (a shorter press opens the Pip-Boy)."));

	/** Esc opens and closes the menus, whatever has keyboard focus (the menus themselves take it). */
	class FMenuKeyProcessor : public IInputProcessor
	{
	public:
		explicit FMenuKeyProcessor(ACEPlayerController* InOwner) : Owner(InOwner) {}
		virtual void Tick(const float, FSlateApplication&, TSharedRef<ICursor>) override
		{
			// Tab held: the Pip-Boy light, once, without opening the Pip-Boy (the game's hold on its Pip-Boy key).
			if (TabDownAt >= 0.0 && !bTabHeld && FPlatformTime::Seconds() - TabDownAt >= CVarPipboyLightHold.GetValueOnGameThread() && Owner.IsValid())
			{
				bTabHeld = true;
				Owner->pipboylight();
			}
		}
		virtual bool HandleKeyUpEvent(FSlateApplication&, const FKeyEvent& Event) override
		{
			if (Event.GetKey() != EKeys::Tab || TabDownAt < 0.0) return false;
			if (Owner.IsValid() && Owner->GetCustomMenus() && Owner->GetCustomMenus()->TakesInput()) { TabDownAt = -1.0; return false; }
			// A tap: the Pip-Boy, on release (as the game: a hold was the light).
			TabDownAt = -1.0;
			if (!bTabHeld && Owner.IsValid()) Owner->TogglePipBoy();
			return true;
		}
		virtual bool HandleKeyDownEvent(FSlateApplication&, const FKeyEvent& Event) override
		{
			if (Owner.IsValid() && Owner->GetCustomMenus() && Owner->GetCustomMenus()->TakesInput()) return false;
			const bool bTab = Event.GetKey() == EKeys::Tab;
			if (bTab && Event.IsRepeat() && TabDownAt >= 0.0) return true;
			// F5 quicksave, F9 quickload (from play: not over the menus).
			if ((Event.GetKey() == EKeys::F5 || Event.GetKey() == EKeys::F9) && !Event.IsRepeat() && Owner.IsValid())
			{
				const FCEFrontEnd* Menus = Owner->GetFrontEnd();
				if (Menus && Menus->GetScreen() != FCEFrontEnd::EScreen::None) return false;
				// Quick User Saves (QuickUserSaves.dll): a quicksave is a new user save, a quickload the newest save.
				const UCEScriptSubsystem* Saves = Owner->GetWorld() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
				const TSharedPtr<const FCEGameData> SaveData = Saves ? Saves->GameData() : nullptr;
				const bool bUserSaves = SaveData && SaveData->HasF4sePlugin(TEXT("QuickUserSaves.dll"));
				if (Event.GetKey() == EKeys::F5) Owner->save(bUserSaves ? FString() : FString(TEXT("Quicksave")));
				else Owner->load(bUserSaves ? FString() : FString(TEXT("Quicksave")));
				return true;
			}
			// Photo Mode: Esc leaves it (Tab does nothing).
			if (Owner.IsValid() && Owner->IsPhotoMode() && (Event.GetKey() == EKeys::Escape || bTab))
			{
				if (Event.GetKey() == EKeys::Escape && !Event.IsRepeat()) Owner->ClosePhotoMode();
				return true;
			}
			if ((Event.GetKey() != EKeys::Escape && !bTab) || Event.IsRepeat() || !Owner.IsValid()) return false;
			const UConsole* Console = GEngine && GEngine->GameViewport ? GEngine->GameViewport->ViewportConsole.Get() : nullptr;
			if (Console && Console->ConsoleActive()) return false;
			// Tab: the Pip-Boy (only from play, or to close it; character creation's text boxes keep their Tab).
			if (bTab)
			{
				const FCEFrontEnd* Menus = Owner->GetFrontEnd();
				const FCEFrontEnd::EScreen Showing = Menus ? Menus->GetScreen() : FCEFrontEnd::EScreen::None;
				if (Showing != FCEFrontEnd::EScreen::None && Showing != FCEFrontEnd::EScreen::PipBoy) return false;
				// Open: closes at once. In play: wait to see whether it's a tap (Pip-Boy) or a hold (its light).
				if (Showing == FCEFrontEnd::EScreen::PipBoy) Owner->TogglePipBoy();
				else { TabDownAt = FPlatformTime::Seconds(); bTabHeld = false; }
				return true;
			}
			Owner->ToggleMenu();
			return true;
		}
		virtual const TCHAR* GetDebugName() const override { return TEXT("CEMenuKey"); }
	private:
		TWeakObjectPtr<ACEPlayerController> Owner;
		double TabDownAt = -1.0;
		bool bTabHeld = false;
	};

	TAutoConsoleVariable<FString> CVarNewGameCell(TEXT("ce.NewGameCell"), TEXT("Vault111Cryo"),
		TEXT("Where New starts: a cell's editor ID (or Plugin.esm:ID); exterior cells go outside."));
}

ACEPlayerController::~ACEPlayerController() = default;

void ACEPlayerController::EndPlay(const EEndPlayReason::Type Reason)
{
	if (FSlateApplication::IsInitialized())
	{
		if (ConsoleKey) FSlateApplication::Get().UnregisterInputPreProcessor(ConsoleKey);
		if (MenuKey) FSlateApplication::Get().UnregisterInputPreProcessor(MenuKey);
	}
	ConsoleKey.Reset();
	MenuKey.Reset();
	Workshop.Reset();
	CustomMenus.Reset();
	Hud.Reset();
	FrontEnd.Reset();
	Super::EndPlay(Reason);
}

void ACEPlayerController::BeginPlay()
{
	Super::BeginPlay();
	if (!IsLocalController())
	{
		return;
	}

	FParse::Value(FCommandLine::Get(), TEXT("CENetTest="), NetTest);
	NetTestStart = FPlatformTime::Seconds();
	if (FSlateApplication::IsInitialized())
	{
		ConsoleKey = MakeShared<FConsoleKeyProcessor>();
		FSlateApplication::Get().RegisterInputPreProcessor(ConsoleKey);
		MenuKey = MakeShared<FMenuKeyProcessor>(this);
		FSlateApplication::Get().RegisterInputPreProcessor(MenuKey);
	}
	FrontEnd = MakeUnique<FCEFrontEnd>(this);
	Hud = MakeUnique<FCEHud>(this);
	CustomMenus = MakeUnique<FCECustomMenus>(this);
	Workshop = MakeUnique<FCEWorkshopMode>(this);
	// Started without a cell: the main menu (the game data loads behind it). A player joining someone's game makes
	// their character once they're in. Scripted runs (tests) skip both.
	const bool bScripted = !NetTest.IsEmpty() || FParse::Param(FCommandLine::Get(), TEXT("CENoMenu"));
	const bool bStartCell = FCommandLine::Get() && (FCString::Stristr(FCommandLine::Get(), TEXT("-CECell=")) || FCString::Stristr(FCommandLine::Get(), TEXT("-CEWorldSpace=")));
	if (!bScripted && GetNetMode() == NM_Client)
	{
		bCharGenWhenReady = true;
		CharGenRequested = FPlatformTime::Seconds();
	}
	else if (!bScripted && HasAuthority() && GetWorld()->URL.HasOption(TEXT("CENewGame")))
	{
		// Hosting a new game from the multiplayer screen: straight into it.
		NewGame();
	}
	else if (GetWorld()->URL.HasOption(TEXT("CELoad")) || FCString::Stristr(FCommandLine::Get(), TEXT("-CELoad=")))
	{
		// Loading a save: the host's character comes from it (ClientLoadedCharacter); no menu.
	}
	else if (!bScripted && !bStartCell)
	{
		// The setup screen first when what to play hasn't been chosen (the game data waits for it).
		const UCEWorldSubsystem* WorldData = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FrontEnd->Show(WorldData && WorldData->IsLoadHeld() ? FCEFrontEnd::EScreen::Setup : FCEFrontEnd::EScreen::MainMenu);
	}
	FCESettings::Get().Apply(GetWorld());
	// Why a game couldn't be joined or ended (shown on the menus).
	static bool bWatchingNetwork = false;
	if (GEngine && !bWatchingNetwork)
	{
		bWatchingNetwork = true;
		GEngine->OnNetworkFailure().AddLambda([](UWorld*, UNetDriver* Driver, ENetworkFailure::Type Type, const FString& Error)
		{
			FCESettings::LastNetworkError() = FString::Printf(TEXT("Network: %s%s%s"), ENetworkFailure::ToString(Type), Error.IsEmpty() ? TEXT("") : TEXT(": "), *Error);
			// Joining and never hearing back: nothing hosted there (a game started with New isn't open to others).
			if (Type == ENetworkFailure::ConnectionTimeout && Driver && Driver->NetDriverName == NAME_PendingNetDriver)
			{
				FCESettings::LastNetworkError() = FString::Printf(TEXT("No game answered at %s. The host needs to use Host a new game, or Open to others on the pause menu, ")
					TEXT("and its port (UDP) has to be reachable from here."), *FCESettings::Get().JoinAddress);
			}
			UE_LOG(LogCommonwealth, Warning, TEXT("%s"), *FCESettings::LastNetworkError());
		});
		GEngine->OnTravelFailure().AddLambda([](UWorld*, ETravelFailure::Type Type, const FString& Error)
		{
			FCESettings::LastNetworkError() = FString::Printf(TEXT("Travel: %s%s%s"), ETravelFailure::ToString(Type), Error.IsEmpty() ? TEXT("") : TEXT(": "), *Error);
			UE_LOG(LogCommonwealth, Warning, TEXT("%s"), *FCESettings::LastNetworkError());
		});
	}

	// The name: the command line's, else the settings', else Host / Player.
	const FString& Chosen = FCESettings::Get().PlayerName;
	const FString Name = CENet::PlayerNameFromCommandLine(!Chosen.IsEmpty() ? *Chosen : HasAuthority() ? TEXT("Host") : TEXT("Player"));
	SimClient = MakeUnique<CESim::FSimClient>(Name, CENet::SharedModsFromCommandLine(),
		[this](TArray<uint8>&& Message)
		{
			for (const TArray<uint8>& Frame : CESim::SplitFrames(Message))
			{
				ServerReceiveFrame(Frame);
			}
		});
	SimClient->OnDenied = [this](const CESim::FSetDenied& Denied)
	{
		bNetTestDenied = true;
		NetTestDeniedCurrent = Denied.Current;
	};
	SimClient->OnStateChanged = [this, Name](CESim::FSimClient::EState State)
	{
		if (State == CESim::FSimClient::EState::Joined)
		{
			UE_LOG(LogCommonwealth, Log, TEXT("'%s' joined the session as player %u"), *Name, SimClient->GetPlayerId());
		}
		else
		{
			const CESim::FReject& Reject = SimClient->GetRejection();
			UE_LOG(LogCommonwealth, Warning, TEXT("'%s' was rejected: %s (missing: %s; extra: %s)"), *Name,
				*Reject.Reason, *FString::Join(Reject.MissingMods, TEXT(", ")), *FString::Join(Reject.ExtraMods, TEXT(", ")));
			// The server closes the connection right after this message, so react now, not on the next tick.
			if (NetTest == TEXT("client_reject"))
			{
				FinishNetTest(TEXT("REJECT"), Reject.MissingMods.Num() > 0 || Reject.ExtraMods.Num() > 0,
					FString::Printf(TEXT("rejected: %s"), *Reject.Reason));
			}
		}
	};
	SimClient->Start();
}

static TAutoConsoleVariable<int32> CVarIntro(TEXT("ce.Intro"), 1, TEXT("New Game plays the opening video (Data/Video/Intro.bk2) first."));

void ACEPlayerController::NewGame()
{
	TWeakObjectPtr<ACEPlayerController> Self(this);
	auto Start = [Self]
	{
		ACEPlayerController* PC = Self.Get();
		if (!PC) return;
		if (PC->FrontEnd) PC->FrontEnd->Hide();
		// The prologue opens character creation itself (the mirror); otherwise it's straight away.
		static IConsoleVariable* Prologue = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Prologue"));
		PC->bCharGenWhenReady = !(Prologue && Prologue->GetInt());
		PC->CharGenRequested = FPlatformTime::Seconds();
		PC->ServerNewGame();
	};
	// The prologue plays the intro itself (its first stage, Game.PlayBink).
	static IConsoleVariable* Prologue = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Prologue"));
	const bool bPrologue = Prologue && Prologue->GetInt();
	if (!bPrologue && FrontEnd && CVarIntro.GetValueOnGameThread() && FrontEnd->PlayMovie(TEXT("Intro.bk2"), Start)) return;
	if (bPrologue || !FrontEnd || !CVarIntro.GetValueOnGameThread()) Start();
}

void ACEPlayerController::ServerNewGame_Implementation()
{
	if (ACEGameMode* GameMode = GetWorld()->GetAuthGameMode<ACEGameMode>())
	{
		// The prologue unless it's off (ce.Prologue 0): then ce.NewGameCell.
		static IConsoleVariable* Prologue = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Prologue"));
		GameMode->NewGame(Prologue && Prologue->GetInt() ? FString() : CVarNewGameCell.GetValueOnGameThread());
	}
}

void ACEPlayerController::chargendrag(const FString& What, float X, float Y)
{
	if (!FrontEnd) return;
	if (What.Equals(TEXT("wheel"), ESearchCase::IgnoreCase)) FrontEnd->CharGenWheel(X, true);
	else if (What.Equals(TEXT("reset"), ESearchCase::IgnoreCase)) FrontEnd->CharGenKey(EKeys::BackSpace, false);
	else FrontEnd->CharGenDragBy(What.Equals(TEXT("lmb"), ESearchCase::IgnoreCase) ? EKeys::LeftMouseButton : EKeys::RightMouseButton, FVector2D(X, Y), true);
	UE_LOG(LogCommonwealth, Log, TEXT("chargendrag %s: yaw %.1f, pan %s, zoom %.2f"), *What, FrontEnd->GetCharGenYaw(), *FrontEnd->GetCharGenPan().ToString(), FrontEnd->GetCharGenZoom());
}

void ACEPlayerController::showracemenu()
{
	if (FrontEnd) FrontEnd->Show(FCEFrontEnd::EScreen::CharGen);
}

FString ACEPlayerController::ConsoleCommand(const FString& Command, bool bWriteToLog)
{
	const FString Line = Command.TrimStartAndEnd();
	if (Line.StartsWith(TEXT("ce."), ESearchCase::IgnoreCase))
	{
		FString Name, Value;
		if (!Line.Split(TEXT(" "), &Name, &Value)) Name = Line;
		if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(*Name))
		{
			Value.TrimStartAndEndInline();
			if (!Value.IsEmpty()) Var->Set(*Value, ECVF_SetByConsole);
			const FString Text = FString::Printf(TEXT("%s = %s"), *Name, *Var->GetString());
			UE_LOG(LogCommonwealth, Log, TEXT("%s"), *Text);
			ClientMessage(Text);
			return Text;
		}
	}
	return Super::ConsoleCommand(Command, bWriteToLog);
}

void ACEPlayerController::bodyshape(float Thin, float Muscular, float Large)
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn()))
	{
		FCEAppearance Look = Body->GetAppearance();
		Look.Weights = FVector3f(Thin, Muscular, Large);
		Body->ServerSetAppearance(Look);
	}
}

namespace
{
	/** The player's appearance and what character creation offers for it (false if either isn't there yet). */
	bool FaceOptions(ACEPlayerController* PC, ACECharacter*& OutBody, FCECharGenOptions& OutOptions)
	{
		OutBody = Cast<ACECharacter>(PC->GetPawn());
		UCEWorldSubsystem* World = PC->GetGameInstance() ? PC->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
		if (!OutBody || !Data) return false;
		OutOptions = CEWorld::CharGenOptions(*Data, OutBody->GetAppearance().Race.ToKey(), OutBody->GetAppearance().bFemale);
		return true;
	}
}

void ACEPlayerController::facepreset(const FString& Group, int32 Number)
{
	ACECharacter* Body = nullptr;
	FCECharGenOptions Options;
	if (!FaceOptions(this, Body, Options)) return;
	const FCECharGenFaceGroup* Found = Options.FaceGroups.FindByPredicate([&](const FCECharGenFaceGroup& G) { return G.Name.Equals(Group, ESearchCase::IgnoreCase); });
	if (!Found)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("facepreset: no group %s"), *Group);
		return;
	}
	FCEAppearance Look = Body->GetAppearance();
	CEWorld::SetFacePreset(*Found, Look, Number - 1);
	UE_LOG(LogCommonwealth, Log, TEXT("facepreset %s = %s"), *Found->Name, Found->Names.IsValidIndex(Number - 1) ? *Found->Names[Number - 1] : TEXT("Default"));
	Body->ServerSetAppearance(Look);
}

void ACEPlayerController::faceslider(int32 Index, float Value)
{
	ACECharacter* Body = nullptr;
	FCECharGenOptions Options;
	if (!FaceOptions(this, Body, Options) || !Options.FaceSliders.IsValidIndex(Index)) return;
	FCEAppearance Look = Body->GetAppearance();
	Look.SetMorph(Options.FaceSliders[Index].Key, FMath::Clamp(Value, -1.f, 1.f));
	Body->ServerSetAppearance(Look);
}

void ACEPlayerController::facesculpt(const FString& Region, float X, float Y, float Z, float RotX, float RotY, float RotZ, float Scale)
{
	ACECharacter* Body = nullptr;
	FCECharGenOptions Options;
	if (!FaceOptions(this, Body, Options)) return;
	auto Squash = [](FString S) { return S.Replace(TEXT(" "), TEXT("")).Replace(TEXT("-"), TEXT("")); };
	const FCECharGenSculptRegion* Found = Options.SculptRegions.FindByPredicate([&](const FCECharGenSculptRegion& R)
	{
		return Squash(R.Name).Equals(Squash(Region), ESearchCase::IgnoreCase) || FString::Printf(TEXT("%u"), R.Id) == Region;
	});
	if (!Found)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("facesculpt: no region %s (%d regions)"), *Region, Options.SculptRegions.Num());
		return;
	}
	FCEAppearance Look = Body->GetAppearance();
	FCEFaceRegion R;
	R.Id = Found->Id;
	R.Position = FVector3f(X, Y, Z);
	R.Rotation = FVector3f(RotX, RotY, RotZ);
	R.Scale = Scale;
	Look.SetFaceRegion(R);
	UE_LOG(LogCommonwealth, Log, TEXT("facesculpt %s"), *Found->Name);
	Body->ServerSetAppearance(Look);
}

namespace
{
	FString Squashed(const FString& S) { return S.Replace(TEXT(" "), TEXT("")).Replace(TEXT("-"), TEXT("")); }
}

void ACEPlayerController::facetint(const FString& Group, const FString& Option, float Value, int32 Colour)
{
	ACECharacter* Body = nullptr;
	FCECharGenOptions Options;
	if (!FaceOptions(this, Body, Options)) return;
	for (const FCECharGenTintGroup& G : Options.TintGroups)
	{
		if (Group != TEXT("*") && !Squashed(G.Name).Equals(Squashed(Group), ESearchCase::IgnoreCase)) continue;
		for (const FCECharGenTintOption& O : G.Options)
		{
			if (!Squashed(O.Name).Equals(Squashed(Option), ESearchCase::IgnoreCase) && G.Options.Num() > 1 && Option != TEXT("*")) continue;
			FCEAppearance Look = Body->GetAppearance();
			CEWorld::SetTint(O, Look, Value, O.Colors.IsValidIndex(Colour - 1) ? O.Colors[Colour - 1].Template : int16(-1));
			UE_LOG(LogCommonwealth, Log, TEXT("facetint %s / %s = %.2f colour %d"), *G.Name, *O.Name, Value, Colour);
			Body->ServerSetAppearance(Look);
			return;
		}
	}
	UE_LOG(LogCommonwealth, Warning, TEXT("facetint: no option %s in %s (listtints shows them)"), *Option, *Group);
}

void ACEPlayerController::skinoverlay(const FString& Name, int32 bOn)
{
	ACECharacter* Body = nullptr;
	FCECharGenOptions Options;
	if (!FaceOptions(this, Body, Options)) return;
	// Any overlay that fits, not only the ones character creation offers (scripts and presets use the others).
	UCEWorldSubsystem* World = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	FCEAppearance Look = Body->GetAppearance();
	const FLooksOverlay* Found = Data->GetLooksOverlays().FindByPredicate([&](const FLooksOverlay& O)
	{
		return O.Fits(Look.bFemale) && (Squashed(O.Name).Equals(Squashed(Name), ESearchCase::IgnoreCase) || O.Key().Equals(Name, ESearchCase::IgnoreCase)
			|| O.Id.Equals(Name, ESearchCase::IgnoreCase));
	});
	if (!Found)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("skinoverlay: no overlay %s"), *Name);
		return;
	}
	CEWorld::SetOverlay(Look, Found->Key(), bOn != 0);
	UE_LOG(LogCommonwealth, Log, TEXT("skinoverlay %s %s (%d slots: %s)"), *Found->Key(), bOn ? TEXT("on") : TEXT("off"), Found->Slots.Num(),
		Found->Slots.Num() ? *FString::Printf(TEXT("%d %s"), Found->Slots[0].Slot, *Found->Slots[0].Material) : TEXT(""));
	Body->ServerSetAppearance(Look);
}

void ACEPlayerController::openmenu(const FString& Screen, int32 Page, int32 SubPage)
{
	if (!FrontEnd) return;
	using E = FCEFrontEnd::EScreen;
	if (Screen == TEXT("mods")) { FrontEnd->ShowModSettings(FString(), 0); return; }
	if (Screen == TEXT("terminal"))
	{
		// Debug: a sample page, to see the terminal screen's look.
		FCETerminalPage Sample;
		Sample.Header = TEXT("ROBCO INDUSTRIES (TM) TERMLINK PROTOCOL");
		Sample.Body = TEXT("Debug page.");
		Sample.Items = { TEXT("First entry"), TEXT("Second entry") };
		FrontEnd->ShowTerminalPage(Sample);
		return;
	}
	const E Which = Screen == TEXT("main") ? E::MainMenu : Screen == TEXT("pause") ? E::Pause : Screen == TEXT("multiplayer") ? E::Multiplayer
		: Screen == TEXT("settings") ? E::Settings : Screen == TEXT("chargen") ? E::CharGen : Screen == TEXT("pipboy") ? E::PipBoy : E::None;
	FrontEnd->Show(Which);
	if (Which == E::PipBoy && Page >= 0) FrontEnd->ShowPipBoyPage(Page, SubPage);
}

void ACEPlayerController::hostgame(int32 Port)
{
	if (Port > 0) FCESettings::Get().HostPort = Port;
	if (FrontEnd) FrontEnd->HostGame();
}

void ACEPlayerController::joingame(const FString& Address)
{
	FCESettings::Get().JoinAddress = Address;
	if (FrontEnd) FrontEnd->JoinGame();
}

void ACEPlayerController::opentoothers()
{
	if (FrontEnd) FrontEnd->OpenToOthers();
}

void ACEPlayerController::scriptsurvey()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	const FString Summary = Scripts->SurveyNatives(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("ScriptNativeSurvey.txt")));
	TArray<FString> Lines;
	Summary.ParseIntoArrayLines(Lines);
	for (const FString& Line : Lines) UE_LOG(LogCommonwealth, Log, TEXT("scriptsurvey: %s"), *Line);
}

void ACEPlayerController::questsweep(const FString& Plugin, int32 First, int32 Count)
{
	UCEScriptSubsystem* Scripts = HasAuthority() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (Scripts) Scripts->StartQuestSweep(Plugin == TEXT("*") ? FString() : Plugin, First, Count, FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("QuestSweep.txt")));
}

void ACEPlayerController::conditionsurvey()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Scripts || !Body) return;
	// The subject: the nearest other character (an NPC speaking to the player), else the player.
	double Best = TNumericLimits<double>::Max();
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (*It == GetPawn() || It->GetScriptReference().IsNull() || It->IsDead()) continue;
		if (const double D = FVector::DistSquared(It->GetActorLocation(), GetPawn()->GetActorLocation()); D < Best) { Best = D; Body = *It; }
	}
	UE_LOG(LogCommonwealth, Log, TEXT("conditionsurvey: subject %s"), *Body->GetScriptReference().ToString());
	const FString Summary = Scripts->SurveyConditions(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("ConditionSurvey.txt")), Body->GetScriptReference(),
		[Body](const FCondition& C) { return Body->SurveyConditionValue(C); });
	UE_LOG(LogCommonwealth, Log, TEXT("conditionsurvey: %s"), *Summary);
}

void ACEPlayerController::questsurvey()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	const FString Summary = Scripts->SurveyQuests(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("QuestSurvey.txt")));
	UE_LOG(LogCommonwealth, Log, TEXT("questsurvey: written (%d characters)"), Summary.Len());
}

void ACEPlayerController::packagesurvey()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
	if (!Data) return;
	const FFormDatabase& Db = Data->GetDatabase();
	const double Start = FPlatformTime::Seconds();
	// Who uses each package: NPCs' package lists (PKID), quest aliases' (ALPC).
	TMap<FFormKey, int32> NpcUses, AliasUses;
	auto CountRefs = [&Db](uint32 Type, uint32 Tag, TMap<FFormKey, int32>& Out)
	{
		for (const FFormKey& Key : Db.GetFormsOfType(Type))
		{
			FRecordData R;
			FString Error;
			if (!Db.Read(Key, R, Error)) continue;
			for (int32 i = 0, N = R.Count(Tag); i < N; ++i)
			{
				uint32 Id = 0;
				if (R.Read(Tag, 0, Id, i)) ++Out.FindOrAdd(R.ResolveFormId(Id));
			}
		}
	};
	CountRefs(CEData::MakeTag("NPC_"), CEData::MakeTag("PKID"), NpcUses);
	CountRefs(CEData::MakeTag("QUST"), CEData::MakeTag("ALPC"), AliasUses);
	struct FRow { int32 Packages = 0, Npcs = 0, Aliases = 0; TArray<FString> Examples; TSet<FString> Inputs; };
	TMap<FString, FRow> Rows;
	int32 Total = 0;
	for (const FFormKey& Key : Db.GetFormsOfType(CEData::MakeTag("PACK")))
	{
		FPackageInfo P;
		if (!CEData::ResolvePackage(Db, Key, P) || P.Type != 18) continue;
		++Total;
		TSet<FString> Seen;
		for (const FPackageBranch& B : P.Tree)
		{
			if (!B.IsProcedure()) continue;
			Seen.Add(B.Procedure);
			for (const int32 In : B.Inputs)
			{
				const FString* InName = P.InputNames.Find(In);
				const FPackageInput* Input = P.FindInput(In);
				Rows.FindOrAdd(B.Procedure).Inputs.Add(FString::Printf(TEXT("%s:%s"), InName ? **InName : TEXT("?"), Input ? *Input->Type : TEXT("?")));
			}
		}
		for (const FString& Name : Seen)
		{
			FRow& Row = Rows.FindOrAdd(Name);
			++Row.Packages;
			Row.Npcs += NpcUses.FindRef(Key);
			Row.Aliases += AliasUses.FindRef(Key);
			if (Row.Examples.Num() < 4 && (NpcUses.FindRef(Key) || AliasUses.FindRef(Key))) Row.Examples.Add(P.EditorId);
		}
	}
	static const TSet<FString> Done = { TEXT("Sandbox"), TEXT("Patrol"), TEXT("Travel"), TEXT("ForceGreet"), TEXT("Sit"), TEXT("Sleep"), TEXT("UseIdleMarker"),
		TEXT("Follow"), TEXT("Escort"), TEXT("Accompany"), TEXT("FollowTo"), TEXT("UnlockDoors"), TEXT("LockDoors"), TEXT("Headtrack"), TEXT("KeepAnEyeOn"), TEXT("Wait"),
		TEXT("Eat"), TEXT("Find"), TEXT("UseWeapon"), TEXT("Guard"), TEXT("GuardArea"), TEXT("HoldPosition"), TEXT("Range"), TEXT("Activate"), TEXT("Flee"),
		TEXT("Acquire"), TEXT("Hover"), TEXT("Orbit") };
	Rows.ValueSort([](const FRow& A, const FRow& B) { return A.Npcs + A.Aliases != B.Npcs + B.Aliases ? A.Npcs + A.Aliases > B.Npcs + B.Aliases : A.Packages > B.Packages; });
	FString Out = FString::Printf(TEXT("%d packages (%.1f s). procedure: packages, NPC uses, alias uses, done here; examples\n"), Total, FPlatformTime::Seconds() - Start);
	for (const TPair<FString, FRow>& R : Rows)
	{
		Out += FString::Printf(TEXT("%-20s %5d %6d %5d  %s  %s\n"), *R.Key, R.Value.Packages, R.Value.Npcs, R.Value.Aliases, Done.Contains(R.Key) ? TEXT("yes") : TEXT("NO "),
			*FString::Join(R.Value.Examples, TEXT(", ")));
		Out += TEXT("      inputs: ") + FString::Join(R.Value.Inputs.Array(), TEXT(", ")) + TEXT("\n");
	}
	FFileHelper::SaveStringToFile(Out, *FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("PackageSurvey.txt")));
	UE_LOG(LogCommonwealth, Log, TEXT("packagesurvey: %d packages, %d procedures"), Total, Rows.Num());
}

void ACEPlayerController::npcpack(const FString& Who, const FString& Package)
{
	ACECharacter* Npc = nullptr;
	const FFormKey WhoKey = CEData::ParseFormKey(Who);
	double Best = TNumericLimits<double>::Max();
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (!It->IsNpc() || It->IsDead()) continue;
		if (!WhoKey.IsNull()) { if (It->GetActorReference() == WhoKey || It->GetScriptReference() == WhoKey) { Npc = *It; break; } continue; }
		const double D = GetPawn() ? FVector::DistSquared(It->GetActorLocation(), GetPawn()->GetActorLocation()) : 0.0;
		if (D < Best) { Best = D; Npc = *It; }
	}
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
	if (!Npc || !Data) { UE_LOG(LogCommonwealth, Warning, TEXT("npcpack: no NPC %s"), *Who); return; }
	FFormKey Form = CEData::ParseFormKey(Package);
	if (Form.IsNull()) Form = Data->GetDatabase().FindByEditorId(CEData::MakeTag("PACK"), Package);
	FPackageInfo P;
	FString Why;
	if (Form.IsNull() || !CEData::ResolvePackage(Data->GetDatabase(), Form, P, &Why))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("npcpack: no package %s %s"), *Package, *Why);
		return;
	}
	Npc->DebugRunPackage(P);
	UE_LOG(LogCommonwealth, Log, TEXT("npcpack: %s runs %s (%d steps)"), *Npc->GetScriptReference().ToString(), *P.EditorId, P.Tree.Num());
}

void ACEPlayerController::npcproc(const FString& Who, const FString& Procedure, const FString& Target, const FString& Values)
{
	ACECharacter* Npc = nullptr;
	const FFormKey WhoKey = CEData::ParseFormKey(Who);
	double Best = TNumericLimits<double>::Max();
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (!It->IsNpc() || It->IsDead()) continue;
		if (!WhoKey.IsNull()) { if (It->GetActorReference() == WhoKey || It->GetScriptReference() == WhoKey) { Npc = *It; break; } continue; }
		const double D = GetPawn() ? FVector::DistSquared(It->GetActorLocation(), GetPawn()->GetActorLocation()) : 0.0;
		if (D < Best) { Best = D; Npc = *It; }
	}
	if (!Npc) { UE_LOG(LogCommonwealth, Warning, TEXT("npcproc: no NPC %s"), *Who); return; }
	FPackageInfo P;
	P.EditorId = TEXT("Debug_") + Procedure;
	FPackageBranch& Root = P.Tree.AddDefaulted_GetRef();
	Root.Type = TEXT("Sequence");
	Root.ChildCount = 1;
	FPackageBranch& Step = P.Tree.AddDefaulted_GetRef();
	Step.Type = TEXT("Procedure");
	Step.Procedure = Procedure;
	auto AddInput = [&P, &Step](const FString& Name, const FString& Type) -> FPackageInput&
	{
		FPackageInput& In = P.Inputs.AddDefaulted_GetRef();
		In.Index = P.Inputs.Num() - 1;
		In.Type = Type;
		P.InputNames.Add(In.Index, Name);
		Step.Inputs.Add(In.Index);
		return In;
	};
	// Whom or what it acts on: a reference (the nearest other NPC for "near"), or the player (an empty target means
	// the player to these procedures).
	if (!Target.Equals(TEXT("none"), ESearchCase::IgnoreCase))
	{
		FPackageInput& In = AddInput(TEXT("Target"), TEXT("SingleRef"));
		In.Target.Type = FPackageTarget::Reference;
		if (Target.Equals(TEXT("player"), ESearchCase::IgnoreCase)) In.Target.Form = FFormKey(FName(TEXT("Fallout4.esm")), 0x14);
		else if (Target.Equals(TEXT("near"), ESearchCase::IgnoreCase))
		{
			double Near = TNumericLimits<double>::Max();
			for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
			{
				if (*It == Npc || !It->IsNpc() || It->IsDead()) continue;
				const double D = FVector::DistSquared(It->GetActorLocation(), Npc->GetActorLocation());
				if (D < Near) { Near = D; In.Target.Form = It->GetScriptReference(); }
			}
		}
		else In.Target.Form = CEData::ParseFormKey(Target);
	}
	FPackageInput& Where = AddInput(TEXT("Location"), TEXT("Location"));
	Where.Location.Type = FPackageLocation::NearSelf;
	Where.Location.Radius = 300;
	TArray<FString> Pairs;
	Values.ParseIntoArray(Pairs, TEXT(","));
	for (const FString& Pair : Pairs)
	{
		FString Name, Value;
		if (!Pair.Split(TEXT("="), &Name, &Value)) continue;
		const bool bFloat = Value.Contains(TEXT("."));
		FPackageInput& In = AddInput(Name.Replace(TEXT("_"), TEXT(" ")), bFloat ? TEXT("Float") : TEXT("Int"));
		In.Number = FCString::Atof(*Value);
		In.Integer = FCString::Atoi(*Value);
	}
	Npc->DebugRunPackage(P);
	UE_LOG(LogCommonwealth, Log, TEXT("npcproc: %s runs %s at %s (%d inputs)"), *Npc->GetScriptReference().ToString(), *Procedure, *Target, P.Inputs.Num());
}

bool ACEPlayerController::InputKey(const FInputKeyEventArgs& Params)
{
	++KeysHeard;
	// A custom menu that takes input has its widget hear the keys (the viewport doesn't send them here then); one that
	// reaches the controller anyway (a background window's, sent straight by presskey) goes to that menu, not to play.
	if (IsLocalController() && CustomMenus && CustomMenus->TakesInput()
		&& (Params.Event == IE_Pressed || Params.Event == IE_Released || Params.Event == IE_Repeat)
		&& CustomMenus->InputKey(Params.Key, Params.Event != IE_Released, Params.Event == IE_Repeat))
	{
		return true;
	}
	// Any other menu with the mouse (a message box, the front end's screens): its widgets get the clicks from Slate; one
	// that reaches play would attack or aim with the weapon in hand.
	if (IsLocalController() && Params.Key.IsMouseButton() && IsMenuOnScreen()) return true;
	if (Photo.bOn && IsLocalController() && PhotoModeKey(Params)) return true;
	if (Params.Event == IE_Pressed && IsLocalController() && FavoritesKey(Params.Key)) return true;
	const bool bHandled = Super::InputKey(Params);
	if ((Params.Event == IE_Pressed || Params.Event == IE_Released) && IsLocalController() && HasAuthority())
	{
		if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>()) Scripts->OnPlayerKey(CEWorld::ScanCodeOf(Params.Key), Params.Event == IE_Pressed);
	}
	return bHandled;
}

void ACEPlayerController::modaudit(const FString& Only)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	UE_LOG(LogCommonwealth, Log, TEXT("modaudit: %s"), *Scripts->AuditMods(FPaths::Combine(FCEGameData::SavedDir(), TEXT("ModAudit.txt")), Only));
}

namespace
{
	/** The script host and a quest, for the quest console commands (logs why not). */
	bool QuestCommand(ACEPlayerController& PC, const TCHAR* Command, const FString& Name, UCEScriptSubsystem*& OutScripts, FFormKey& OutQuest)
	{
		OutScripts = PC.HasAuthority() ? PC.GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		OutQuest = OutScripts ? OutScripts->FindQuest(Name) : FFormKey();
		if (!OutScripts || !OutScripts->GetQuests() || OutQuest.IsNull())
		{
			UE_LOG(LogCommonwealth, Warning, TEXT("%s: no quest '%s'%s"), Command, *Name, OutScripts && OutScripts->GetQuests() ? TEXT("") : TEXT(" (scripts aren't running here)"));
			return false;
		}
		return true;
	}
}

void ACEPlayerController::setstage(const FString& Quest, int32 Stage)
{
	UCEScriptSubsystem* Scripts; FFormKey Key;
	if (!QuestCommand(*this, TEXT("setstage"), Quest, Scripts, Key)) return;
	const bool bOk = Scripts->SetQuestStage(Key, Stage);
	UE_LOG(LogCommonwealth, Log, TEXT("setstage %s %d: %s"), *Quest, Stage, bOk ? TEXT("done") : TEXT("no such stage, or it can't be set again"));
}

void ACEPlayerController::getstage(const FString& Quest)
{
	UCEScriptSubsystem* Scripts; FFormKey Key;
	if (!QuestCommand(*this, TEXT("getstage"), Quest, Scripts, Key)) return;
	const FCEQuests& Q = *Scripts->GetQuests();
	UE_LOG(LogCommonwealth, Log, TEXT("getstage %s: %d (%s%s%s)"), *Quest, Q.GetStage(Key), Q.IsRunning(Key) ? TEXT("running") : TEXT("not running"),
		Q.IsCompleted(Key) ? TEXT(", completed") : TEXT(""), Q.IsFailed(Key) ? TEXT(", failed") : TEXT(""));
}

void ACEPlayerController::setglobal(const FString& Global, float Value)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Scripts || !Data || !HasAuthority()) { ClientMessage(TEXT("setglobal: the host's, with game data")); return; }
	FString Left, Right;
	const FFormKey Key = Global.Split(TEXT(":"), &Left, &Right) ? FFormKey(FName(*Left), FParse::HexNumber(*Right)) : Data->GetDatabase().FindByEditorId(CEData::MakeTag("GLOB"), Global);
	if (Key.IsNull()) { ClientMessage(FString::Printf(TEXT("setglobal: no global %s"), *Global)); return; }
	Scripts->SetGlobalValue(Key, Value);
	UE_LOG(LogCommonwealth, Log, TEXT("setglobal %s (%s) = %g: now %g"), *Global, *Key.ToString(), Value, Scripts->GlobalValue(Key));
}

void ACEPlayerController::watches()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	const TArray<FString> Lines = Scripts->DescribeDistanceWatches();
	UE_LOG(LogCommonwealth, Log, TEXT("watches: %d distance watches"), Lines.Num());
	for (const FString& Line : Lines) UE_LOG(LogCommonwealth, Log, TEXT("watches: %s"), *Line);
}

void ACEPlayerController::refdraw(const FString& Reference)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Ref = CEData::ParseFormKey(Reference);
	TArray<FString> Lines;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) It->DescribeReference(Ref, Lines);
	UE_LOG(LogCommonwealth, Log, TEXT("refdraw %s: disabled %d, %d lines"), *Ref.ToString(), Scripts && Scripts->IsDisabled(Ref) ? 1 : 0, Lines.Num());
	for (const FString& L : Lines) UE_LOG(LogCommonwealth, Log, TEXT("refdraw   %s"), *L);
}

void ACEPlayerController::whereami(const FString& Reference)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	const FFormKey Ref = Reference.IsEmpty() ? MyScriptReference() : CEData::ParseFormKey(Reference);
	UE_LOG(LogCommonwealth, Log, TEXT("whereami %s: %s"), *Ref.ToString(), *Scripts->DescribeWhere(Ref));
}

void ACEPlayerController::whichfile(const FString& Path)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	FDataVfs::FLocation Where;
	if (!Data->GetVfs().Locate(Path, Where))
	{
		UE_LOG(LogCommonwealth, Log, TEXT("whichfile %s: not found"), *Path);
		return;
	}
	FString Detail;
	if (Path.EndsWith(TEXT(".dds"), ESearchCase::IgnoreCase))
	{
		TArray64<uint8> Bytes;
		if (Data->GetVfs().ReadFile(Path, Bytes, Error) && Bytes.Num() >= 148)
		{
			const uint32* H = reinterpret_cast<const uint32*>(Bytes.GetData());
			const uint32 FourCC = H[21];
			const uint32 Dxgi = FourCC == 0x30315844 ? H[32] : 0; // "DX10": the extended header's format
			const ANSICHAR Cc[5] = { ANSICHAR(FourCC), ANSICHAR(FourCC >> 8), ANSICHAR(FourCC >> 16), ANSICHAR(FourCC >> 24), 0 };
			Detail = FString::Printf(TEXT("; %ux%u, %u mips, fourcc '%hs', pixel flags 0x%x, rgb bits %u, dxgi %u, %lld bytes"), H[4], H[3], H[7], Cc, H[20], H[22], Dxgi, Bytes.Num());
		}
	}
	UE_LOG(LogCommonwealth, Log, TEXT("whichfile %s: %s %s%s"), *Path, Where.bLoose ? TEXT("loose") : TEXT("archive"), *Where.Source, *Detail);
}

void ACEPlayerController::startquest(const FString& Quest)
{
	UCEScriptSubsystem* Scripts; FFormKey Key;
	if (!QuestCommand(*this, TEXT("startquest"), Quest, Scripts, Key)) return;
	UE_LOG(LogCommonwealth, Log, TEXT("startquest %s: %s"), *Quest, Scripts->StartQuest(Key) ? TEXT("started") : TEXT("didn't start"));
}

void ACEPlayerController::stopquest(const FString& Quest)
{
	UCEScriptSubsystem* Scripts; FFormKey Key;
	if (QuestCommand(*this, TEXT("stopquest"), Quest, Scripts, Key)) Scripts->GetQuests()->Stop(Key);
}

void ACEPlayerController::completequest(const FString& Quest)
{
	UCEScriptSubsystem* Scripts; FFormKey Key;
	if (QuestCommand(*this, TEXT("completequest"), Quest, Scripts, Key)) Scripts->GetQuests()->CompleteQuest(Key);
}

void ACEPlayerController::setobjectivedisplayed(const FString& Quest, int32 Objective, int32 bOn)
{
	UCEScriptSubsystem* Scripts; FFormKey Key;
	if (QuestCommand(*this, TEXT("setobjectivedisplayed"), Quest, Scripts, Key)) Scripts->GetQuests()->SetObjective(Key, Objective, FCEQuests::EObjective::Displayed, bOn != 0);
}

void ACEPlayerController::setobjectivecompleted(const FString& Quest, int32 Objective, int32 bOn)
{
	UCEScriptSubsystem* Scripts; FFormKey Key;
	if (QuestCommand(*this, TEXT("setobjectivecompleted"), Quest, Scripts, Key)) Scripts->GetQuests()->SetObjective(Key, Objective, FCEQuests::EObjective::Completed, bOn != 0);
}

void ACEPlayerController::scriptvars(const FString& Form)
{
	const UCEScriptSubsystem* Scripts = HasAuthority() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return;
	const FFormKey Key = Scripts->FindQuest(Form);
	for (const FString& Line : Scripts->DescribeScripts(Key)) UE_LOG(LogCommonwealth, Log, TEXT("scriptvars %s: %s"), *Form, *Line);
}

void ACEPlayerController::questaliases(const FString& Quest)
{
	UCEScriptSubsystem* Scripts; FFormKey Key;
	if (!QuestCommand(*this, TEXT("questaliases"), Quest, Scripts, Key)) return;
	TArray<FString> Parts;
	Scripts->GetQuests()->DescribeAliases(Key).ParseIntoArray(Parts, TEXT(" ["));
	for (const FString& Part : Parts) UE_LOG(LogCommonwealth, Log, TEXT("questaliases %s: [%s"), *Quest, *Part.TrimStartAndEnd());
	for (const FString& Line : Scripts->DescribeAliasScripts(Key)) UE_LOG(LogCommonwealth, Log, TEXT("questaliases %s: %s"), *Quest, *Line);
}

void ACEPlayerController::sqo()
{
	const UCEScriptSubsystem* Scripts = HasAuthority() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const FCEQuests* Quests = Scripts ? Scripts->GetQuests() : nullptr;
	if (!Quests) return;
	for (const TTuple<FFormKey, int32, uint8>& O : Quests->GetShownObjectives())
	{
		const uint8 Bits = O.Get<2>();
		UE_LOG(LogCommonwealth, Log, TEXT("sqo: %s (%s) stage %d: [%d] %s%s"), *Scripts->GetQuestText(O.Get<0>()), *O.Get<0>().ToString(), Quests->GetStage(O.Get<0>()),
			O.Get<1>(), *Scripts->GetQuestText(O.Get<0>(), O.Get<1>()),
			(Bits & uint8(FCEQuests::EObjective::Completed)) ? TEXT(" (completed)") : (Bits & uint8(FCEQuests::EObjective::Failed)) ? TEXT(" (failed)") : TEXT(""));
	}
}

void ACEPlayerController::scriptmissing()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	TArray<FString> Lines;
	Scripts->DescribeMissingNatives().ParseIntoArrayLines(Lines);
	for (const FString& Line : Lines) UE_LOG(LogCommonwealth, Log, TEXT("scriptmissing: %s"), *Line);
}

void ACEPlayerController::cgf(const FString& Function, const FString& A1, const FString& A2, const FString& A3, const FString& A4, const FString& A5)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	TArray<FString> Args = { A1, A2, A3, A4, A5 };
	while (Args.Num() && Args.Last().IsEmpty()) Args.Pop();
	if (!Scripts || !Scripts->CallGlobalFromConsole(Function, Args)) UE_LOG(LogCommonwealth, Warning, TEXT("cgf: no global function %s"), *Function);
}

void ACEPlayerController::cqf(const FString& Form, const FString& Function, const FString& A1, const FString& A2, const FString& A3)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts) return;
	FMcmAction Action;
	Action.Type = TEXT("CallFunction");
	// "Plugin.esp:id" too (the console's own separator), or a quest's editor ID (plugins named with spaces).
	Action.Form = Form.Replace(TEXT(":"), TEXT("|"));
	if (!Form.Contains(TEXT(":")) && !Form.Contains(TEXT("|")))
	{
		const TSharedPtr<const FCEGameData> Data = Scripts->GameData();
		const FFormKey Quest = Data ? Data->GetDatabase().FindByEditorId(CEData::MakeTag("QUST"), Form) : FFormKey();
		if (!Quest.IsNull()) Action.Form = FString::Printf(TEXT("%s|%X"), *Quest.Plugin.ToString(), Quest.LocalId);
	}
	Action.Function = Function;
	for (const FString& A : { A1, A2, A3 }) if (!A.IsEmpty()) Action.Params.Add(A);
	Scripts->McmRunActionOf(Action, FString(), TEXT("cqf"));
}

void ACEPlayerController::skin(const FString& Id)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Body || !Data) return;
	FCEAppearance Look = Body->GetAppearance();
	if (Id == TEXT("none")) Look.Skin.Reset();
	else if (const FLooksSkin* Found = Data->FindLooksSkin(Id))
	{
		Look.Skin = Found->Key();
		UE_LOG(LogCommonwealth, Log, TEXT("skin %s: skin %s, face %s, head rear %s"), *Look.Skin, *Found->Skin, *Found->Face[Look.bFemale ? 1 : 0], *Found->HeadRear[Look.bFemale ? 1 : 0]);
	}
	else
	{
		for (const FLooksSkin& S : Data->GetLooksSkins()) UE_LOG(LogCommonwealth, Log, TEXT("skin: %s (%s)"), *S.Key(), *S.Name);
		UE_LOG(LogCommonwealth, Warning, TEXT("skin: no %s"), *Id);
		return;
	}
	Body->ServerSetAppearance(Look);
}

void ACEPlayerController::tattooset(const FString& Name, float R, float G, float B, float A, float OffsetU, float OffsetV, float Size, int32 Layer)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	FCEAppearance Look = Body->GetAppearance();
	FCEOverlay* Found = Look.Overlays.FindByPredicate([&](const FCEOverlay& O) { return O.Key.EndsWith(TEXT("|") + Name, ESearchCase::IgnoreCase) || O.Key == Name; });
	if (!Found)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("tattooset: %s isn't worn"), *Name);
		return;
	}
	Found->Tint = FLinearColor(R, G, B, A);
	Found->Offset = FVector2f(OffsetU, OffsetV);
	Found->Scale = FVector2f(Size, Size);
	Found->Priority = Layer;
	Body->ServerSetAppearance(Look);
}

void ACEPlayerController::bodymorph(const FString& Name, float Value)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	FCEAppearance Look = Body->GetAppearance();
	if (Name == TEXT("*")) Look.BodyMorphs.Reset();
	else Look.SetBodyMorph(Name.Replace(TEXT("_"), TEXT(" ")), Value);
	Body->ServerSetAppearance(Look);
}

void ACEPlayerController::looksmenupreset(const FString& Name)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Body || !Data) return;
	const FString Wanted = Name.Replace(TEXT("_"), TEXT(" "));
	const FLooksPreset* Found = Data->GetLooksPresets().FindByPredicate([&](const FLooksPreset& P) { return P.Name.Contains(Wanted); });
	if (!Found)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("looksmenupreset: none named like %s (%d presets)"), *Wanted, Data->GetLooksPresets().Num());
		return;
	}
	FCEAppearance Look = Body->GetAppearance();
	if (Look.bFemale != (Found->Gender == 1)) UE_LOG(LogCommonwealth, Warning, TEXT("looksmenupreset: %s is for the other sex"), *Found->Name);
	Look = CEWorld::ApplyLooksPreset(*Data, Look, *Found);
	UE_LOG(LogCommonwealth, Log, TEXT("looksmenupreset %s: %d head parts, %d tints, %d body morphs, %d overlays"), *Found->Name, Look.HeadParts.Num(),
		Look.Tints.Num(), Look.BodyMorphs.Num(), Look.Overlays.Num());
	for (const FCEFormRef& Part : Look.HeadParts)
	{
		FRecordData Record;
		const bool bRead = Data->GetDatabase().Read(Part.ToKey(), Record, Error);
		UE_LOG(LogCommonwealth, Log, TEXT("  head part %s %s type %d"), *Part.ToKey().ToString(), bRead ? *Record.GetString(CEData::MakeTag("EDID")) : TEXT("?"),
			CEWorld::HeadPartType(*Data, Part.ToKey()));
	}
	Body->ServerSetAppearance(Look);
}

namespace
{
	/** An item by editor ID (any item type) or "Plugin.esp|hexid"; null if neither finds one. */
	FFormKey FindItem(const FCEGameData& Data, const FString& Name)
	{
		if (Name.Contains(TEXT("|"))) return CEData::ParseLooksForm(Name);
		// Plugin.esm:00ABCD, as the other console commands take forms.
		FString Plugin, Id;
		if (Name.Split(TEXT(":"), &Plugin, &Id) && Plugin.Contains(TEXT("."))) return FFormKey(FName(*Plugin), FParse::HexNumber(*Id) & 0xFFFFFF);
		for (const char* Type : { "WEAP", "ARMO", "ALCH", "AMMO", "MISC", "NOTE", "KEYM", "BOOK", "SPEL", "ENCH", "INGR" })
		{
			const uint32 Tag = uint32(uint8(Type[0])) | (uint32(uint8(Type[1])) << 8) | (uint32(uint8(Type[2])) << 16) | (uint32(uint8(Type[3])) << 24);
			const FFormKey Found = Data.GetDatabase().FindByEditorId(Tag, Name);
			if (!Found.IsNull()) return Found;
		}
		return FFormKey();
	}
}

void ACEPlayerController::additem(const FString& Item, int32 Count)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	const FFormKey Form = Data ? FindItem(*Data, Item) : FFormKey();
	if (Form.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("additem: no item %s"), *Item); return; }
	ServerAddItem(FCEFormRef(Form), Count);
}

void ACEPlayerController::ServerAddItem_Implementation(FCEFormRef Item, int32 Count)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	if (Count >= 0) Body->AddItem(Item.ToKey(), FMath::Min(Count, 100000));
	else Body->RemoveItem(Item.ToKey(), -Count);
}

void ACEPlayerController::removeitem(const FString& Item, int32 Count)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	const FFormKey Form = Data ? FindItem(*Data, Item) : FFormKey();
	if (!Form.IsNull()) ServerAddItem(FCEFormRef(Form), -FMath::Max(Count, 1));
}

void ACEPlayerController::talkto(const FString& Reference)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Ref = CEData::ParseFormKey(Reference);
	if (!Scripts || Ref.IsNull() || !HasAuthority()) return;
	UE_LOG(LogCommonwealth, Log, TEXT("talkto: %s"), *Ref.ToString());
	Scripts->OnActivated(Ref, MyScriptReference());
	Scripts->Greet(Ref, nullptr);
}

void ACEPlayerController::sayinfo(const FString& Reference, const FString& Info)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Ref = CEData::ParseFormKey(Reference), Line = CEData::ParseFormKey(Info);
	if (!Scripts || Ref.IsNull() || Line.IsNull() || !HasAuthority()) return;
	UE_LOG(LogCommonwealth, Log, TEXT("sayinfo: %s says %s"), *Ref.ToString(), *Line.ToString());
	Scripts->SayLineNow(Ref, Line);
}

void ACEPlayerController::equipitem(const FString& Item)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	const FFormKey Form = Data ? FindItem(*Data, Item) : FFormKey();
	if (Form.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("equipitem: no item %s"), *Item); return; }
	// The host's console puts on anything (non-playable items too, as scripts do); a client's asks as a player.
	if (Body && Body->HasAuthority())
	{
		if (!Body->EquipItem(Form, &Error)) UE_LOG(LogCommonwealth, Warning, TEXT("equipitem: %s"), *Error);
	}
	else if (Body) Body->ServerEquipItem(FCEFormRef(Form), true);
}

void ACEPlayerController::animflavor(const FString& Keyword, const FString& Reference)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Data || !HasAuthority()) return;
	const FFormKey Flavor = Keyword.Equals(TEXT("none"), ESearchCase::IgnoreCase) ? FFormKey()
		: Keyword.Contains(TEXT(":")) ? CEData::ParseFormKey(Keyword) : Data->GetDatabase().FindByEditorId(CEData::MakeTag("KYWD"), Keyword);
	ACECharacter* Body = Reference.IsEmpty() ? Cast<ACECharacter>(GetPawn()) : nullptr;
	if (!Reference.IsEmpty())
	{
		const FFormKey Ref = CEData::ParseFormKey(Reference);
		for (TActorIterator<ACECharacter> It(GetWorld()); It && !Body; ++It) if (It->GetScriptReference() == Ref) Body = *It;
	}
	if (!Body) { UE_LOG(LogCommonwealth, Warning, TEXT("animflavor: no character %s"), *Reference); return; }
	Body->SetAnimFlavor(Flavor);
}

void ACEPlayerController::unequipitem(const FString& Item)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	const FFormKey Form = Data ? FindItem(*Data, Item) : FFormKey();
	if (Body && !Form.IsNull()) Body->ServerEquipItem(FCEFormRef(Form), false);
}

void ACEPlayerController::inv()
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Body || !Data) return;
	for (const FCEInventoryItem& Item : Body->GetInventory())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("inv: %s x%d %s%s"), *Data->GetDisplayName(Item.Item.ToKey()), Item.Count, *Item.Item.ToKey().ToString(),
			Body->IsEquipped(Item.Item.ToKey()) ? TEXT(" (equipped)") : TEXT(""));
	}
	UE_LOG(LogCommonwealth, Log, TEXT("inv: %d entries; weapon %s %s"), Body->GetInventory().Num(), *Body->GetEquippedWeapon().ToString(),
		Body->IsWeaponDrawn() ? TEXT("drawn") : TEXT("holstered"));
}

void ACEPlayerController::drawweapon(int32 bDrawn)
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->ServerSetWeaponDrawn(bDrawn != 0);
}

void ACEPlayerController::headpart(int32 Type, const FString& Part)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Body || !Data) return;
	FCEAppearance Look = Body->GetAppearance();
	// "Plugin.esp|id", or "Plugin.esp:id" (scripted runs split commands at '|').
	FString Form = Part;
	if (!Form.Contains(TEXT("|"))) Form.ReplaceInline(TEXT(":"), TEXT("|"));
	CEWorld::SetHeadPart(*Data, Look, uint8(Type), Part == TEXT("none") ? FFormKey() : CEData::ParseLooksForm(Form));
	Body->ServerSetAppearance(Look);
}

void ACEPlayerController::unequipall()
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	FCEAppearance Look = Body->GetAppearance();
	Look.Worn.Reset();
	Body->ServerSetAppearance(Look);
}

void ACEPlayerController::sexchange()
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Body || !Data)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("sexchange: %s"), Body ? TEXT("the game data isn't loaded yet") : TEXT("no body"));
		return;
	}
	FCEAppearance Look = Body->GetAppearance();
	Look.bFemale = !Look.bFemale;
	const FCECharGenOptions Options = CEWorld::CharGenOptions(*Data, Look.Race.ToKey(), Look.bFemale);
	if (Options.Presets.Num()) Look = CEWorld::ApplyPreset(*Data, Look, Options.Presets[0].Form);
	UE_LOG(LogCommonwealth, Log, TEXT("sexchange: now %s"), Look.bFemale ? TEXT("female") : TEXT("male"));
	Body->ServerSetAppearance(Look);
}

void ACEPlayerController::listtints(const FString& Filter)
{
	ACECharacter* Body = nullptr;
	FCECharGenOptions Options;
	if (!FaceOptions(this, Body, Options)) return;
	for (const FCECharGenTintGroup& G : Options.TintGroups)
	{
		FString Line;
		for (const FCECharGenTintOption& O : G.Options) Line += FString::Printf(TEXT(" [%s%s, %d colours]"), *O.Name, Body->GetAppearance().FindTint(O.Index) ? TEXT(" on") : TEXT(""), O.Colors.Num());
		UE_LOG(LogCommonwealth, Log, TEXT("Tint group %s:%s"), *G.Name, *Line);
	}
	int32 Shown = 0;
	for (const FCECharGenOverlay& O : Options.Overlays)
	{
		if (!Filter.IsEmpty() && !O.Name.Contains(Filter) && !O.Key.Contains(Filter)) continue;
		if (++Shown > 40) break;
		UE_LOG(LogCommonwealth, Log, TEXT("Overlay %s (%s)"), *O.Name, *O.Key);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("%d tint groups, %d overlays on offer"), Options.TintGroups.Num(), Options.Overlays.Num());
}

void ACEPlayerController::ToggleMenu()
{
	if (!FrontEnd || FrontEnd->IsMessageBoxOpen()) return; // a message box is answered with its buttons
	switch (FrontEnd->GetScreen())
	{
	case FCEFrontEnd::EScreen::None: FrontEnd->Show(FCEFrontEnd::EScreen::Pause); break;
	case FCEFrontEnd::EScreen::MainMenu: break; // nowhere to go back to
	case FCEFrontEnd::EScreen::Setup: break;
	case FCEFrontEnd::EScreen::Multiplayer:
	case FCEFrontEnd::EScreen::NewGame:
	case FCEFrontEnd::EScreen::Load:
	case FCEFrontEnd::EScreen::Settings: FrontEnd->Back(); break;
	case FCEFrontEnd::EScreen::ModSettings: FrontEnd->ModSettingsBack(); break;
	default: FrontEnd->Hide(); break;
	}
}

void ACEPlayerController::gamehour(float Hour) { ServerSkyCommand(TEXT("gamehour"), FString::SanitizeFloat(Hour)); }
void ACEPlayerController::timescale(float Scale) { ServerSkyCommand(TEXT("timescale"), FString::SanitizeFloat(Scale)); }
void ACEPlayerController::fw(const FString& Weather) { ServerSkyCommand(TEXT("fw"), Weather); }
void ACEPlayerController::sw(const FString& Weather) { ServerSkyCommand(TEXT("sw"), Weather); }
void ACEPlayerController::weather() { ServerSkyCommand(TEXT("weather"), FString()); }
void ACEPlayerController::godrayssurvey()
{
	for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) It->SurveyGodRays();
}
void ACEPlayerController::blast(float Damage, float Radius)
{
	if (!HasAuthority()) { ClientMessage(TEXT("blast: the host's")); return; }
	FVector From;
	FRotator Facing;
	GetPlayerViewPoint(From, Facing);
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEBlastCommand), false, GetPawn());
	if (!GetWorld()->LineTraceSingleByChannel(Hit, From, From + Facing.Vector() * 5000.0, ECC_Visibility, Params))
	{
		// Nothing in view (the sky): where the player stands.
		Hit = FHitResult();
		Hit.ImpactPoint = Hit.Location = GetPawn() ? GetPawn()->GetActorLocation() : From;
	}
	UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this);
	if (!Breaking) return;
	Breaking->DamageAt(Hit, Damage, Cast<ACECharacter>(GetPawn()));
	Breaking->DamageInRadius(Hit.ImpactPoint, Radius * 0.4f, Radius, Damage, Cast<ACECharacter>(GetPawn()));
	ClientMessage(FString::Printf(TEXT("blast: %.0f at %s"), Damage, *Hit.ImpactPoint.ToCompactString()));
	UE_LOG(LogCommonwealth, Log, TEXT("blast: %.0f (radius %.0f) at %s on %s"), Damage, Radius, *Hit.ImpactPoint.ToCompactString(), *GetNameSafe(Hit.GetActor()));
}

void ACEPlayerController::setup(const FString& Which)
{
	if (FrontEnd) FrontEnd->PlaySetup(Which.TrimStartAndEnd().Equals(TEXT("base"), ESearchCase::IgnoreCase));
}

void ACEPlayerController::worldweather(const FString& Mode) { ServerSkyCommand(TEXT("worldweather"), Mode); }
void ACEPlayerController::FOV(float World)
{
	FCESettings& Settings = FCESettings::Get();
	IConsoleVariable* Arms = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Camera.FirstPersonFOV"));
	// fov <degrees> sets it; fov -1 goes back to the game's own (its ini files); fov alone shows it.
	if (World != 0.f)
	{
		Settings.FieldOfView = World < 0.f ? 0.f : FMath::Clamp(World, 50.f, 130.f);
		Settings.Save();
	}
	const FString Text = FString::Printf(TEXT("fov: world %s, first person (arms, weapon) %s"), Settings.FieldOfView > 0.f ? *FString::Printf(TEXT("%.0f"), Settings.FieldOfView) : TEXT("the game's"),
		Arms && Arms->GetFloat() > 0.f ? *FString::Printf(TEXT("%.0f"), Arms->GetFloat()) : TEXT("the game's"));
	UE_LOG(LogCommonwealth, Log, TEXT("%s"), *Text);
	ClientMessage(Text);
}

void ACEPlayerController::pos()
{
	const APawn* Body = GetPawn();
	const FVector Where = Body ? Body->GetActorLocation() : FVector::ZeroVector;
	const FVector3f Game = CEWorld::ToGamePosition(Where);
	const ACharacter* Walker = Cast<ACharacter>(Body);
	const FString Text = FString::Printf(TEXT("pos: game %.0f, %.0f, %.0f (Unreal %s)%s"), Game.X, Game.Y, Game.Z, *Where.ToCompactString(),
		Walker ? *FString::Printf(TEXT(", movement mode %d, collision %d"), int32(Walker->GetCharacterMovement()->MovementMode.GetValue()), Walker->GetActorEnableCollision()) : TEXT(""));
	FString Below;
	for (const ECollisionChannel Channel : { ECC_Visibility, ECC_Pawn })
	{
		FCollisionQueryParams Params(TEXT("pos"), true, Body);
		TArray<FHitResult> Hits;
		GetWorld()->LineTraceMultiByChannel(Hits, Where + FVector(0, 0, 500), Where - FVector(0, 0, 20000), Channel, Params);
		Below += Channel == ECC_Pawn ? TEXT("; pawn-blocking below:") : TEXT("; visible below:");
		for (const FHitResult& Hit : Hits)
		{
			Below += FString::Printf(TEXT(" %s.%s@%.0f"), Hit.GetActor() ? *Hit.GetActor()->GetName() : TEXT("?"), Hit.GetComponent() ? *Hit.GetComponent()->GetName() : TEXT("?"), Hit.ImpactPoint.Z);
		}
		FHitResult Single;
		if (GetWorld()->LineTraceSingleByChannel(Single, Where + FVector(0, 0, 500), Where - FVector(0, 0, 20000), Channel, Params))
		{
			Below += FString::Printf(TEXT(" [first block %s.%s@%.0f]"), Single.GetActor() ? *Single.GetActor()->GetName() : TEXT("?"), Single.GetComponent() ? *Single.GetComponent()->GetName() : TEXT("?"), Single.ImpactPoint.Z);
		}
	}
	UE_LOG(LogCommonwealth, Log, TEXT("%s%s"), *Text, *Below);
	ClientMessage(Text);
}

void ACEPlayerController::drifts()
{
	FString Text = TEXT("Drifts: not outside");
	for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) Text = It->DescribeDrifts();
	UE_LOG(LogCommonwealth, Log, TEXT("%s"), *Text);
	ClientMessage(Text);
}

void ACEPlayerController::coc(const FString& Cell) { ServerSkyCommand(TEXT("coc"), Cell); }
void ACEPlayerController::cow(const FString& World, int32 X, int32 Y) { ServerSkyCommand(TEXT("cow"), FString::Printf(TEXT("%s %d %d"), *World, X, Y)); }

void ACEPlayerController::ServerSkyCommand_Implementation(const FString& Command, const FString& Argument)
{
	ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
	if (!State)
	{
		return;
	}
	FString Message;
	ACEGameMode* GameMode = GetWorld()->GetAuthGameMode<ACEGameMode>();
	if (Command == TEXT("coc") || Command == TEXT("cow"))
	{
		TArray<FString> Parts;
		Argument.ParseIntoArrayWS(Parts);
		Message = !GameMode ? TEXT("No game mode")
			: Command == TEXT("coc") ? (Parts.Num() >= 1 ? GameMode->CenterOnCell(Parts[0]) : TEXT("coc <cell>"))
			: Parts.Num() >= 3 ? GameMode->CenterOnWorld(Parts[0], FCString::Atoi(*Parts[1]), FCString::Atoi(*Parts[2])) : TEXT("cow <worldspace> <x> <y>");
	}
	else if (Command == TEXT("gamehour"))
	{
		State->SetGameHour(FCString::Atof(*Argument));
		Message = State->DescribeSky();
	}
	else if (Command == TEXT("timescale"))
	{
		State->SetTimeScale(FCString::Atof(*Argument));
		Message = State->DescribeSky();
	}
	else if (Command == TEXT("worldweather"))
	{
		if (!Argument.TrimStartAndEnd().IsEmpty()) State->SetWorldWeather(uint8(ParseWorldWeather(Argument.TrimStartAndEnd().ToLower())));
		Message = FString::Printf(TEXT("World weather: %s; %s"), WorldWeatherName(ECEWorldWeather(State->GetWorldWeather())), *State->DescribeSky());
	}
	else if (Command == TEXT("fw") || Command == TEXT("sw"))
	{
		State->ForceWeather(Argument.TrimStartAndEnd(), Command == TEXT("sw"), Message);
	}
	else
	{
		Message = State->DescribeSky();
	}
	UE_LOG(LogCommonwealth, Log, TEXT("%s %s: %s"), *Command, *Argument, *Message);
	ClientShowMessage(Message);
}

void ACEPlayerController::ClientShowMessage_Implementation(const FString& Text)
{
	ClientMessage(Text);
	if (GEngine)
	{
		GEngine->AddOnScreenDebugMessage(-1, 6.f, FColor::White, Text);
	}
}

void ACEPlayerController::tcl()
{
	ServerToggleNoClip();
}

void ACEPlayerController::tgm()
{
	IConsoleVariable* God = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Combat.God"));
	if (!God) return;
	God->Set(!God->GetBool(), ECVF_SetByConsole);
	ClientNotification(God->GetBool() ? TEXT("God mode on") : TEXT("God mode off"));
}

void ACEPlayerController::playidle(const FString& Idle)
{
	ServerPlayIdle(Idle);
}

void ACEPlayerController::stopidle()
{
	ServerPlayIdle(FString());
}

void ACEPlayerController::action(const FString& Action)
{
	ServerAction(Action);
}

void ACEPlayerController::ServerAction_Implementation(const FString& Action)
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->PlayAction(Action);
}

void ACEPlayerController::activate()
{
	// From the body's eyes along the aim (not a debug third-person camera's position).
	FVector Eyes;
	FRotator View;
	GetPlayerViewPoint(Eyes, View);
	if (GetPawn())
	{
		FRotator Unused;
		GetPawn()->GetActorEyesViewPoint(Eyes, Unused);
		View = GetControlRotation();
	}
	ServerActivate(Eyes, View.Vector());
}

void ACEPlayerController::ServerPlayIdle_Implementation(const FString& Idle)
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->PlayIdle(Idle);
}

void ACEPlayerController::ServerToggleNoClip_Implementation()
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn()))
	{
		Body->SetNoClip(!Body->IsNoClip());
		UE_LOG(LogCommonwealth, Log, TEXT("No-clip %s"), Body->IsNoClip() ? TEXT("on") : TEXT("off"));
	}
}

void ACEPlayerController::ServerActivate_Implementation(FVector_NetQuantize Start, FVector_NetQuantizeNormal Direction)
{
	ACEGameMode* GameMode = GetWorld() ? GetWorld()->GetAuthGameMode<ACEGameMode>() : nullptr;
	// Don't trust a client's start point far from its own body.
	if (GameMode && GetPawn() && FVector::Dist(Start, GetPawn()->GetActorLocation()) <= 300.f)
	{
		GameMode->Activate(this, Start, Direction);
	}
	else if (GameMode && GetPawn())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Activate: refused, start %s is %.0f cm from the body"), *Start.ToString(), FVector::Dist(Start, GetPawn()->GetActorLocation()));
	}
}

void ACEPlayerController::perkchoices(const FString& Reference, int32 Choose)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Target = Reference.Equals(TEXT("placed"), ESearchCase::IgnoreCase) ? LastPlaced : CEData::ParseFormKey(Reference);
	if (!Scripts || Target.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("perkchoices: no reference %s"), *Reference); return; }
	const TArray<UCEScriptSubsystem::FPerkActivateChoice> Choices = Scripts->GetPerkActivateChoices(MyScriptReference(), Target);
	for (int32 i = 0; i < Choices.Num(); ++i)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("perkchoices: %d '%s' (perk %s entry %d, flags %d)"), i, *Choices[i].Label, *Choices[i].Perk.ToString(), Choices[i].EntryId, Choices[i].Flags);
	}
	if (Choices.IsEmpty()) UE_LOG(LogCommonwealth, Log, TEXT("perkchoices: none on %s"), *Target.ToString());
	if (Choices.IsValidIndex(Choose)) ServerPerkActivate(FCEFormRef(Target), FCEFormRef(Choices[Choose].Perk), Choices[Choose].EntryId);
}

void ACEPlayerController::ServerPerkActivate_Implementation(FCEFormRef Target, FCEFormRef Perk, int32 EntryId)
{
	// (Perks and their conditions are the scripts' player's: the host's own.)
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	// (The calling player's: a friend's perks for a friend.)
	if (!Scripts || EntryId < 0 || EntryId > MAX_uint16) return;
	Scripts->RunPerkActivateChoice(MyScriptReference(), Target.ToKey(), Perk.ToKey(), uint16(EntryId));
}

void ACEPlayerController::ServerAskRollover_Implementation(FCEFormRef Target)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Looked = Target.ToKey();
	if (!Scripts || Looked.IsNull()) return;
	TArray<FCENetPerkChoice> Choices;
	for (const UCEScriptSubsystem::FPerkActivateChoice& C : Scripts->GetPerkActivateChoices(MyScriptReference(), Looked))
	{
		FCENetPerkChoice& N = Choices.AddDefaulted_GetRef();
		N.Perk = FCEFormRef(C.Perk);
		N.EntryId = C.EntryId;
		N.Label = C.Label;
		N.Flags = uint8(C.Flags);
	}
	ClientRolloverInfo(Target, Scripts->GetReferenceItems(Looked).IsEmpty(), Choices);
}

void ACEPlayerController::ClientRolloverInfo_Implementation(FCEFormRef Target, bool bEmpty, const TArray<FCENetPerkChoice>& Choices)
{
	RolloverInfo.Target = Target.ToKey();
	RolloverInfo.bEmpty = bEmpty;
	RolloverInfo.Choices = Choices;
	RolloverInfo.At = GetWorld()->GetTimeSeconds();
}

const ACEPlayerController::FRolloverInfo* ACEPlayerController::RolloverInfoFor(const FFormKey& Target)
{
	if (Target.IsNull()) { RolloverAsked = FFormKey(); return nullptr; }
	const double Now = GetWorld()->GetTimeSeconds();
	if (Target != RolloverAsked || Now - RolloverAskedAt > 2.0)
	{
		RolloverAsked = Target;
		RolloverAskedAt = Now;
		ServerAskRollover(FCEFormRef(Target));
	}
	return RolloverInfo.Target == Target ? &RolloverInfo : nullptr;
}

void ACEPlayerController::ServerReceiveFrame_Implementation(const TArray<uint8>& Frame)
{
	if (ACEGameMode* GameMode = GetWorld() ? GetWorld()->GetAuthGameMode<ACEGameMode>() : nullptr)
	{
		GameMode->ReceiveFrame(this, Frame);
	}
}

void ACEPlayerController::ClientReceiveFrame_Implementation(const TArray<uint8>& Frame)
{
	TArray<uint8> Message;
	if (SimClient && Assembler.Add(Frame, Message))
	{
		SimClient->OnMessage(Message);
	}
}

void ACEPlayerController::SendMessageToClient(const TArray<uint8>& Message)
{
	for (const TArray<uint8>& Frame : CESim::SplitFrames(Message))
	{
		ClientReceiveFrame(Frame);
	}
}

void ACEPlayerController::uitree(const FString& Which, const FString& Path, int32 Depth)
{
	// "hud", "pipboy", or "movie:Interface/Some.swf" (any movie from the game's data, fresh).
	TSharedPtr<CEUI::FSwfNode> Root;
	if (Which.StartsWith(TEXT("movie:")))
	{
		const TSharedPtr<CEUI::FSwfLibrary> Library = CEInterface::GetLibrary(GetGameInstance());
		if (const TSharedPtr<const CEUI::FSwfMovie> Movie = Library ? Library->Load(Which.Mid(6)) : nullptr) Root = CEUI::FSwfNode::Create(Movie, 0);
	}
	else if (Which.Equals(TEXT("container"), ESearchCase::IgnoreCase)) Root = FrontEnd ? FrontEnd->GetContainerRoot() : nullptr;
	else if (Which.StartsWith(TEXT("custom:")))
	{
		// An open custom (Flash) menu's stage, by name: "custom:ExamineMenu".
		if (CEUI::As3::FMoviePlayer* Movie = CustomMenus ? CustomMenus->GetPlayer(Which.Mid(7)) : nullptr) Root = Movie->GetStageNode();
	}
	else Root = Which.Equals(TEXT("hud"), ESearchCase::IgnoreCase) ? (Hud ? Hud->GetRoot() : nullptr) : (FrontEnd ? FrontEnd->GetPipBoyRoot() : nullptr);
	// "classes": the movie's linkage class names.
	if (Root && Path.Equals(TEXT("classes"), ESearchCase::IgnoreCase))
	{
		if (const TSharedPtr<const CEUI::FSwfMovie> Movie = Root->GetMovieRef())
		{
			for (const TPair<FString, uint16>& Class : Movie->Classes) UE_LOG(LogCommonwealth, Log, TEXT("uitree: class %s (%d)"), *Class.Key, Class.Value);
		}
		return;
	}
	// "class:Name" describes a fresh instance of a linkage class from the movie.
	TSharedPtr<CEUI::FSwfNode> Made;
	if (Root && Path.StartsWith(TEXT("class:")))
	{
		Made = CEUI::FSwfNode::CreateClass(Root->GetMovieRef(), Path.Mid(6));
		// The Pip-Boy's classes are in the page's movie.
		if (!Made) if (CEUI::FSwfNode* Page = Root->Find(TEXT("Page"))) Made = CEUI::FSwfNode::CreateClass(Page->GetMovieRef(), Path.Mid(6));
	}
	CEUI::FSwfNode* Node = Made ? Made.Get() : Root ? (Path.IsEmpty() ? Root.Get() : Root->Find(Path)) : nullptr;
	if (!Node)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("uitree: no %s%s%s"), *Which, Path.IsEmpty() ? TEXT("") : TEXT(" "), *Path);
		return;
	}
	TArray<FString> Lines;
	Node->Describe(Lines, Depth);
	for (const FString& Line : Lines) UE_LOG(LogCommonwealth, Log, TEXT("uitree: %s"), *Line);
}

void ACEPlayerController::ClientQuestNotice_Implementation(const FCEQuestNotice& Notice)
{
	Journal.Apply(Notice);
	if (Hud) Hud->PushQuest(Notice);
	if (FrontEnd) FrontEnd->OnJournalChanged();
}

void ACEPlayerController::ClientMessageBox_Implementation(int32 Id, const FString& Title, const FString& Text, const TArray<FString>& Buttons)
{
	if (FrontEnd) FrontEnd->ShowMessageBox(Id, Title, Text, Buttons);
	else ServerMessageBoxChosen(Id, 0);
}

void ACEPlayerController::ServerMessageBoxChosen_Implementation(int32 Id, int32 Button)
{
	if (ACEGameMode* GameMode = GetWorld() ? GetWorld()->GetAuthGameMode<ACEGameMode>() : nullptr) GameMode->MessageBoxChosen(Id, Button);
}

void ACEPlayerController::ClientTerminalPage_Implementation(const FCETerminalPage& Page)
{
	if (FrontEnd) FrontEnd->ShowTerminalPage(Page);
}

void ACEPlayerController::ServerTerminalChoose_Implementation(const FCEFormRef& Reference, const FCEFormRef& Root, const FCEFormRef& Terminal, int32 ItemId)
{
	if (ACEGameMode* GameMode = GetWorld() ? GetWorld()->GetAuthGameMode<ACEGameMode>() : nullptr)
	{
		GameMode->TerminalRequest(this, Reference.ToKey(), Root.ToKey(), Terminal.ToKey(), ItemId);
	}
}

void ACEPlayerController::termpick(int32 Row)
{
	if (!FrontEnd || !FrontEnd->TerminalPick(Row)) UE_LOG(LogCommonwealth, Log, TEXT("termpick: no terminal line %d"), Row);
}

void ACEPlayerController::termback()
{
	if (FrontEnd) FrontEnd->TerminalBack();
}

void ACEPlayerController::msgbox(int32 Index)
{
	if (!FrontEnd || !FrontEnd->ChooseMessageBoxButton(Index)) UE_LOG(LogCommonwealth, Log, TEXT("msgbox: no message box open with a button %d"), Index);
}

void ACEPlayerController::custommenu(const FString& Name, const FString& Path, int32 Flags)
{
	if (!CustomMenus) return;
	if (Name.Equals(TEXT("close"), ESearchCase::IgnoreCase))
	{
		if (CustomMenus->Close(Path)) ServerMenuClosed(Path);
		return;
	}
	UCEScriptSubsystem* Scripts = HasAuthority() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (Path.IsEmpty() && Scripts && Scripts->FindCustomMenu(Name) && Scripts->OpenMenu)
	{
		Scripts->OpenMenu(Name);
		return;
	}
	if (Path.IsEmpty())
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("custommenu: %s isn't registered (give its movie's path)"), *Name);
		return;
	}
	ClientOpenCustomMenu(Name, Path, Flags, 6);
}

void ACEPlayerController::custommenukey(const FString& Name, int32 KeyCode)
{
	if (CustomMenus) CustomMenus->DebugKey(Name, KeyCode);
}

void ACEPlayerController::custommenutext(const FString& Name, const FString& Text)
{
	if (CustomMenus) CustomMenus->DebugText(Name, Text);
}

void ACEPlayerController::uiwidgets(int32 Depth)
{
	UGameViewportClient* Viewport = GetWorld() ? GetWorld()->GetGameViewport() : nullptr;
	const TSharedPtr<SWidget> Top = Viewport ? Viewport->GetGameViewportWidget() : nullptr;
	if (!Top) return;
	TFunction<void(const TSharedRef<SWidget>&, int32)> Dump = [&](const TSharedRef<SWidget>& W, int32 Level)
	{
		const FGeometry& G = W->GetTickSpaceGeometry();
		UE_LOG(LogCommonwealth, Log, TEXT("uiwidgets: %s%s %s size %s at %s opacity %.2f"), *FString::ChrN(Level * 2, TEXT(' ')), *W->GetTypeAsString(),
			*W->GetVisibility().ToString(), *G.GetLocalSize().ToString(), *G.GetAbsolutePosition().ToString(), W->GetRenderOpacity());
		if (Level >= Depth) return;
		FChildren* Children = W->GetChildren();
		for (int32 i = 0; Children && i < Children->Num(); ++i) Dump(Children->GetChildAt(i), Level + 1);
	};
	// From the viewport's window down: the game viewport widget's siblings (overlays) are where menus go.
	TSharedPtr<SWidget> Root = Top;
	while (Root->GetParentWidget().IsValid()) Root = Root->GetParentWidget();
	Dump(Root.ToSharedRef(), 0);
}

void ACEPlayerController::custommenudump(const FString& Name, int32 Depth)
{
	CEUI::As3::FMoviePlayer* MenuPlayer = CustomMenus ? CustomMenus->GetPlayer(Name) : nullptr;
	const TSharedPtr<CEUI::FSwfNode> Stage = MenuPlayer ? MenuPlayer->GetStageNode() : nullptr;
	if (!Stage) { UE_LOG(LogCommonwealth, Log, TEXT("custommenudump: %s isn't open"), *Name); return; }
	TFunction<void(const CEUI::FSwfNode&, int32)> Dump = [&](const CEUI::FSwfNode& Node, int32 Level)
	{
		const FVector2f P = Node.GetPosition(), S = Node.GetScale();
		UE_LOG(LogCommonwealth, Log, TEXT("custommenudump: %s%s%s alpha %.2f at (%.0f, %.0f) scale (%.2f, %.2f), %d children"), *FString::ChrN(Level * 2, TEXT(' ')),
			Node.GetName().IsEmpty() ? TEXT("<unnamed>") : *Node.GetName(), Node.IsVisible() ? TEXT("") : TEXT(" HIDDEN"), Node.GetAlpha(), P.X, P.Y, S.X, S.Y, Node.GetChildren().Num());
		if (Level >= Depth) return;
		for (const TSharedPtr<CEUI::FSwfNode>& Child : Node.GetChildren()) if (Child) Dump(*Child, Level + 1);
	};
	Dump(*Stage, 0);
}

void ACEPlayerController::custommenuclick(const FString& Name, float X, float Y, int32 Right)
{
	if (CustomMenus) CustomMenus->DebugClick(Name, X, Y, Right);
}

void ACEPlayerController::custommenuget(const FString& Name, const FString& Path)
{
	if (CustomMenus) CustomMenus->DebugGet(Name, Path);
}

void ACEPlayerController::setopen(const FString& Reference, int32 bOpen)
{
	FFormKey Key;
	if (Reference.Equals(TEXT("nearest"), ESearchCase::IgnoreCase))
	{
		const APawn* Me = GetPawn();
		double Best = TNumericLimits<double>::Max();
		for (TActorIterator<ACECellActor> It(GetWorld()); It && Me; ++It)
		{
			double D = 0;
			const FFormKey Found = It->NearestDoor(Me->GetActorLocation(), D);
			if (!Found.IsNull() && D < Best) { Best = D; Key = Found; }
		}
	}
	else Key = CEData::ParseFormKey(Reference);
	ACEGameMode* Mode = GetWorld()->GetAuthGameMode<ACEGameMode>();
	const bool bDone = Mode && !Key.IsNull() && Mode->SetDoorOpen(Key, bOpen != 0);
	UE_LOG(LogCommonwealth, Log, TEXT("setopen: %s %s: %s"), *Key.ToString(), bOpen ? TEXT("open") : TEXT("shut"), bDone ? TEXT("done") : TEXT("no such door here"));
}

void ACEPlayerController::pipclick(float X, float Y)
{
	if (FrontEnd) FrontEnd->PipClickAt(X, Y);
}

void ACEPlayerController::ClientOpenMenu_Implementation(const FString& Menu)
{
	if (!FrontEnd || !FrontEnd->OpenScriptMenu(Menu)) { FString Name, Mode; ServerMenuClosed(Menu.Split(TEXT(":"), &Name, &Mode) ? Name : Menu); return; }
	// Unattended test runs: the SPECIAL menu is taken as it is after a moment.
	if (Menu.Equals(TEXT("SPECIALMenu"), ESearchCase::IgnoreCase) && CVarTestAutoDialogue.GetValueOnGameThread() >= 0 && GetWorld())
	{
		FTimerHandle Handle;
		GetWorld()->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [this] { closemenu(); }), 2.f, false);
	}
}

void ACEPlayerController::ClientOpenCustomMenu_Implementation(const FString& Menu, const FString& Path, int32 MenuFlags, int32 Depth)
{
	if (CustomMenus && CustomMenus->Open(Menu, Path, MenuFlags, Depth)) ServerMenuOpened(Menu);
	else ServerMenuClosed(Menu);
}

void ACEPlayerController::ClientSetMenuValue_Implementation(const FString& Menu, const FString& Path, const FString& Value)
{
	if (Hud && Menu.Equals(TEXT("HUDMenu"), ESearchCase::IgnoreCase)) Hud->SetScriptValue(Path, Value);
}

TOptional<FString> ACEPlayerController::GetMenuValue(const FString& Menu, const FString& Path) const
{
	return Hud && IsLocalController() && Menu.Equals(TEXT("HUDMenu"), ESearchCase::IgnoreCase) ? Hud->GetScriptValue(Path) : TOptional<FString>();
}

void ACEPlayerController::ServerMenuOpened_Implementation(const FString& Menu)
{
	const double Start = FPlatformTime::Seconds();
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnMenuOpenClose(Menu, true);
	static const IConsoleVariable* Timing = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.UI.MenuTiming"));
	if (Timing && Timing->GetBool()) UE_LOG(LogCommonwealth, Log, TEXT("Menu timing: %s opened: scripts told in %.1f ms"), *Menu, (FPlatformTime::Seconds() - Start) * 1000.0);
}

void ACEPlayerController::ClientCloseMenu_Implementation(const FString& Menu)
{
	if (CustomMenus && CustomMenus->Close(Menu)) { ServerMenuClosed(Menu); return; }
	if (FrontEnd && FCEFrontEnd::GameMenuName(FrontEnd->GetScreen()).Equals(Menu, ESearchCase::IgnoreCase)) FrontEnd->Hide();
}

void ACEPlayerController::ServerMenuClosed_Implementation(const FString& Menu)
{
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnMenuOpenClose(Menu, false);
	// Character creation is done sitting at the furniture a script put the player in (the bathroom sink): done, they get up.
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn()); Body && Menu.Equals(TEXT("LooksMenu"), ESearchCase::IgnoreCase) && Body->IsUsingFurniture()) Body->LeaveFurniture();
}

void ACEPlayerController::ServerSetSpecial_Implementation(const FString& Name, const TArray<uint8>& Values)
{
	if (Values.Num() != 7) return;
	int32 Sum = 0;
	for (uint8 V : Values)
	{
		if (V < 1 || V > 10) return;
		Sum += V;
	}
	if (Sum > 28) return;
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (Body) Body->SetSpecial(Values);
	const FString Trimmed = Name.TrimStartAndEnd().Left(32);
	if (!Trimmed.IsEmpty() && PlayerState) PlayerState->SetPlayerName(Trimmed);
	// To scripts a player's S.P.E.C.I.A.L. are its actor values Strength (0x2C2) .. Luck (0x2C8) (the host's on PlayerRef).
	UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (Scripts && HasAuthority())
	{
		const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
		for (int32 i = 0; i < 7; ++i) Scripts->SetActorBaseValue(Me ? Me->GetScriptReference() : UCEScriptSubsystem::PlayerReference(), FFormKey(TEXT("Fallout4.esm"), 0x2C2 + i), Values[i]);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("S.P.E.C.I.A.L.: %s %d %d %d %d %d %d %d"), *Trimmed, Values[0], Values[1], Values[2], Values[3], Values[4], Values[5], Values[6]);
}

void ACEPlayerController::ClientPlayMovie_Implementation(const FString& Name)
{
	TWeakObjectPtr<ACEPlayerController> Self(this);
	auto Done = [Self] { if (Self.IsValid()) Self->ServerMovieFinished(); };
	if (FrontEnd && CVarIntro.GetValueOnGameThread() && FrontEnd->PlayMovie(Name, Done)) return;
	Done();
}

void ACEPlayerController::ServerMovieFinished_Implementation()
{
	if (UCEScriptSubsystem* Scripts = GetWorld() ? GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr) Scripts->OnMovieFinished();
}

void ACEPlayerController::ClientSetInputDisabled_Implementation(uint32 Flags)
{
	ScriptInputDisabled = Flags;
	UE_LOG(LogCommonwealth, Log, TEXT("Controls disabled by scripts: 0x%x"), Flags);
}

void ACEPlayerController::ClientForceFirstPerson_Implementation(bool bFirstPerson)
{
	// Game.ForceFirstPerson / ForceThirdPerson (character creation keeps its own portrait camera meanwhile).
	UE_LOG(LogCommonwealth, Log, TEXT("Camera: %s person (script)"), bFirstPerson ? TEXT("first") : TEXT("third"));
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->SetThirdPerson(!bFirstPerson, TEXT("script"));
}

void ACEPlayerController::ShowSubtitle(const FString& Speaker, const FString& Text, float Seconds)
{
	// Lines with nothing to read (the player's breathing out of the cryopod is " "): no subtitle, as in the game.
	if (Text.TrimStartAndEnd().IsEmpty())
	{
		HideSubtitle();
		return;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Subtitle: %s%s%s"), *Speaker, Speaker.IsEmpty() ? TEXT("") : TEXT(": "), *Text);
	if (Hud) Hud->ShowSubtitle(Speaker, Text, Seconds);
}

void ACEPlayerController::HideSubtitle()
{
	if (Hud) Hud->HideSubtitle();
}

void ACEPlayerController::ClientDialogueChoices_Implementation(int32 Id, const TArray<FString>& Prompts, const TArray<uint8>& Flags)
{
	UE_LOG(LogCommonwealth, Log, TEXT("Dialogue choices %d: %s"), Id, *FString::Join(Prompts, TEXT(" | ")));
	PendingDialogue = Id;
	if (FrontEnd) FrontEnd->ShowDialogueChoices(Id, Prompts, Flags);
	else ServerMessageBoxChosen(Id, 0);
	// Unattended test runs: answer by themselves after a moment.
	static const IConsoleVariable* Auto = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Test.AutoDialogue"));
	if (const int32 Pick = Auto ? Auto->GetInt() : -1; Pick >= 0 && GetWorld())
	{
		FTimerHandle Handle;
		GetWorld()->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [this, Id, Pick]
		{
			if (PendingDialogue == Id) dialoguepick(Pick);
		}), 1.5f, false);
	}
}

void ACEPlayerController::infoprompt(const FString& Info)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (Scripts) UE_LOG(LogCommonwealth, Log, TEXT("infoprompt %s: \"%s\""), *Info, *Scripts->DialoguePromptOf(CEData::ParseFormKey(Info)));
}

void ACEPlayerController::dialoguepick(int32 Choice)
{
	if (PendingDialogue < 0) return;
	if (FrontEnd) FrontEnd->ChooseDialogue(Choice);
	else ServerMessageBoxChosen(PendingDialogue, Choice);
	PendingDialogue = -1;
}

void ACEPlayerController::scriptdis(const FString& Script, const FString& Function, const FString& Needle)
{
	using namespace CEScript;
	FString Error;
	UCEWorldSubsystem* World = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	const FString Path = FString::Printf(TEXT("scripts/%s.pex"), *Script.Replace(TEXT(":"), TEXT("/")).ToLower());
	TArray64<uint8> Bytes;
	FPexFile Pex;
	if (!Data->GetVfs().ReadFile(Path, Bytes, Error) || !ParsePex(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), Pex, Error))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("scriptdis %s: %s"), *Path, *Error);
		return;
	}
	auto Arg = [&Pex](const FPexValue& V) -> FString
	{
		switch (V.Type)
		{
		case EPexValueType::Identifier: return Pex.Name(V).ToString();
		case EPexValueType::String: return FString::Printf(TEXT("\"%s\""), *Pex.String(V));
		case EPexValueType::Int: return FString::FromInt(V.Int);
		case EPexValueType::Float: return FString::SanitizeFloat(V.Float);
		case EPexValueType::Bool: return V.Bool ? TEXT("true") : TEXT("false");
		default: return TEXT("none");
		}
	};
	auto Dump = [&](const FString& Where, const FPexFunction& F)
	{
		if (!Function.IsEmpty() && !F.Name.ToString().Equals(Function, ESearchCase::IgnoreCase)) return;
		TArray<FString> Lines;
		bool bHit = Needle.IsEmpty();
		for (int32 i = 0; i < F.Code.Num(); ++i)
		{
			const FPexInstruction& I = F.Code[i];
			TArray<FString> Args;
			for (const FPexValue& V : I.Args) Args.Add(Arg(V));
			const FString Line = FString::Printf(TEXT("    %3d L%d %s %s"), i, F.Lines.IsValidIndex(i) ? F.Lines[i] : 0, PexOpName(I.Op), *FString::Join(Args, TEXT(", ")));
			if (!bHit && Line.Contains(Needle)) bHit = true;
			Lines.Add(Line);
		}
		if (!bHit) return;
		FString Signature;
		for (const FPexTypedName& P : F.Params) Signature += FString::Printf(TEXT("%s%s %s"), Signature.IsEmpty() ? TEXT("") : TEXT(", "), *P.Type.ToString(), *P.Name.ToString());
		UE_LOG(LogCommonwealth, Log, TEXT("scriptdis: %s %s.%s(%s)%s%s"), *F.ReturnType.ToString(), *Where, *F.Name.ToString(), *Signature, F.IsNative() ? TEXT(" native") : TEXT(""),
			F.IsGlobal() ? TEXT(" global") : TEXT(""));
		for (const FString& L : Lines) UE_LOG(LogCommonwealth, Log, TEXT("scriptdis:%s"), *L);
	};
	for (const FPexObject& O : Pex.Objects)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("scriptdis: %s extends %s, %d states"), *O.Name.ToString(), *O.Parent.ToString(), O.States.Num());
		for (const FPexState& S : O.States)
		{
			for (const FPexFunction& F : S.Functions) Dump(FString::Printf(TEXT("%s[%s]"), *O.Name.ToString(), *S.Name.ToString()), F);
		}
		for (const FPexProperty& P : O.Properties)
		{
			if (P.Getter) Dump(FString::Printf(TEXT("%s.%s.get"), *O.Name.ToString(), *P.Name.ToString()), *P.Getter);
			if (P.Setter) Dump(FString::Printf(TEXT("%s.%s.set"), *O.Name.ToString(), *P.Name.ToString()), *P.Setter);
		}
	}
}

void ACEPlayerController::vanity(float Yaw, float Distance)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	if (Yaw <= -999.f || !Body->IsVanityCamera()) Body->ToggleVanityCamera();
	if (Yaw > -999.f) Body->SetVanityAngles(Yaw, Distance);
}

void ACEPlayerController::closemenu()
{
	if (FrontEnd) FrontEnd->Hide();
}

void ACEPlayerController::startscene(const FString& Scene, int32 Phase, bool bForce)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	UCEWorldSubsystem* World = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Scripts || !Data) return;
	if (!Scene.IsEmpty())
	{
		const FFormKey Key = Data->GetDatabase().FindByEditorId(CEData::MakeTag("SCEN"), Scene);
		UE_LOG(LogCommonwealth, Log, TEXT("startscene %s: %s"), *Scene, Key.IsNull() ? TEXT("no such scene") : Scripts->StartScene(Key, Phase, bForce) ? TEXT("started") : TEXT("not started"));
	}
	UE_LOG(LogCommonwealth, Log, TEXT("scenes: %s"), *Scripts->DescribeScenes());
}

void ACEPlayerController::ClientNotification_Implementation(const FString& Text)
{
	UE_LOG(LogCommonwealth, Log, TEXT("Notification: %s"), *Text);
	if (Hud) Hud->PushMessage(Text);
}

void ACEPlayerController::jump()
{
	if (ACharacter* Me = Cast<ACharacter>(GetPawn()))
	{
		Me->Jump();
		FTimerHandle Handle;
		GetWorldTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(Me, [Me]() { Me->StopJumping(); }), 0.2f, false);
	}
}

void ACEPlayerController::walk(float Seconds, float Direction)
{
	AutoWalkUntil = GetWorld()->GetTimeSeconds() + Seconds;
	AutoWalkDirection = Direction;
}

void ACEPlayerController::sprint(int32 On)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	if (On == 1) Body->SprintPressed();
	else if (On == 0) Body->SprintReleased();
	UE_LOG(LogCommonwealth, Log, TEXT("sprint: AP %.1f / %.0f, sprinting %d, in the air %d, speed %.0f (max %.0f), carrying %.0f / %.0f"), Body->GetActionPoints(),
		Body->GetActionPointsMax(), Body->IsSprintingNow() ? 1 : 0, Body->GetCharacterMovement()->IsFalling() ? 1 : 0, Body->GetVelocity().Size2D(),
		Body->GetCharacterMovement()->MaxWalkSpeed, Body->GetCarriedWeight(), Body->GetCarryCapacity());
}

void ACEPlayerController::turn(float Seconds, float YawRate, float PitchRate)
{
	AutoTurnUntil = GetWorld()->GetTimeSeconds() + Seconds;
	AutoTurnRate = FVector2f(YawRate, PitchRate);
}

void ACEPlayerController::SyncPipTabValues()
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	UCEWorldSubsystem* WorldData = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	if (!Scripts || !WorldData || !WorldData->IsGameDataReady()) return;
	if (!bPipTabFormsKnown)
	{
		// Every form the tabs read (a value of 1 for each: no filter hides a row, so every row's own form is asked for).
		FString Error;
		const TSharedPtr<const FCEGameData> Data = WorldData->GetGameData(Error);
		if (!Data) return;
		bPipTabFormsKnown = true;
		for (const int32 Page : { 0, 2 })
		{
			for (const CEPipBoyTabs::FTab* Tab : CEPipBoyTabs::TabsFor(*Data, Page))
			{
				CEPipBoyTabs::RowsOf(*Data, *Tab, [this](const FFormKey& Form, bool bActorValue) { PipTabForms.AddUnique({ Form, bActorValue }); return 1.f; });
			}
		}
	}
	if (PipTabForms.IsEmpty()) return;
	TArray<float> Values;
	for (const TPair<FFormKey, bool>& F : PipTabForms) Values.Add(F.Value ? Scripts->GetActorValue(MyScriptReference(), F.Key) : Scripts->GlobalValue(F.Key));
	if (Values == SentPipTabValues) return;
	SentPipTabValues = Values;
	TArray<FCEFormRef> Forms;
	TArray<uint8> Kinds;
	for (const TPair<FFormKey, bool>& F : PipTabForms) { Forms.Add(FCEFormRef(F.Key)); Kinds.Add(F.Value ? 1 : 0); }
	ClientPipTabValues(Forms, Kinds, Values);
}

void ACEPlayerController::ClientPipTabValues_Implementation(const TArray<FCEFormRef>& Forms, const TArray<uint8>& Kinds, const TArray<float>& Values)
{
	PipTabValues.Reset();
	for (int32 i = 0; i < Forms.Num() && i < Kinds.Num() && i < Values.Num(); ++i) PipTabValues.Add({ Forms[i].ToKey(), Kinds[i] != 0 }, Values[i]);
	int32 Set = 0;
	for (const float V : Values) Set += V != 0.f ? 1 : 0;
	UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy tabs: %d values from the host (%d not 0)"), PipTabValues.Num(), Set);
}

bool ACEPlayerController::IsMenuOnScreen() const
{
	if (CustomMenus && CustomMenus->TakesInput()) return true;
	if (!FrontEnd) return false;
	if (FrontEnd->IsMessageBoxOpen()) return true;
	// (The dialogue screen leaves the button to play: it clicks through what's being said, AttackPressed.)
	const FCEFrontEnd::EScreen Screen = FrontEnd->GetScreen();
	return Screen != FCEFrontEnd::EScreen::None && Screen != FCEFrontEnd::EScreen::Dialogue;
}

void ACEPlayerController::Tick(float DeltaSeconds)
{
	if (bAreaPending) DeliverArea();
	Super::Tick(DeltaSeconds);
	if (IsLocalController())
	{
		// A menu coming up while the attack button is held (or aiming): let go, or it fires on through the menu.
		const bool bMenu = IsMenuOnScreen();
		if (bMenu && !bMenuWasOnScreen)
		{
			if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->ReleaseCombatInput();
		}
		bMenuWasOnScreen = bMenu;
	}
	if (Photo.bOn) TickPhotoMode(DeltaSeconds);
	TickItemPreview(DeltaSeconds);
	if (GetWorld()->GetTimeSeconds() < AutoTurnUntil)
	{
		FRotator R = GetControlRotation();
		// (As the mouse would: in third person standing with the weapon away, it swings the camera, not the body.)
		ACECharacter* Body = Cast<ACECharacter>(GetPawn());
		if (!Body || !Body->AddThirdOrbit(AutoTurnRate.X * DeltaSeconds)) R.Yaw += AutoTurnRate.X * DeltaSeconds;
		R.Pitch = FMath::ClampAngle(R.Pitch + AutoTurnRate.Y * DeltaSeconds, -80.f, 80.f);
		SetControlRotation(R);
	}
	if (HasAuthority()) TickContainer();
	if (HasAuthority() && !IsLocalController() && GetWorld()->GetTimeSeconds() >= NextPipTabSync)
	{
		NextPipTabSync = GetWorld()->GetTimeSeconds() + 1.0;
		SyncPipTabValues();
	}
	if (APawn* Walker = GetPawn(); Walker && GetWorld()->GetTimeSeconds() < AutoWalkUntil)
	{
		Walker->AddMovementInput(FRotator(0.0, GetControlRotation().Yaw + AutoWalkDirection, 0.0).Vector());
	}
	if (IsLocalController() && !HasAuthority())
	{
		// -CEClientRun="seconds:command|...": console commands a joined client runs (seconds after it got its body),
		// for multiplayer tests (-CERun runs on the server).
		static TArray<TPair<double, FString>> ClientScript;
		static bool bClientScriptParsed = false;
		if (!bClientScriptParsed)
		{
			bClientScriptParsed = true;
			FString Text;
			if (FParse::Value(FCommandLine::Get(), TEXT("CEClientRun="), Text, false))
			{
				TArray<FString> Steps;
				Text.ParseIntoArray(Steps, TEXT("|"));
				for (const FString& Step : Steps)
				{
					FString At, Command;
					if (Step.Split(TEXT(":"), &At, &Command)) ClientScript.Emplace(FCString::Atod(*At), Command);
				}
			}
		}
		if (GetPawn() && ClientScriptStart < 0.0) ClientScriptStart = GetWorld()->GetTimeSeconds();
		while (ClientScript.Num() && ClientScriptStart >= 0.0 && GetWorld()->GetTimeSeconds() - ClientScriptStart >= ClientScript[0].Key)
		{
			const FString Command = ClientScript[0].Value;
			ClientScript.RemoveAt(0);
			UE_LOG(LogCommonwealth, Log, TEXT("Client script: %s"), *Command);
			ConsoleCommand(Command);
		}
	}
	if (IsLocalController())
	{
		if (!LoadingScreen)
		{
			LoadingScreen = MakeUnique<FCELoadingScreen>();
		}
		FVector Eyes;
		FRotator Unused;
		GetPlayerViewPoint(Eyes, Unused);
		LoadingScreen->Tick(GetWorld(), GetPawn() ? GetPawn()->GetActorLocation() : Eyes, DeltaSeconds);
		if (FrontEnd)
		{
			// Character creation after New / joining: once a cell is in, the loading screen gone and the body built.
			const ACECharacter* Body = Cast<ACECharacter>(GetPawn());
			bool bArea = false;
			for (TActorIterator<ACECellActor> It(GetWorld()); It && !bArea; ++It) bArea = true;
			for (TActorIterator<ACEExteriorActor> It(GetWorld()); It && !bArea; ++It) bArea = true;
			if (bCharGenWhenReady && bArea && Body && Body->HasBody() && !LoadingScreen->IsVisible() && FPlatformTime::Seconds() - CharGenRequested > 1.0)
			{
				bCharGenWhenReady = false;
				FrontEnd->bCharGenNewGame = true;
				FrontEnd->Show(FCEFrontEnd::EScreen::CharGen);
			}
			FrontEnd->Tick(DeltaSeconds);
		}
		if (Workshop) Workshop->Tick(DeltaSeconds);
		if (!HasAuthority()) TickClientScript();
		if (Hud)
		{
			// The dialogue menu keeps the subtitles; XDI's choices move them by its fSubtitlesX/Y.
			const bool bDialogue = FrontEnd && FrontEnd->GetScreen() == FCEFrontEnd::EScreen::Dialogue;
			if (bDialogue != Hud->IsDialogueMode())
			{
				FVector2f Offset = FVector2f::ZeroVector;
				if (bDialogue && FrontEnd->IsXdiDialogue())
				{
					if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
					{
						const TMap<FString, FString> Ini = Scripts->McmSettings(TEXT("XDI"));
						if (const FString* X = Ini.Find(TEXT("fsubtitlesx:dialoguemenu"))) Offset.X = FCString::Atof(**X);
						if (const FString* Y = Ini.Find(TEXT("fsubtitlesy:dialoguemenu"))) Offset.Y = FCString::Atof(**Y);
					}
				}
				Hud->SetDialogueMode(bDialogue, Offset);
			}
			Hud->Tick(DeltaSeconds, (!FrontEnd || FrontEnd->GetScreen() == FCEFrontEnd::EScreen::None) && !LoadingScreen->IsVisible() && !Photo.bOn);
		}
	}
	if (SimClient && !NetTest.IsEmpty())
	{
		TickNetTest();
	}
}

void ACEPlayerController::TickNetTest()
{
	using EState = CESim::FSimClient::EState;
	const CESim::FFieldKey Key = CENet::TestQuestStage();

	auto Finish = [this](const TCHAR* Which, bool bPass, const FString& Detail) { FinishNetTest(Which, bPass, Detail); };

	if (FPlatformTime::Seconds() - NetTestStart > (NetTest.EndsWith(TEXT("roam")) || NetTest.EndsWith(TEXT("areas")) || NetTest.EndsWith(TEXT("build")) ? 660.0 : NetTest.EndsWith(TEXT("weather")) ? 450.0 : 90.0)) // (outdoors loads for minutes)
	{
		Finish(TEXT("CLIENT"), false, FString::Printf(TEXT("timed out at step %d"), NetTestStep));
		return;
	}

	if (HasAuthority())
	{
		// Host's own player: set the starting quest stage once joined, through the
		// same message path a remote player uses.
		if (NetTestStep == 0 && SimClient->GetState() == EState::Joined)
		{
			SimClient->RequestSet(Key, 10);
			NetTestStep = 1;
		}
		return;
	}

	if (NetTest == TEXT("client_reject"))
	{
		return; // handled when the Reject message arrives
	}
	if (NetTest == TEXT("client_sneak"))
	{
		// The host (the other player's body here): first a shimmer while unnoticed, then as it is once noticed, then its
		// arms following the first-person Pip-Boy pickup.
		const ACECharacter* Host = nullptr;
		for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
		{
			if (*It != GetPawn() && !It->IsNpc()) Host = *It;
		}
		if (!Host) return;
		if (NetTestStep == 0 && Host->IsSneaking() && Host->IsCloaked())
		{
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: the host sneaks and shimmers here"));
			NetTestStep = 1;
		}
		else if (NetTestStep == 1 && Host->IsSneaking() && !Host->IsCloaked())
		{
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: the host is spotted, seen as it is"));
			NetTestStep = 2;
		}
		else if (NetTestStep == 2 && Host->IsShowingFirstPersonPose() && Host->GetFirstPersonPoseClip().Contains(TEXT("/furniture/")))
		{
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: the host's arms follow the Pip-Boy pickup (%s)"), *Host->GetFirstPersonPoseClip());
			NetTestStep = 3;
		}
		else if (NetTestStep == 3)
		{
			// The light the host broke: dark in this machine's cell.
			const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			for (const FFormKey& Light : Scripts ? Scripts->GetBrokenLights() : TSet<FFormKey>())
			{
				for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
				{
					const int32 i = It->GetLightReferences().IndexOfByKey(Light);
					if (i == INDEX_NONE) continue;
					FVector Where;
					It->GetLightLocation(Light, Where);
					Finish(TEXT("CLIENT"), true, FString::Printf(TEXT("saw the host shimmer while unnoticed, then as is, follow the Pip-Boy pickup, and break light %s"),
						*Light.ToString()));
					return;
				}
			}
		}
		return;
	}
	if (NetTest == TEXT("client_sync"))
	{
		// The host's script state, drawn here: its item mod (on the host's character only, not this player's), the
		// screen effect, the fire (all set before this player joined), and the door's activation block (after).
		const ACECharacter* Host = nullptr;
		for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
		{
			if (*It != GetPawn() && !It->IsNpc()) Host = *It;
		}
		const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
		const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const UCEFireSystem* Fire = UCEFireSystem::Get(this);
		if (!Host || !Me || !Scripts) return;
		const FFormKey Item(TEXT("Fallout4.esm"), 0x004822);
		// (And this player's own, which scripts running for them gave them: not the host's.)
		const bool bMods = Host->ScriptModsOf(Item).Contains(FFormKey(TEXT("Fallout4.esm"), 0x0F0001)) && !Host->ScriptModsOf(Item).Contains(FFormKey(TEXT("Fallout4.esm"), 0x0F0002))
			&& Host->GetFaceExpressionValues().IsEmpty();
		const TArray<FFormKey> MyMods = Me->ScriptModsOf(Item);
		const bool bNotMine = MyMods.Num() == 1 && MyMods[0] == FFormKey(TEXT("Fallout4.esm"), 0x0F0002) && Me->GetFaceExpressionValues().Num() == 2;
		// The host's screen effects everyone sees, and the one on this player's view alone (a magic effect on them).
		int32 Effects = 0, MyEffects = 0;
		for (const UCEScriptSubsystem::FActiveImageSpaceModifier& M : Scripts->GetActiveImageSpaceModifiers())
		{
			Effects += M.bFromHost && M.Player.IsNull() ? 1 : 0;
			MyEffects += M.bFromHost && !M.Player.IsNull() && M.Player == Me->GetScriptReference() ? 1 : 0;
		}
		const int32 Fires = Fire ? Fire->NumFiresShown() : 0;
		const bool bBlocked = Scripts->IsActivationBlocked(FFormKey(TEXT("Fallout4.esm"), 0x001977)) && Scripts->IsActivationHidden(FFormKey(TEXT("Fallout4.esm"), 0x001977))
			&& Scripts->GetActivateTextOverride(FFormKey(TEXT("Fallout4.esm"), 0x0019F8)) == TEXT("NetTest Prompt");
		const ACEGameState* World = GetWorld()->GetGameState<ACEGameState>();
		UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
		// Their own ears: music muted by scripts running for them, not turned down as the host's were.
		const bool bOwnSound = Audio && Audio->GetControlledVolume(FFormKey(TEXT("Fallout4.esm"), 0x071E64)) == 0.f;
		const double Aired = Audio ? Audio->OnAirFor(FFormKey(TEXT("Fallout4.esm"), 0x0001977)) : -1.0;
		// (On air here from partway in: it began on the host before this player joined.)
		const bool bSounds = World && World->GetPlayingSoundCount() > 0 && World->GetScriptMusicCount() > 0 && Aired > 3.0;
		// Clutter the host knocked over lies here where it lies there (not simulated here).
		bool bClutter = false;
		const ACECellActor* Cell = World ? World->GetClientCell() : nullptr;
		if (Cell && World->GetMovedLooseBodies().Num() > 0)
		{
			const FCENetLooseBody& B = World->GetMovedLooseBodies()[0];
			const UStaticMeshComponent* Mine = Cell->FindLooseBody(B.Reference.ToFormKey());
			bClutter = Mine && !Mine->IsSimulatingPhysics() && FVector::Dist(Mine->GetComponentLocation(), FVector(B.Location)) < 5.0;
		}
		// The object scripts scaled: drawn by a stand-in at twice the size.
		bool bObject = false;
		if (Cell && World->GetObjectLooks().Num() > 0)
		{
			for (const FCENetObjectLook& L : World->GetObjectLooks())
			{
				TArray<UStaticMeshComponent*> Parts;
				Cell->GetLookComponents(L.Reference.ToFormKey(), Parts);
				if (Parts.Num() && FMath::IsNearlyEqual(float(Parts[0]->GetComponentScale().X), 2.f, 0.05f)) bObject = true;
				// The gliding one: seen part way up (between where it was and where it goes).
				if (Parts.Num() && L.GlideSeconds > 0.f)
				{
					const FVector From = CEWorld::ToUnrealPosition(L.FromPosition), To = CEWorld::ToUnrealPosition(L.Position);
					const FVector At = Parts[0]->GetComponentLocation();
					if (FVector::Dist(At, From) > 20.0 && FVector::Dist(At, To) > 20.0 && FVector::Dist(At, From) + FVector::Dist(At, To) < FVector::Dist(From, To) + 2.0)
					{
						if (!bNetTestSawGlide) UE_LOG(LogCommonwealth, Display, TEXT("Net test: %s seen gliding, %.0f of %.0f up"), *L.Reference.ToFormKey().ToString(), FVector::Dist(At, From), FVector::Dist(From, To));
						bNetTestSawGlide = true;
					}
				}
			}
		}
		bObject &= bNetTestSawGlide;
		// The animated model and the loose body scripts scaled, drawn at that size here (their own parts).
		bool bAnimatedScaled = false, bLooseScaled = false;
		if (Cell)
		{
			for (const FCENetObjectLook& L : World->GetObjectLooks())
			{
				FTransform Frame;
				if (Cell->GetAnimatedFrame(L.Reference.ToFormKey(), Frame) && FMath::IsNearlyEqual(L.Scale, 2.f, 0.01f) && FMath::IsNearlyEqual(float(Frame.GetScale3D().X), 2.f, 0.05f)) bAnimatedScaled = true;
				if (const UStaticMeshComponent* Body = Cell->FindLooseBody(L.Reference.ToFormKey()); Body && FMath::IsNearlyEqual(float(Body->GetComponentScale().X), 1.5f, 0.05f)) bLooseScaled = true;
				if (L.bPlaced && !bNetTestPhysicsLogged && GetWorld()->GetTimeSeconds() > 10.0)
				{
					if (const double Drift = Cell->GetPhysicsPartDrift(L.Reference.ToFormKey()); Drift >= 0.0)
					{
						bNetTestPhysicsLogged = true;
						NetTestPhysicsDrift = Drift;
						UE_LOG(LogCommonwealth, Display, TEXT("Net test: moved physics model %s: parts %.1f cm from their rest at its new place"), *L.Reference.ToFormKey().ToString(), Drift);
					}
				}
			}
		}
		// The host, knocked down before this player joined: lying limp here as soon as its body is built.
		if (!bNetTestSawHostDown && Host->GetGameTimeSinceCreation() < 20.f && Host->IsKnockedDown() && Host->IsLimp())
		{
			bNetTestSawHostDown = true;
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: the host found lying down (knocked before this player joined), %.1f s after it came into view"), Host->GetGameTimeSinceCreation());
		}
		// The host answers this player's rollover (what only it knows: perk choices, an empty container).
		if (!bNetTestRolloverSeen) bNetTestRolloverSeen = RolloverInfoFor(FFormKey(TEXT("Fallout4.esm"), 0x001977)) != nullptr;
		const bool bRollover = bNetTestRolloverSeen;
		// A perk's activate choice, answered for this player by the host: Cannibal (the host gave it) on a dead NPC it
		// placed: Eat offered, taken (through the host), then gone (eaten).
		if (bNetTestRolloverSeen && !bNetTestPerkGone)
		{
			const FFormKey Cannibal(TEXT("Fallout4.esm"), 0x04B259);
			for (TActorIterator<ACECharacter> C(GetWorld()); C; ++C)
			{
				if (!C->IsNpc() || !C->IsDead() || C->GetActorReference().IsNull()) continue;
				const FRolloverInfo* Info = RolloverInfoFor(C->GetActorReference());
				if (!Info) break;
				const FCENetPerkChoice* Eat = Info->Choices.FindByPredicate([&](const FCENetPerkChoice& N) { return N.Perk.ToKey() == Cannibal; });
				if (!bNetTestPerkSeen && Eat)
				{
					bNetTestPerkSeen = true;
					NetTestPerkTakenAt = GetWorld()->GetTimeSeconds();
					UE_LOG(LogCommonwealth, Display, TEXT("Net test: perk choice '%s' (%s entry %d) offered on %s; taking it"), *Eat->Label, *Cannibal.ToString(), Eat->EntryId, *C->GetActorReference().ToString());
					ServerPerkActivate(FCEFormRef(C->GetActorReference()), Eat->Perk, Eat->EntryId);
				}
				else if (bNetTestPerkSeen && !Eat && Info->At > NetTestPerkTakenAt + 1.0)
				{
					bNetTestPerkGone = true;
					UE_LOG(LogCommonwealth, Display, TEXT("Net test: perk choice gone from %s after taking it (eaten)"), *C->GetActorReference().ToString());
				}
				break;
			}
		}
		// Scripts' SetRace on this player (a ghoul: built here as one) and graph variable on the host.
		bool bRace = false;
		if (const UCEWorldSubsystem* Places = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>(); Places && Places->IsGameDataReady())
		{
			FString Error;
			const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
			bRace = Data && Me->GetAppearance().Race.ToKey() == Data->GetDatabase().FindByEditorId(CEData::MakeTag("RACE"), TEXT("GhoulRace")) && Me->HasBody();
		}
		const TOptional<float> HostVariable = Host->GetGraphVariable(TEXT("NetTestVariable"));
		const bool bVariable = HostVariable && FMath::IsNearlyEqual(*HostVariable, 0.42f, 0.001f);
		// The host knocked down (every 12 s): its body here lies as the host's does, once it has gone some way.
		if (Host->IsLimp() && Host->HostRagdollUpdates > 0 && Host->HostRagdollGap() >= 0.f)
		{
			const float Gap = Host->HostRagdollGap();
			if (!NetTestRagdollFrom) NetTestRagdollFrom = Host->HostRagdollRoot();
			NetTestRagdollGap = FMath::Max(NetTestRagdollGap, Gap);
			if (FMath::Fmod(GetWorld()->GetTimeSeconds(), 0.25) < GetWorld()->GetDeltaSeconds())
			{
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: host limp here, %.1f cm off, %.0f cm from where it fell, %d poses%s"), Gap, FVector::Dist(*NetTestRagdollFrom, Host->HostRagdollRoot()), Host->HostRagdollUpdates, Host->IsHostRagdollAtRest() ? TEXT(", at rest") : TEXT(""));
			}
			if (!bNetTestRagdollFollowed && FVector::Dist(*NetTestRagdollFrom, Host->HostRagdollRoot()) > 50.0 && Host->IsHostRagdollAtRest() && Gap < 1.f)
			{
				bNetTestRagdollFollowed = true;
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: host's ragdoll followed (%.0f cm from where it fell, %.1f cm off now, largest gap %.0f cm, %d poses)"),
					FVector::Dist(*NetTestRagdollFrom, Host->HostRagdollRoot()), Gap, NetTestRagdollGap, Host->HostRagdollUpdates);
			}
		}
		else NetTestRagdollFrom.Reset();
		// The static the host's scripts placed, with a swap and a shader: drawn swapped and overlaid here.
		bool bPlacedLook = false;
		if (UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>())
		{
			for (const FCENetObjectLook& L : World->GetObjectLooks())
			{
				FFormKey Swap;
				bool bOverlay = false, bSwapped = false;
				if (L.Reference.ToFormKey().Plugin != FName(TEXT("<runtime>")) || !Ws->GetDrawnLook(L.Reference.ToFormKey(), Swap, bOverlay, bSwapped)) continue;
				bPlacedLook = !Swap.IsNull() && bOverlay && bSwapped;
				if (bPlacedLook && !bNetTestPlacedLogged)
				{
					bNetTestPlacedLogged = true;
					UE_LOG(LogCommonwealth, Display, TEXT("Net test: script-placed %s drawn with swap %s and a shader overlay"), *L.Reference.ToFormKey().ToString(), *Swap.ToString());
				}
			}
		}
		const bool bLooks = bObject && bPlacedLook && FMath::IsNearlyEqual(Host->GetScriptScale(), 1.25f, 0.01f) && FMath::IsNearlyEqual(float(Host->GetActorScale3D().X), 1.25f, 0.01f)
			&& FMath::IsNearlyEqual(Host->GetScriptAlpha(), 0.5f, 0.01f) && FMath::IsNearlyEqual(Me->GetScriptScale(), 1.f, 0.01f);
		if (bOwnSound && bLooks && bMods && bNotMine && Effects > 0 && Fires > 0 && bBlocked && bSounds && bClutter && MyEffects == 1 && bNetTestRagdollFollowed && bRace && bVariable && bAnimatedScaled && bLooseScaled && bRollover && bNetTestSawHostDown
			&& bNetTestPhysicsLogged && NetTestPhysicsDrift < 25.0 && bNetTestPerkGone)
		{
			Finish(TEXT("CLIENT"), true, FString::Printf(TEXT("host's script item mod drawn on the host only, this player's own item mod, face and screen effect, %d shared screen effects, %d fires, a sound, music and the radio line partway in, knocked clutter where the host's lies (from before joining), vault door blocked, a script's activate prompt, the host's rollover answer, the host found knocked down, host bigger and see-through, an object scaled and another seen gliding, the host's ragdoll followed, this player a ghoul by script, the host's graph variable, an animated model and a loose body scaled, a moved model's physics parts with it (%.1f cm), a perk's activate choice offered, taken and gone"), Effects, Fires, NetTestPhysicsDrift));
		}
		else if (FMath::Fmod(GetWorld()->GetTimeSeconds(), 5.0) < GetWorld()->GetDeltaSeconds())
		{
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: waiting: own sound %d, mods %d, not mine %d, effects %d, fires %d, blocked %d, looks %d, clutter %d, own effects %d, ragdoll %d, race %d, variable %d, animated %d, loose %d, rollover %d, down %d, sounds %d (playing %d, music %d)"), bOwnSound, bMods, bNotMine, Effects, Fires, bBlocked, bLooks, bClutter, MyEffects, bNetTestRagdollFollowed, bRace, bVariable, bAnimatedScaled, bLooseScaled, bRollover, bNetTestSawHostDown, bSounds, World ? World->GetPlayingSoundCount() : -1, World ? World->GetScriptMusicCount() : -1);
		}
		return;
	}
	if (NetTest == TEXT("client_build"))
	{
		// The host builds for this player in their own outdoor slot: here it's drawn where they stand (within a few
		// metres, in their slot), for 10 s.
		const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
		UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
		if (!Me || !Ws) return;
		const int32 Slot = CEWorld::AreaSlotAt(Me->GetActorLocation());
		bool bNear = false;
		for (const TPair<FFormKey, FCEWorkshopItem>& I : Ws->GetItems())
		{
			if (I.Value.Workbench.IsNull()) continue;
			const FVector At = Ws->ItemPosition(I.Value);
			if (Slot != 0 && CEWorld::AreaSlotAt(At) == Slot && FVector::Dist(At, Me->GetActorLocation()) < 400.0) bNear = true;
		}
		if (!bNear) { NetTestRoamSince = 0; return; }
		if (NetTestRoamSince == 0) { NetTestRoamSince = FPlatformTime::Seconds(); return; }
		if (FPlatformTime::Seconds() - NetTestRoamSince > 10.0) Finish(TEXT("CLIENT"), true, FString::Printf(TEXT("the host's build for this player stands by them in slot %d"), Slot));
		return;
	}
	if (NetTest == TEXT("client_areas"))
	{
		// The host sends this player alone to ConcordSpeakeasy: built here in the slot the host has it in, and they
		// stand in it for 10 s.
		const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
		const ACECellActor* Cell = State ? State->GetClientCell() : nullptr;
		const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
		// Then (the host joins, then sends them outside): standing on the Commonwealth, built here in its slot.
		if (NetTestRoamStep == 1)
		{
			const ACEExteriorActor* Outside = State ? State->GetClientExterior() : nullptr;
			const bool bOut = Outside && Me && Outside->GetAreaSlot() == CEWorld::AreaSlotAt(Me->GetActorLocation()) && Outside->IsLoadedAround(Me->GetActorLocation());
			const bool bOnGround = Me && Me->GetCharacterMovement() && (Me->GetCharacterMovement()->IsMovingOnGround() || Me->GetCharacterMovement()->IsSwimming());
			if (!bOut || !bOnGround) { NetTestRoamSince = 0; return; }
			if (NetTestRoamSince == 0) { NetTestRoamSince = FPlatformTime::Seconds(); return; }
			if (FPlatformTime::Seconds() - NetTestRoamSince > 30.0) // (long enough for the host to look)
			{
				Finish(TEXT("CLIENT"), true, FString::Printf(TEXT("stood in the speakeasy, then outside in slot %d"), Outside->GetAreaSlot()));
			}
			return;
		}
		FString Error;
		const UCEWorldSubsystem* Places = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
		const TSharedPtr<const FCEGameData> Data = Places && Places->IsGameDataReady() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error) : nullptr;
		const FFormKey Speakeasy = Data ? Data->GetDatabase().FindCellByEditorId(TEXT("ConcordSpeakeasy")) : FFormKey();
		const bool bThere = Cell && Me && !Speakeasy.IsNull() && Cell->GetCell() == Speakeasy && Cell->GetAreaSlot() != 0
			&& CEWorld::AreaSlotAt(Me->GetActorLocation()) == Cell->GetAreaSlot();
		const bool bStanding = Me && Me->GetCharacterMovement() && Me->GetCharacterMovement()->IsMovingOnGround();
		const double Now = FPlatformTime::Seconds();
		if (!bThere || !bStanding) { NetTestRoamSince = 0; return; }
		if (NetTestRoamSince == 0) { NetTestRoamSince = Now; return; }
		if (Now - NetTestRoamSince > 10.0)
		{
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: standing in %s, built here in slot %d"), *Speakeasy.ToString(), Cell->GetAreaSlot());
			NetTestRoamStep = 1;
			NetTestRoamSince = 0;
		}
		return;
	}
	if (NetTest == TEXT("client_roam"))
	{
		// The host puts this player three cells away from it: once there, they stand or swim (not falling) for 30 s.
		const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
		if (!Me) return;
		const FVector At = Me->GetActorLocation();
		// (From where the host put this player on joining, once standing there.)
		if (!NetTestRoamFrom)
		{
			if (Me->GetCharacterMovement() && Me->GetCharacterMovement()->IsMovingOnGround() && GetWorld()->GetTimeSeconds() > 5.0) NetTestRoamFrom = At;
			return;
		}
		const bool bFar = FVector::Dist2D(At, *NetTestRoamFrom) > 12000.0;
		// (Standing or swimming: three cells east of the test spot is water.)
		const bool bStanding = Me->GetCharacterMovement() && (Me->GetCharacterMovement()->IsMovingOnGround() || Me->GetCharacterMovement()->IsSwimming());
		if (FMath::Fmod(GetWorld()->GetTimeSeconds(), 5.0) < GetWorld()->GetDeltaSeconds())
		{
			const ACEExteriorActor* Outside = nullptr;
			for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) { Outside = *It; break; }
			UE_LOG(LogCommonwealth, Display, TEXT("Net test: at %s, mode %d, %s, %d cells here (%d loading)"), *At.ToCompactString(),
				Me->GetCharacterMovement() ? int32(Me->GetCharacterMovement()->MovementMode) : -1, bFar ? TEXT("far") : TEXT("near"),
				Outside ? Outside->NumLoadedCells() : -1, Outside ? Outside->NumLoadingCells() : -1);
		}
		if (!bFar || !bStanding || (NetTestRoamSince > 0 && FMath::Abs(At.Z - NetTestRoamZ) > 150.0))
		{
			NetTestRoamSince = 0;
			return;
		}
		const double Now = FPlatformTime::Seconds();
		if (NetTestRoamSince == 0) { NetTestRoamSince = Now; NetTestRoamZ = At.Z; return; }
		if (Now - NetTestRoamSince > 30.0) // (long enough for the host, slower, to load the ground here and check)
		{
			Finish(TEXT("CLIENT"), true, FString::Printf(TEXT("standing at %s, %.0f m from the start, away from the host"), *At.ToCompactString(), FVector::Dist2D(At, *NetTestRoamFrom) / 100.0));
		}
		return;
	}
	if (NetTest == TEXT("client_weather"))
	{
		// The host's snow and wet (set before this player joined) lie here too: its exterior follows the host's.
		const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
		const ACEExteriorActor* Exterior = nullptr;
		for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) { Exterior = *It; break; }
		const FCENetSurface* Host = State ? &State->GetSurface() : nullptr;
		if (Host && Host->bValid && Exterior)
		{
			const FCESurfaceState Mine = Exterior->GetSurfaceState();
			if (Host->Snow > 0.4f && FMath::Abs(Mine.Snow - Host->Snow) < 0.03f && FMath::Abs(Mine.Wet - Host->Wet) < 0.03f && Mine.Drift.Y > 0.9)
			{
				Finish(TEXT("CLIENT"), true, FString::Printf(TEXT("host's snow %.2f and wet %.2f lie here (%.2f, %.2f), drifting the host's way"), Host->Snow, Host->Wet, Mine.Snow, Mine.Wet));
			}
			else if (FMath::Fmod(GetWorld()->GetTimeSeconds(), 5.0) < GetWorld()->GetDeltaSeconds())
			{
				UE_LOG(LogCommonwealth, Display, TEXT("Net test: waiting: host snow %.2f wet %.2f, here %.2f %.2f"), Host->Snow, Host->Wet, Mine.Snow, Mine.Wet);
			}
		}
		return;
	}
	if (NetTest == TEXT("client_prop"))
	{
		// The chair the host breaks is in the replicated list and drawn in pieces here.
		const FFormKey Chair(TEXT("Fallout4.esm"), 0x0B0F3B);
		const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
		const UCEDestructionSystem* Breaking = UCEDestructionSystem::Get(this);
		const bool bListed = State && State->GetBrokenProps().ContainsByPredicate([&](const FCEBrokenProp& P) { return P.Reference.ToFormKey() == Chair && P.Stage == 2; });
		// (And once the host's pieces have stopped, they lie here where they lie there.)
		if (bListed && Breaking && Breaking->GetShownPropStage(Chair) == 2 && Breaking->ArePropPiecesAtHostRest(Chair))
		{
			Finish(TEXT("CLIENT"), true, FString::Printf(TEXT("chair %s broken by the host, drawn in pieces here, lying where the host's came to rest"), *Chair.ToString()));
		}
		return;
	}
	if (NetTest == TEXT("client_door"))
	{
		// The host's cell loads here and the vault door the host opens opens here too.
		const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
		const ACECellActor* Cell = State ? State->GetClientCell() : nullptr;
		if (Cell && Cell->IsDoorOpen(FFormKey(TEXT("Fallout4.esm"), 0x001977)).Get(false))
		{
			// And what the host changed before this player joined: references disabled are hidden here, objects
			// the host animated are playing (or done) here.
			const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			int32 Disabled = 0, Wrong = 0;
			for (const FCENetEnable& E : State->GetWorldEnables())
			{
				if (E.bEnabled) continue;
				++Disabled;
				if (!Scripts || !Scripts->IsDisabled(E.Reference.ToFormKey())) ++Wrong;
			}
			const int32 Animated = Scripts ? Scripts->HostAnimations.Num() : 0;
			Finish(TEXT("CLIENT"), Cell->GetCell() == FFormKey(TEXT("Fallout4.esm"), 0x0016D8) && Disabled > 0 && Wrong == 0 && Animated > 0,
				FString::Printf(TEXT("loaded the host's cell %s and saw door 001977 open; %d references the host disabled (%d not disabled here), %d animations"),
					*Cell->GetCell().ToString(), Disabled, Wrong, Animated));
		}
		return;
	}

	// Remote player, scenario "client".
	switch (NetTestStep)
	{
	case 0:
		// Snapshot must contain the host's stage 10, credited to player 1.
		if (SimClient->GetState() == EState::Joined && SimClient->GetValue(Key).Get(-1) == 10)
		{
			if (SimClient->GetPlayerId() != 2 || SimClient->GetLastChangedBy(Key) != 1)
			{
				Finish(TEXT("CLIENT"), false, TEXT("unexpected player ids in snapshot"));
				return;
			}
			SimClient->RequestSet(Key, 20, 10);
			NetTestStep = 1;
		}
		break;
	case 1:
		if (SimClient->GetValue(Key).Get(-1) == 20)
		{
			if (SimClient->GetLastChangedBy(Key) != SimClient->GetPlayerId())
			{
				Finish(TEXT("CLIENT"), false, TEXT("change not credited to this player"));
				return;
			}
			// A stale request (still expecting 10) must be denied: first come, first served.
			SimClient->RequestSet(Key, 30, 10);
			NetTestStep = 2;
		}
		break;
	case 2:
		if (bNetTestDenied)
		{
			Finish(TEXT("CLIENT"), NetTestDeniedCurrent == 20 && SimClient->GetValue(Key).Get(-1) == 20,
				FString::Printf(TEXT("stale request denied, current value %lld"), NetTestDeniedCurrent));
		}
		break;
	default:
		break;
	}
}

void ACEPlayerController::FinishNetTest(const TCHAR* Which, bool bPass, const FString& Detail)
{
	UE_LOG(LogCommonwealth, Display, TEXT("CE_NETTEST_%s_%s %s"), Which, bPass ? TEXT("PASS") : TEXT("FAIL"), *Detail);
	NetTest.Reset();
	if (!HasAuthority())
	{
		FPlatformMisc::RequestExitWithStatus(false, bPass ? 0 : 1);
	}
}

void ACEPlayerController::pga(const FString& Animation, const FString& Reference)
{
	FString Target = Reference;
	if (Target.IsEmpty())
	{
		// The object under the crosshair.
		FVector Eyes;
		FRotator View;
		GetPlayerViewPoint(Eyes, View);
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPga), true, GetPawn());
		if (GetWorld()->LineTraceSingleByChannel(Hit, Eyes, Eyes + View.Vector() * 5000.0, ECC_Visibility, Params))
		{
			for (TActorIterator<ACECellActor> It(GetWorld()); It && Target.IsEmpty(); ++It)
			{
				const FFormKey Found = It->ReferenceAt(Hit);
				if (!Found.IsNull()) Target = Found.ToString();
			}
		}
	}
	if (Target.IsEmpty())
	{
		ClientMessage(TEXT("pga: no object under the crosshair"));
		return;
	}
	ServerPlayAnimation(Animation, Target);
}

static FFormKey ParseScriptRef(const ACEPlayerController& PC, const FString& Reference)
{
	if (Reference.Equals(TEXT("player"), ESearchCase::IgnoreCase)) return PC.MyScriptReference();
	if (Reference.Equals(TEXT("here"), ESearchCase::IgnoreCase))
	{
		// The object under the crosshair.
		FVector Eyes;
		FRotator View;
		PC.GetPlayerViewPoint(Eyes, View);
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CESetScale), true, PC.GetPawn());
		if (!PC.GetWorld()->LineTraceSingleByChannel(Hit, Eyes, Eyes + View.Vector() * 5000.0, ECC_Visibility, Params)) return FFormKey();
		for (TActorIterator<ACECellActor> It(PC.GetWorld()); It; ++It)
		{
			const FFormKey Found = It->ReferenceAt(Hit);
			if (!Found.IsNull()) return Found;
		}
		return FFormKey();
	}
	FString Plugin, Id;
	return Reference.Split(TEXT(":"), &Plugin, &Id) ? FFormKey(FName(*Plugin), FParse::HexNumber(*Id)) : FFormKey();
}

void ACEPlayerController::setscale(const FString& Reference, float Scale)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Ref = ParseScriptRef(*this, Reference);
	if (!HasAuthority() || !Scripts || Ref.IsNull()) { ClientMessage(TEXT("setscale <Plugin.esm:ID|player> <scale> (host only)")); return; }
	Scripts->SetReferenceScale(Ref, Scale);
	FString What;
	for (TActorIterator<ACECellActor> It(GetWorld()); It && What.IsEmpty(); ++It)
	{
		ACECellActor::FPlacedObject Placed;
		if (It->GetPlacedObject(Ref, Placed))
			What = FString::Printf(TEXT(" (%s, %.0f cm away)"), *Placed.MeshPath, GetPawn() ? FVector::Dist(GetPawn()->GetActorLocation(), Placed.World.GetLocation()) : -1.0);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("setscale: %s scale %.2f%s"), *Ref.ToString(), Scale, *What);
	ClientMessage(FString::Printf(TEXT("%s scale %.2f%s"), *Ref.ToString(), Scale, *What));
}

void ACEPlayerController::setalpha(const FString& Reference, float Alpha)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Ref = ParseScriptRef(*this, Reference);
	if (!HasAuthority() || !Scripts || Ref.IsNull()) { ClientMessage(TEXT("setalpha <Plugin.esm:ID|player> <alpha> (host only)")); return; }
	Scripts->SetActorAlpha(Ref, Alpha);
	ClientMessage(FString::Printf(TEXT("%s alpha %.2f"), *Ref.ToString(), Alpha));
}

void ACEPlayerController::surface(float Wet, float Snow, float Sand)
{
	ACEExteriorActor* Outdoors = nullptr;
	for (TActorIterator<ACEExteriorActor> It(GetWorld()); It; ++It) { Outdoors = *It; break; }
	const UCEWorldSubsystem* Subsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FCESurfaceState S = Outdoors ? Outdoors->GetSurfaceState() : Subsystem ? Subsystem->SurfaceState : FCESurfaceState();
	if (Outdoors && HasAuthority() && (Wet >= 0.f || Snow >= 0.f || Sand >= 0.f))
	{
		if (Wet >= 0.f) S.Wet = Wet;
		if (Snow >= 0.f) S.Snow = Snow;
		if (Sand >= 0.f) S.Sand = Sand;
		Outdoors->SetSurfaceState(S);
	}
	const FString Text = FString::Printf(TEXT("surface%s: wet %.2f, snow %.2f, sand %.2f, drift (%.2f, %.2f) x %.2f"), Outdoors ? TEXT("") : TEXT(" (indoors: kept)"),
		S.Wet, S.Snow, S.Sand, S.Drift.X, S.Drift.Y, S.DriftStrength);
	UE_LOG(LogCommonwealth, Log, TEXT("%s"), *Text);
	ClientMessage(Text);
}

void ACEPlayerController::translate(const FString& Reference, float X, float Y, float Z, float Speed, float Turn)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Ref = ParseScriptRef(*this, Reference);
	FPlacement To;
	if (!HasAuthority() || !Scripts || Ref.IsNull() || !Scripts->GetReferencePlacement(Ref, To))
	{
		ClientMessage(TEXT("translate <Plugin.esm:ID|here> <x> <y> <z> [speed] [turn degrees] (host only)"));
		return;
	}
	To.Position += FVector3f(X, Y, Z);
	To.Rotation.Z += FMath::DegreesToRadians(Turn);
	Scripts->StartTranslation(Ref, To, Speed, 0.f);
	UE_LOG(LogCommonwealth, Log, TEXT("translate: %s by (%.0f %.0f %.0f), turn %.0f, at %.0f/s"), *Ref.ToString(), X, Y, Z, Turn, Speed);
	ClientMessage(FString::Printf(TEXT("%s gliding by (%.0f %.0f %.0f)"), *Ref.ToString(), X, Y, Z));
}

void ACEPlayerController::poke(float Speed)
{
	FVector Eyes;
	FRotator View;
	GetPlayerViewPoint(Eyes, View);
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEPoke), true, GetPawn());
	// Physics bodies first (a thin gate bar is easy to miss), with a little slack round the line.
	const FVector End = Eyes + View.Vector() * 5000.0;
	UPrimitiveComponent* Component = GetWorld()->SweepSingleByObjectType(Hit, Eyes, End, FQuat::Identity, FCollisionObjectQueryParams(ECC_PhysicsBody),
		FCollisionShape::MakeSphere(10.f), Params) ? Hit.GetComponent() : nullptr;
	if (!Component && GetWorld()->LineTraceSingleByChannel(Hit, Eyes, End, ECC_Visibility, Params))
	{
		Component = Hit.GetComponent();
	}
	if (!Component || !Component->IsSimulatingPhysics())
	{
		ClientMessage(TEXT("poke: no physics object under the crosshair"));
		UE_LOG(LogCommonwealth, Log, TEXT("poke: nothing simulated under the crosshair (hit %s)"), Component ? *Component->GetName() : TEXT("nothing"));
		return;
	}
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const FString& Line : It->DescribeJoints(Component)) UE_LOG(LogCommonwealth, Log, TEXT("poke: before, joint %s"), *Line);
	}
	Component->WakeAllRigidBodies();
	Component->AddImpulseAtLocation(View.Vector() * Speed * Component->GetMass(), Hit.ImpactPoint);
	UE_LOG(LogCommonwealth, Log, TEXT("poke: %s (%.1f kg) at %s, turned %s"), *Component->GetName(), Component->GetMass(), *Hit.ImpactPoint.ToString(),
		*Component->GetComponentRotation().ToString());
	// Where it got to, for checking joints from the log.
	for (const float Early : { 0.1f, 0.25f, 0.5f, 1.f })
	{
		FTimerHandle Sample;
		GetWorldTimerManager().SetTimer(Sample, FTimerDelegate::CreateWeakLambda(Component, [Component, Early]()
		{
			UE_LOG(LogCommonwealth, Log, TEXT("poke: %s %.2f s later: at %s, moving %.0f cm/s, spinning %.0f deg/s"), *Component->GetName(), Early,
				*Component->GetComponentLocation().ToString(), Component->GetPhysicsLinearVelocity().Size(), Component->GetPhysicsAngularVelocityInDegrees().Size());
		}), Early, false);
	}
	FTimerHandle Later;
	GetWorldTimerManager().SetTimer(Later, FTimerDelegate::CreateWeakLambda(Component, [Component]()
	{
		UE_LOG(LogCommonwealth, Log, TEXT("poke: %s 2 s later: turned %s at %s, spinning %s deg/s"), *Component->GetName(), *Component->GetComponentRotation().ToString(),
			*Component->GetComponentLocation().ToString(), *Component->GetPhysicsAngularVelocityInDegrees().ToString());
		for (TActorIterator<ACECellActor> It(Component->GetWorld()); It; ++It)
		{
			for (const FString& Line : It->DescribeJoints(Component)) UE_LOG(LogCommonwealth, Log, TEXT("poke: joint %s"), *Line);
		}
	}), 2.f, false);
}

void ACEPlayerController::ServerPlayAnimation_Implementation(const FString& Animation, const FString& Reference)
{
	FString Plugin, Id;
	const bool bPlaced = Reference.Equals(TEXT("placed"), ESearchCase::IgnoreCase);
	if (!bPlaced && !Reference.Split(TEXT(":"), &Plugin, &Id))
	{
		ClientShowMessage(TEXT("pga: reference should look like Fallout4.esm:0330C3 (or placed: the last placeatme)"));
		return;
	}
	const FFormKey Ref = bPlaced ? LastPlaced : FFormKey(FName(*Plugin), FParse::HexNumber(*Id));
	TArray<FString> Names;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		Names.Append(It->GetAnimationNames(Ref));
	}
	FString Text;
	if (Animation.IsEmpty() || (Names.IsEmpty() && !GetWorld()->GetSubsystem<UCEWorkshopSubsystem>()->HasAnimated(Ref)))
	{
		Text = Names.IsEmpty() ? FString::Printf(TEXT("pga: %s has no animations"), *Ref.ToString())
			: FString::Printf(TEXT("pga: %s animations: %s"), *Ref.ToString(), *FString::Join(Names, TEXT(", ")));
	}
	else
	{
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		const bool bOk = Scripts && Scripts->PlayAnimationOn(Ref, Animation);
		Text = FString::Printf(TEXT("pga: %s %s on %s"), bOk ? TEXT("playing") : TEXT("no animation"), *Animation, *Ref.ToString());
	}
	UE_LOG(LogCommonwealth, Log, TEXT("%s"), *Text);
	ClientShowMessage(Text);
}

void ACEPlayerController::bring(const FString& Reference, float Distance)
{
	const FFormKey Key = CEData::ParseFormKey(Reference);
	APawn* Me = GetPawn();
	if (Key.IsNull() || !Me || !HasAuthority()) return;
	const FRotator View(0.0, GetControlRotation().Yaw, 0.0);
	FVector At = Me->GetActorLocation() + View.Vector() * Distance;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		FPlacement Where;
		Where.Position = CEWorld::ToGamePosition(At);
		Scripts->SetReferencePlacement(Key, Where);
		// Inside: into this cell (an actor not built yet is built here).
		UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		for (TActorIterator<ACECellActor> Cell(GetWorld()); Cell && Data; ++Cell)
		{
			if (Data->GetDatabase().GetCellWorld(Cell->GetCell()).IsNull()) { Scripts->NoteMovedIntoCell(Key, Cell->GetCell()); break; }
		}
	}
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		if (It->GetScriptReference() != Key) continue;
		FHitResult Floor;
		if (GetWorld()->LineTraceSingleByChannel(Floor, At + FVector(0, 0, 150), At - FVector(0, 0, 400), ECC_WorldStatic)) It->PlaceFeetAt(Floor.ImpactPoint);
		else It->SetActorLocation(At, false, nullptr, ETeleportType::TeleportPhysics);
		UE_LOG(LogTemp, Log, TEXT("bring: %s to %s"), *Key.ToString(), *At.ToString());
		return;
	}
	UE_LOG(LogTemp, Log, TEXT("bring: %s placed at %s (no character loaded)"), *Key.ToString(), *At.ToString());
}

void ACEPlayerController::placeatme(const FString& Base, float Distance, float Height)
{
	FFormKey Key = CEData::ParseFormKey(Base);
	if (Key.IsNull())
	{
		// An editor ID: an actor base (NPC_) first, else anything placeable by that name.
		UCEWorldSubsystem* WorldData = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		if (const TSharedPtr<const FCEGameData> Data = WorldData ? WorldData->GetGameData(Error) : nullptr)
		{
			Key = Data->GetDatabase().FindByEditorId(CEData::MakeTag("NPC_"), Base);
		}
	}
	APawn* Me = GetPawn();
	if (Key.IsNull() || !Me || !HasAuthority()) { UE_LOG(LogTemp, Warning, TEXT("placeatme: bad base %s"), *Base); return; }
	const FRotator View(0.0, GetControlRotation().Yaw, 0.0);
	const FVector At = Me->GetActorLocation() + View.Vector() * Distance;
	const FRotator Facing(0.0, View.Yaw + 180.0, 0.0);
	// As a script's PlaceAtMe: a reference with the base's scripts (OnInit, OnLoad), then moved in front of the player.
	ACECharacter* Npc = nullptr;
	if (UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>())
	{
		// An explosion goes off there, on the ground.
		FHitResult Ground;
		FVector Spot = At;
		if (GetWorld()->LineTraceSingleByChannel(Ground, At + FVector(0, 0, 100), At - FVector(0, 0, 400), ECC_WorldStatic)) Spot = Ground.ImpactPoint + FVector(0, 0, 10);
		if (UCEFireSystem* Fire = UCEFireSystem::Get(this); Fire && Fire->Explode(Spot, Key, nullptr, FFormKey()))
		{
			UE_LOG(LogTemp, Log, TEXT("placeatme: explosion %s at %s"), *Key.ToString(), *Spot.ToString());
			return;
		}
		const FFormKey Placed = Scripts->PlaceNewReference(Key, MyScriptReference());
		if (!Placed.IsNull())
		{
			// Its character comes with the next placement pass, in front of the player (game space faces +Y: a quarter turn).
			FPlacement Where;
			// On the floor, as at a ref's feet (Height cm above it: a hanging lamp).
			Where.Position = CEWorld::ToGamePosition((Ground.bBlockingHit ? Ground.ImpactPoint : At) + FVector(0, 0, Height));
			Where.Rotation = FVector3f(0.f, 0.f, FMath::DegreesToRadians(-(Facing.Yaw + 90.0)));
			Scripts->SetReferencePlacement(Placed, Where);
			LastPlaced = Placed;
			UE_LOG(LogTemp, Log, TEXT("placeatme: %s placed as %s at %s"), *Key.ToString(), *Placed.ToString(), *At.ToString());
			return;
		}
	}
	if (!Npc)
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.bDeferConstruction = true;
		Npc = GetWorld()->SpawnActor<ACECharacter>(ACECharacter::StaticClass(), At, Facing, Params);
		if (!Npc) return;
		if (ACEGameMode* Mode = GetWorld()->GetAuthGameMode<ACEGameMode>()) Mode->LevelNpc(*Npc, Key, FFormKey(), FFormKey());
		Npc->InitAsNpc(Key, FFormKey());
		Npc->FinishSpawning(FTransform(Facing, At));
	}
	FHitResult Floor;
	if (GetWorld()->LineTraceSingleByChannel(Floor, At + FVector(0, 0, 100), At - FVector(0, 0, 400), ECC_WorldStatic)) Npc->PlaceFeetAt(Floor.ImpactPoint);
	UE_LOG(LogTemp, Log, TEXT("placeatme: %s at %s"), *Key.ToString(), *At.ToString());
}

void ACEPlayerController::activateref(const FString& Reference)
{
	// ("last:<base>": the newest reference scripts made of that base.)
	const UCEScriptSubsystem* Made = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Key = Reference.StartsWith(TEXT("last:")) && Made ? Made->LatestCreatedOf(CEData::ParseFormKey(Reference.RightChop(5))) : CEData::ParseFormKey(Reference);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (Key.IsNull() || !Scripts) { UE_LOG(LogTemp, Warning, TEXT("activateref: bad reference %s"), *Reference); return; }
	UE_LOG(LogTemp, Log, TEXT("activateref: %s"), *Key.ToString());
	Scripts->OnActivated(Key, MyScriptReference());
	// (A built terminal opens too, as a player's activation of it would: the test route to its pages.)
	UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
	const FCEWorkshopItem* Item = Ws ? Ws->GetItems().Find(Key) : nullptr;
	ACEGameMode* Mode = GetWorld()->GetAuthGameMode<ACEGameMode>();
	if (Item && Mode)
	{
		FString Error;
		const TSharedPtr<const FCEGameData> Data = GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()->GetGameData(Error);
		FRecordData R;
		if (Data && Data->GetDatabase().Read(Item->Base, R, Error) && R.Type == CEData::MakeTag("TERM")) Mode->OpenTerminal(this, Key, Item->Base);
	}
}

void ACEPlayerController::approach(const FString& Reference, float Distance)
{
	const UCEScriptSubsystem* Made = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Key = Reference.StartsWith(TEXT("last:")) && Made ? Made->LatestCreatedOf(CEData::ParseFormKey(Reference.RightChop(5))) : CEData::ParseFormKey(Reference);
	APawn* Me = GetPawn();
	const ACharacter* Body = Cast<ACharacter>(Me);
	FTransform At;
	bool bFound = false;
	// A character: where it is now (it may have walked off from where it was placed).
	for (TActorIterator<ACECharacter> It(GetWorld()); It && !bFound; ++It)
	{
		if (*It != Me && It->GetActorReference() == Key)
		{
			At = FTransform(It->GetActorRotation(), It->GetActorLocation() - FVector(0, 0, It->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()));
			bFound = true;
		}
	}
	for (TActorIterator<ACECellActor> It(GetWorld()); It && !bFound; ++It) bFound = It->FindReference(Key, At);
	// Something built, dropped or placed by a script.
	if (const UCEWorkshopSubsystem* Ws = !bFound ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr)
	{
		if (const FCEWorkshopItem* Item = Ws->GetItems().Find(Key)) { At = CEWorld::ToUnrealTransform(Item->Placement); bFound = true; }
	}
	if (!Me || !bFound)
	{
		UE_LOG(LogTemp, Warning, TEXT("approach: no reference %s"), *Reference);
		return;
	}
	const FVector Target = At.GetLocation();
	FVector Forward = At.GetRotation().GetForwardVector().GetSafeNormal2D();
	if (Forward.IsNearlyZero()) Forward = FVector::ForwardVector;
	const double HalfHeight = Body && Body->GetCapsuleComponent() ? Body->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 0.0;
	FVector Stand = Target + Forward * Distance * 1.4286f;
	Stand.Z = Target.Z + HalfHeight + 2.0;
	Me->SetActorLocation(Stand, false, nullptr, ETeleportType::TeleportPhysics);
	FVector Eyes;
	FRotator Unused;
	Me->GetActorEyesViewPoint(Eyes, Unused);
	SetControlRotation((Target + FVector(0, 0, 20) - Eyes).Rotation());
	UE_LOG(LogTemp, Log, TEXT("approach: %s at %s, standing at %s"), *Key.ToString(), *Target.ToString(), *Stand.ToString());
}

void ACEPlayerController::setpos(float X, float Y, float Z, float Yaw, float Pitch)
{
	APawn* Me = GetPawn();
	if (!Me) return;
	const ACharacter* Body = Cast<ACharacter>(Me);
	const double HalfHeight = Body && Body->GetCapsuleComponent() ? Body->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 0.0;
	const FVector At = CEWorld::ToUnrealPosition(FVector3f(X, Y, Z)) + FVector(0, 0, HalfHeight + 2.0);
	Me->SetActorLocation(At, false, nullptr, ETeleportType::TeleportPhysics);
	if (Yaw > -999.f) SetControlRotation(FRotator(Pitch, Yaw, 0));
	UE_LOG(LogTemp, Log, TEXT("setpos: %s"), *At.ToString());
}

void ACEPlayerController::view(float Yaw, float Pitch, float Forward)
{
	if (APawn* Me = GetPawn(); Me && Forward != 0.f)
	{
		Me->SetActorLocation(Me->GetActorLocation() + FRotator(0.0, Yaw, 0.0).Vector() * Forward, true, nullptr, ETeleportType::TeleportPhysics);
	}
	SetControlRotation(FRotator(Pitch, Yaw, 0.0));
	UE_LOG(LogCommonwealth, Log, TEXT("view: yaw %.0f pitch %.0f at %s"), Yaw, Pitch, GetPawn() ? *GetPawn()->GetActorLocation().ToCompactString() : TEXT("-"));
}

void ACEPlayerController::lookat(float X, float Y, float Z)
{
	FVector From;
	FRotator Unused;
	GetPlayerViewPoint(From, Unused);
	const FVector To = CEWorld::ToUnrealPosition(FVector3f(X, Y, Z));
	SetControlRotation((To - From).Rotation());
	UE_LOG(LogTemp, Log, TEXT("lookat: %s"), *(To - From).Rotation().ToString());
}

void ACEPlayerController::probecollision(float Radius)
{
	const FVector At = GetPawn() ? GetPawn()->GetActorLocation() : FVector::ZeroVector;
	int32 Count = 0;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const FString& Line : It->FindWalkThrough(At, Radius))
		{
			UE_LOG(LogTemp, Log, TEXT("walk-through: %s"), *Line);
			++Count;
		}
	}
	UE_LOG(LogTemp, Log, TEXT("walk-through: %d kinds of prop within %.0f cm"), Count, Radius);
}

void ACEPlayerController::inspect()
{
	FVector Eyes;
	FRotator View;
	GetPlayerViewPoint(Eyes, View);
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEInspect), true, GetPawn());
	FString Text = TEXT("inspect: nothing solid within 50 m");
	if (GetWorld()->LineTraceSingleByChannel(Hit, Eyes, Eyes + View.Vector() * 5000.0, ECC_Visibility, Params))
	{
		Text = FString::Printf(TEXT("inspect: %s at %.0f cm"), Hit.GetActor() ? *Hit.GetActor()->GetName() : TEXT("?"), Hit.Distance);
		for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
		{
			const FString About = It->Describe(Hit);
			if (!About.IsEmpty())
			{
				Text = FString::Printf(TEXT("inspect: %s (%.0f cm away)"), *About, Hit.Distance);
				break;
			}
		}
		// Built and script-placed things (settlement objects aren't any cell's).
		if (UCEWorkshopSubsystem* Ws = GetWorld()->GetSubsystem<UCEWorkshopSubsystem>())
		{
			const FString About = Ws->DescribeHit(Hit);
			if (!About.IsEmpty()) Text = FString::Printf(TEXT("inspect: %s (%.0f cm away)"), *About, Hit.Distance);
		}
	}
	UE_LOG(LogTemp, Log, TEXT("%s"), *Text);
	// Heights of the characters about (the view's, then each head bone's, over the feet and the floor under them).
	for (TActorIterator<ACECharacter> It(GetWorld()); It; ++It)
	{
		ACECharacter* Who = *It;
		if (FVector::Dist(Who->GetActorLocation(), Eyes) > 6000.0) continue;
		const double Feet = Who->GetActorLocation().Z - Who->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		FHitResult Floor;
		FCollisionQueryParams FloorParams(SCENE_QUERY_STAT(CEInspect), true, Who);
		FloorParams.bReturnFaceIndex = true;
		const bool bFloor = GetWorld()->LineTraceSingleByObjectType(Floor, Who->GetActorLocation(), Who->GetActorLocation() - FVector(0, 0, 400),
			FCollisionObjectQueryParams(ECC_WorldStatic), FloorParams);
		const USkeletalMeshComponent* Body = Who->GetMesh();
		const bool bHead = Body && Body->GetBoneIndex(TEXT("Head")) != INDEX_NONE;
		UE_LOG(LogTemp, Log, TEXT("inspect height: %s%s head %.1f over feet, feet %.1f over floor, mesh scale %.3f, view %.1f over feet"), *Who->GetName(),
			Who == GetPawn() ? TEXT(" (you)") : TEXT(""), bHead ? Body->GetBoneLocation(TEXT("Head")).Z - Feet : -1.0,
			bFloor ? Feet - Floor.ImpactPoint.Z : -1.0, Body ? Body->GetComponentScale().Z : 0.0, Who == GetPawn() ? Eyes.Z - Feet : 0.0);
		if (Who == GetPawn())
		{
			UE_LOG(LogTemp, Log, TEXT("inspect mesh: relative %s, head in component %s, bones %d, anim %s, visible %d owner-no-see %d, tick option %d, ticked %d"),
				Body ? *Body->GetRelativeLocation().ToCompactString() : TEXT("-"), bHead ? *Body->GetSocketTransform(TEXT("Head"), RTS_Component).GetLocation().ToCompactString() : TEXT("-"),
				Body ? Body->GetComponentSpaceTransforms().Num() : 0, Body && Body->GetAnimInstance() ? *Body->GetAnimInstance()->GetClass()->GetName() : TEXT("none"),
				Body ? Body->IsVisible() : 0, Body ? Body->bOwnerNoSee : 0, Body ? int32(Body->VisibilityBasedAnimTickOption) : -1, Body ? Body->PoseTickedThisFrame() : 0);
			UE_LOG(LogTemp, Log, TEXT("inspect crouch: crouched %d, wants %d, capsule half %.1f, base offset %s"), Who->bIsCrouched ? 1 : 0, Who->GetCharacterMovement()->bWantsToCrouch ? 1 : 0,
				Who->GetCapsuleComponent()->GetUnscaledCapsuleHalfHeight(), *Who->GetBaseTranslationOffset().ToCompactString());
			UE_LOG(LogTemp, Log, TEXT("inspect behaviour: %s"), *Who->DescribeBehavior());
			// What the feet are on (and what the movement rides with: a lift's moving part, or nothing).
			FString FloorAbout = bFloor && Floor.GetComponent() ? Floor.GetComponent()->GetName() : FString(TEXT("nothing"));
			for (TActorIterator<ACECellActor> CellIt(GetWorld()); CellIt && bFloor; ++CellIt)
			{
				const FString About = CellIt->Describe(Floor);
				if (!About.IsEmpty()) { FloorAbout = About; break; }
			}
			int32 Section = -1;
			const UMaterialInterface* FloorMaterial = bFloor && Floor.GetComponent() && Floor.FaceIndex >= 0 ? Floor.GetComponent()->GetMaterialFromCollisionFaceIndex(Floor.FaceIndex, Section) : nullptr;
			FName Slot;
			if (const UStaticMeshComponent* SM = bFloor ? Cast<UStaticMeshComponent>(Floor.GetComponent()) : nullptr)
			{
				if (SM->GetStaticMesh() && SM->GetStaticMesh()->GetStaticMaterials().IsValidIndex(Section)) Slot = SM->GetStaticMesh()->GetStaticMaterials()[Section].MaterialSlotName;
			}
			UE_LOG(LogTemp, Log, TEXT("inspect floor hit: z %.1f, face %d, section %d (slot %s), material %s; you at %s cm (game %.0f %.0f)"), bFloor ? Floor.ImpactPoint.Z : 0.0, bFloor ? Floor.FaceIndex : -1, Section,
				*Slot.ToString(), FloorMaterial ? *FloorMaterial->GetName() : TEXT("-"), *Who->GetActorLocation().ToString(), Who->GetActorLocation().X * 0.7, -Who->GetActorLocation().Y * 0.7);
			const UPrimitiveComponent* Base = Who->GetMovementBase();
			UE_LOG(LogTemp, Log, TEXT("inspect floor: %s (%s); movement base %s (%s)"), *FloorAbout, bFloor && Floor.GetComponent() ? *Floor.GetComponent()->GetName() : TEXT("-"),
				Base ? *Base->GetName() : TEXT("none"), Base ? (Base->Mobility == EComponentMobility::Movable ? TEXT("movable") : TEXT("static")) : TEXT("-"));
		}
	}
	ClientMessage(Text);
	if (GEngine)
	{
		GEngine->AddOnScreenDebugMessage(-1, 15.f, FColor::Yellow, Text);
	}
}

void ACEPlayerController::pipboylight(int32 On)
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!Me) return;
	Me->SetPipboyLight(On < 0 ? !Me->IsPipboyLightOn() : On != 0);
}

void ACEPlayerController::sneak(int32 On)
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!Me) return;
	Me->SetSneaking(On < 0 ? !Me->IsSneaking() : On != 0);
}

void ACEPlayerController::breaklight()
{
	ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	if (!Me || !HasAuthority()) return;
	const UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FFormKey Best;
	double BestDistance = TNumericLimits<double>::Max();
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const FFormKey& Light : It->GetLightReferences())
		{
			FVector Where;
			if ((Scripts && Scripts->IsLightBroken(Light)) || !It->GetLightLocation(Light, Where)) continue;
			const double Distance = FVector::Dist(Where, Me->GetActorLocation());
			if (Distance < BestDistance) { BestDistance = Distance; Best = Light; }
		}
	}
	UE_LOG(LogCommonwealth, Display, TEXT("breaklight: %s (%.0f cm away): %s"), *Best.ToString(), BestDistance,
		!Best.IsNull() && Me->BreakLight(nullptr, Best) ? TEXT("broken") : TEXT("nothing broken"));
}

void ACEPlayerController::lights(float Radius)
{
	const APawn* Me = GetPawn();
	if (!Me) return;
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn()))
	{
		// Scripts' Actor.GetLightLevel is the second, x100.
		UE_LOG(LogCommonwealth, Log, TEXT("lights: light level here %.2f (stealth), %.2f (the place's, own lights left out)"), Body->GetLightLevel(true), Body->GetLightLevel(false));
	}
	const FVector From = Me->GetActorLocation();
	int32 Count = 0, Lit = 0;
	for (TObjectIterator<ULocalLightComponent> It; It; ++It)
	{
		ULocalLightComponent* L = *It;
		if (L->GetWorld() != GetWorld() || L->IsTemplate()) continue;
		const double Distance = FVector::Dist(L->GetComponentLocation(), From);
		if (Distance > Radius) continue;
		++Count;
		const bool bOn = L->IsRegistered() && L->IsVisible() && L->bAffectsWorld && L->Intensity > 0.f && L->SceneProxy != nullptr;
		Lit += bOn ? 1 : 0;
		const ACECellActor* Cell = Cast<ACECellActor>(L->GetOwner());
		UE_LOG(LogCommonwealth, Display, TEXT("lights: %s %s on %s (%.0f cm):%s intensity %.2f %s, radius %.0f, colour %s, visible %d, registered %d, proxy %d, shadows %d, light function %s"),
			bOn ? TEXT("LIT ") : TEXT("dark"), *L->GetClass()->GetName(), L->GetOwner() ? *L->GetOwner()->GetName() : TEXT("-"), Distance,
			Cell ? *Cell->DescribeLight(L) : TEXT(""), L->Intensity,
			*UEnum::GetValueAsString(L->IntensityUnits), L->AttenuationRadius, *L->GetLightColor().ToString(), L->IsVisible(), L->IsRegistered(),
			L->SceneProxy != nullptr, L->CastShadows, L->LightFunctionMaterial ? *L->LightFunctionMaterial->GetName() : TEXT("none"));
	}
	UE_LOG(LogCommonwealth, Display, TEXT("lights: %d within %.0f cm, %d lit"), Count, Radius, Lit);
}

void ACEPlayerController::presskey(const FString& Key, float Hold)
{
	const FKey K(*Key);
	if (!K.IsValid() || !FSlateApplication::IsInitialized()) { UE_LOG(LogCommonwealth, Warning, TEXT("presskey: no key %s"), *Key); return; }
	KeysHeard = 0;
	const bool bTaken = FSlateApplication::Get().ProcessKeyDownEvent(FKeyEvent(K, FModifierKeysState(), 0, false, 0, 0));
	// A window in the background (test runs) has its viewport ignore play keys: to the controller straight, as a
	// focused window would have sent it (only when it didn't get here: never twice).
	const bool bDirect = !bTaken && KeysHeard == 0;
	auto Direct = [K](ACEPlayerController* PC, EInputEvent Event)
	{
		if (PC) PC->InputKey(FInputKeyEventArgs(nullptr, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice(), K, Event, FPlatformTime::Cycles64()));
	};
	if (bDirect) Direct(this, IE_Pressed);
	UE_LOG(LogCommonwealth, Verbose, TEXT("presskey %s: %s"), *Key, bDirect ? TEXT("to the controller (not sent on by the viewport)") : TEXT("through the viewport"));
	FTimerHandle Handle;
	GetWorldTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [this, K, bDirect, Direct]()
	{
		if (FSlateApplication::IsInitialized()) FSlateApplication::Get().ProcessKeyUpEvent(FKeyEvent(K, FModifierKeysState(), 0, false, 0, 0));
		if (bDirect) Direct(this, IE_Released);
	}), FMath::Max(0.01f, Hold), false);
}

void ACEPlayerController::TogglePipBoy()
{
	if (!FrontEnd || FrontEnd->IsMessageBoxOpen()) return;
	if (FrontEnd->GetScreen() == FCEFrontEnd::EScreen::PipBoy) FrontEnd->Hide();
	else if (FrontEnd->GetScreen() == FCEFrontEnd::EScreen::None)
	{
		// None on the arm yet (the prologue): nothing to look at.
		const ACECharacter* Body = Cast<ACECharacter>(GetPawn());
		if (Body && Body->HasPipboy()) FrontEnd->Show(FCEFrontEnd::EScreen::PipBoy);
	}
}

void ACEPlayerController::mcm(const FString& ModName, int32 Page)
{
	if (!FrontEnd) return;
	if (!FrontEnd->ShowModSettings(ModName, Page)) UE_LOG(LogTemp, Warning, TEXT("mcm: no mod settings named %s"), *ModName);
}

void ACEPlayerController::mcmset(const FString& ModName, const FString& Control, const FString& Value)
{
	if (!FrontEnd || !FrontEnd->SetModSetting(ModName, Control, Value)) UE_LOG(LogTemp, Warning, TEXT("mcmset: no setting %s in %s"), *Control, *ModName);
}

void ACEPlayerController::mcmpreset(const FString& Args)
{
	if (!FrontEnd) return;
	FString Action = Args.TrimStartAndEnd(), Rest, SlotText, Name;
	if (Action.Split(TEXT(" "), &Action, &Rest)) Rest.TrimStartAndEnd().Split(TEXT(" "), &SlotText, &Name) || (SlotText = Rest.TrimStartAndEnd(), true);
	const int32 Slot = FCString::Atoi(*SlotText);
	if (Action.Equals(TEXT("apply"), ESearchCase::IgnoreCase))
	{
		const int32 Changed = FrontEnd->ApplyMcmPreset(Slot);
		UE_LOG(LogTemp, Log, TEXT("mcmpreset: slot %d %s"), Slot, Changed < 0 ? TEXT("not found") : *FString::Printf(TEXT("applied, %d values changed"), Changed));
	}
	else if (Action.Equals(TEXT("save"), ESearchCase::IgnoreCase))
	{
		UE_LOG(LogTemp, Log, TEXT("mcmpreset: saved to slot %d"), FrontEnd->SaveMcmPreset(Slot, Name));
	}
	else
	{
		for (const FMcmPreset& P : FrontEnd->GetMcmPresets()) UE_LOG(LogTemp, Log, TEXT("mcmpreset: slot %d \"%s\" (%d mods)"), P.Slot, *P.Name, P.Mods.Children.Num());
	}
}

void ACEPlayerController::radio(const FString& What)
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio) return;
	const TArray<UCEAudioSubsystem::FStation> Stations = Audio->GetStations();
	if (What.IsEmpty())
	{
		ClientMessage(FString::Printf(TEXT("Radio %s %.1f; %d stations heard"), Audio->IsPlayerRadioOn() ? TEXT("on") : TEXT("off"), Audio->GetPlayerRadioFrequency(), Stations.Num()));
		for (const UCEAudioSubsystem::FStation& S : Stations)
		{
			const FString Line = FString::Printf(TEXT("  %.1f %s%s (%s: %s)"), S.Frequency, *S.Name, S.bInRange ? TEXT("") : TEXT(", out of range"), *S.Transmitter.ToString(), *Audio->DescribeStation(S.Transmitter));
			ClientMessage(Line);
			UE_LOG(LogCommonwealth, Log, TEXT("radio:%s"), *Line);
		}
		return;
	}
	if (What.Equals(TEXT("off"), ESearchCase::IgnoreCase)) { Audio->SetPlayerRadio(false, Audio->GetPlayerRadioFrequency()); return; }
	if (What.IsNumeric()) { Audio->SetPlayerRadio(true, FCString::Atof(*What)); return; }
	for (const UCEAudioSubsystem::FStation& S : Stations)
	{
		if (S.Name.Contains(What)) { Audio->SetPlayerRadio(true, S.Frequency); ClientMessage(FString::Printf(TEXT("Tuned to %s (%.1f)"), *S.Name, S.Frequency)); return; }
	}
	ClientMessage(FString::Printf(TEXT("radio: no station \"%s\" heard yet"), *What));
}

void ACEPlayerController::playsound(const FString& What, const FString& Where, const FString& OutputModel)
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Audio || !Data) return;
	FVector At = FVector::ZeroVector;
	const bool b3D = Where.Equals(TEXT("at"), ESearchCase::IgnoreCase);
	if (b3D && GetPawn()) At = GetPawn()->GetActorLocation() + GetControlRotation().Vector() * 300.0;
	int32 Handle = 0;
	auto FormOf = [&](const FString& Text, uint32 Type)
	{
		FString Left, Right;
		return Text.Split(TEXT(":"), &Left, &Right) ? FFormKey(FName(*Left), FParse::HexNumber(*Right)) : Data->GetDatabase().FindByEditorId(Type, Text);
	};
	if (What.Contains(TEXT("/")) && !OutputModel.IsEmpty())
	{
		// "none": as a line with no output model of its own (the default for speech applies).
		const FFormKey Model = OutputModel.Equals(TEXT("none"), ESearchCase::IgnoreCase) ? FFormKey() : FormOf(OutputModel, CEData::MakeTag("SOPM"));
		Handle = Audio->PlayVoice(What, b3D ? &At : nullptr, nullptr, Model);
	}
	else if (What.Contains(TEXT("/")))
	{
		Handle = Audio->PlayFile(What, false, b3D ? &At : nullptr);
	}
	else
	{
		FFormKey Key;
		FString Left, Right;
		if (What.Split(TEXT(":"), &Left, &Right)) Key = FFormKey(FName(*Left), FParse::HexNumber(*Right));
		else Key = Data->GetDatabase().FindByEditorId(CEData::MakeTag("SNDR"), What);
		Handle = b3D ? Audio->Play(Key, At) : Audio->Play2D(Key);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("playsound %s: %s"), *What, Handle ? *FString::Printf(TEXT("handle %d"), Handle) : TEXT("nothing to play"));
}

void ACEPlayerController::audiorecord(float Seconds, const FString& Name, const FString& What)
{
	Seconds = FMath::Clamp(Seconds, 0.5f, 120.f);
	USoundSubmix* Submix = What.Equals(TEXT("reverb"), ESearchCase::IgnoreCase) ? Cast<USoundSubmix>(GetDefault<UAudioSettings>()->ReverbSubmix.TryLoad()) : nullptr;
	UAudioMixerBlueprintLibrary::StartRecordingOutput(this, Seconds, Submix);
	TWeakObjectPtr<USoundSubmix> WeakSubmix(Submix);
	const FString Dir = FPaths::ProjectSavedDir() / TEXT("AudioRecordings");
	FTimerHandle Timer;
	TWeakObjectPtr<ACEPlayerController> Self(this);
	GetWorldTimerManager().SetTimer(Timer, [Self, Dir, Name, WeakSubmix]()
	{
		if (!Self.IsValid()) return;
		UAudioMixerBlueprintLibrary::StopRecordingOutput(Self.Get(), EAudioRecordingExportType::WavFile, Name, Dir, WeakSubmix.Get());
		UE_LOG(LogCommonwealth, Log, TEXT("audiorecord: wrote %s/%s.wav"), *Dir, *Name);
	}, Seconds, false);
	UE_LOG(LogCommonwealth, Log, TEXT("audiorecord: recording %.1f s"), Seconds);
}

void ACEPlayerController::music(const FString& What)
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	if (!Audio) return;
	if (What.Equals(TEXT("stop"), ESearchCase::IgnoreCase))
	{
		Audio->PopMusic(TEXT("Console"));
		Audio->StopMusic();
	}
	else if (!What.Equals(TEXT("status"), ESearchCase::IgnoreCase))
	{
		UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		if (!Data) return;
		FString Left, Right;
		const FFormKey Key = What.Split(TEXT(":"), &Left, &Right) ? FFormKey(FName(*Left), FParse::HexNumber(*Right))
			: Data->GetDatabase().FindByEditorId(CEData::MakeTag("MUSC"), What);
		if (Key.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("music: no music type %s"), *What); return; }
		Audio->PushMusic(Key, TEXT("Console"));
	}
	UE_LOG(LogCommonwealth, Log, TEXT("music: %s"), *Audio->DescribeMusic());
}

void ACEPlayerController::audio(const FString& Record)
{
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this)) UE_LOG(LogCommonwealth, Log, TEXT("audio: %s"), *Audio->Describe());
	// "audio start" / "audio stop <name>": records the final mix to Saved/BouncedWavFiles/<name>.wav (checking what's audible).
	if (Record.Equals(TEXT("start"), ESearchCase::IgnoreCase))
	{
		UAudioMixerBlueprintLibrary::StartRecordingOutput(this, 30.f);
	}
	else if (Record.StartsWith(TEXT("stop"), ESearchCase::IgnoreCase))
	{
		FString Name = Record.Mid(4).TrimStartAndEnd();
		if (Name.IsEmpty()) Name = TEXT("Mix");
		UAudioMixerBlueprintLibrary::StopRecordingOutput(this, EAudioRecordingExportType::WavFile, Name, FString());
		UE_LOG(LogCommonwealth, Log, TEXT("audio: recorded %s.wav"), *Name);
	}
}

void ACEPlayerController::audiocheck(const FString& Path)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	const FString P = Path.Replace(TEXT("+"), TEXT(" "));
	TArray64<uint8> Bytes;
	FCEPcm Pcm;
	const double T0 = FPlatformTime::Seconds();
	if (!Data->GetVfs().ReadFile(P, Bytes, Error) || !CEAudio::Decode(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), Pcm, Error))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("audiocheck %s: %s"), *P, *Error);
		return;
	}
	const double Ms = (FPlatformTime::Seconds() - T0) * 1000.0;
	int32 Peak = 0;
	double Sum = 0;
	int64 Crossings = 0;
	for (int64 f = 0; f < Pcm.Frames(); ++f)
	{
		const int32 V = Pcm.Samples[f * Pcm.Channels];
		Peak = FMath::Max(Peak, FMath::Abs(V));
		Sum += double(V) * V;
		if (f && (Pcm.Samples[(f - 1) * Pcm.Channels] < 0) != (V < 0)) ++Crossings;
	}
	const double Rms = Pcm.Frames() ? FMath::Sqrt(Sum / Pcm.Frames()) : 0.0;
	UE_LOG(LogCommonwealth, Log, TEXT("audiocheck %s: %.3f s, %d ch, %d Hz, peak %d (%.1f dBFS), RMS %.0f (%.1f dBFS), ~%.0f Hz by zero crossings; %lld bytes in %.1f ms"),
		*P, Pcm.Seconds(), Pcm.Channels, Pcm.SampleRate, Peak, 20.0 * FMath::LogX(10.0, FMath::Max(1, Peak) / 32768.0), Rms, 20.0 * FMath::LogX(10.0, FMath::Max(1.0, Rms) / 32768.0),
		Pcm.Seconds() > 0 ? Crossings / 2.0 / Pcm.Seconds() : 0.0, Bytes.Num(), Ms);
}

void ACEPlayerController::scenes(const FString& QuestOrScene, int32 bLines)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	const FFormDatabase& Db = Data->GetDatabase();
	FFormKey Quest = Db.FindByEditorId(CEData::MakeTag("QUST"), QuestOrScene);
	const FFormKey One = Quest.IsNull() ? Db.FindByEditorId(CEData::MakeTag("SCEN"), QuestOrScene) : FFormKey();
	auto TextOf = [&](const FRecordText& T, FName Plugin) { return T.Id ? Data->GetLocalizedString(Plugin, T.Id) : T.Inline; };
	auto FirstLine = [&](const FFormKey& Topic) -> FString
	{
		if (Topic.IsNull() || !bLines) return FString();
		TArray<FString> Lines;
		for (const FFormKey& InfoKey : Db.GetTopicInfos(Topic))
		{
			FRecordData R;
			FDialogueInfo Info;
			const FLoadOrder::FEntry* Plugin = nullptr;
			if (!Db.Read(InfoKey, R, Error)) continue;
			Plugin = Data->GetLoadOrder().Find(R.Plugin);
			if (!CEData::DecodeDialogueInfo(R, Plugin && Plugin->Header.IsLocalized(), Info)) continue;
			FString Line = Info.Prompt.IsEmpty() ? FString() : TEXT("[") + TextOf(Info.Prompt, R.Plugin) + TEXT("] ");
			for (const FDialogueInfo::FResponse& Resp : Info.Responses) Line += TextOf(Resp.Text, R.Plugin) + TEXT(" ");
			Lines.Add(FString::Printf(TEXT("%s%s"), Info.Shared.IsNull() ? TEXT("") : TEXT("(shared) "), *Line.Left(110)));
			if (Lines.Num() >= 2) break;
		}
		return FString::Join(Lines, TEXT(" || "));
	};
	TArray<FFormKey> Scenes;
	if (!One.IsNull()) Scenes.Add(One);
	else for (const FFormKey& S : Db.GetFormsOfType(CEData::MakeTag("SCEN")))
	{
		FRecordData R;
		FSceneRecord Scene;
		if (Db.Read(S, R, Error) && CEData::DecodeScene(R, Scene) && Scene.Quest == Quest) Scenes.Add(S);
	}
	TArray<TPair<FString, FFormKey>> Sorted;
	for (const FFormKey& S : Scenes) { FRecordData R; FSceneRecord Scene; if (Db.Read(S, R, Error) && CEData::DecodeScene(R, Scene)) Sorted.Add({ Scene.EditorId, S }); }
	Sorted.Sort([](const auto& A, const auto& B) { return A.Key < B.Key; });
	UE_LOG(LogCommonwealth, Log, TEXT("scenes %s: %d"), *QuestOrScene, Sorted.Num());
	static const TCHAR* Types[] = { TEXT("dialogue"), TEXT("package"), TEXT("timer"), TEXT("player"), TEXT("start scene"), TEXT("npc response"), TEXT("radio") };
	for (const auto& Pair : Sorted)
	{
		FRecordData R;
		FSceneRecord Scene;
		Db.Read(Pair.Value, R, Error);
		CEData::DecodeScene(R, Scene);
		UE_LOG(LogCommonwealth, Log, TEXT("  %s %s flags %X, %d phases, actors %d, %d actions"), *Scene.EditorId, *Pair.Value.ToString(), Scene.Flags, Scene.Phases.Num(), Scene.Actors.Num(), Scene.Actions.Num());
		if (!One.IsNull() || Sorted.Num() <= 12)
		{
			for (int32 p = 0; p < Scene.Phases.Num(); ++p)
			{
				const FSceneRecord::FPhase& P = Scene.Phases[p];
				UE_LOG(LogCommonwealth, Log, TEXT("    phase %d '%s' start %d cond, complete %d cond, stages %d/%d"), p, *P.Name, P.StartConditions.Num(), P.CompletionConditions.Num(), P.StageOnStart, P.StageOnCompletion);
				for (const TArray<FCondition>* List : { &P.StartConditions, &P.CompletionConditions })
				{
					for (const FCondition& Cnd : *List)
					{
						UE_LOG(LogCommonwealth, Log, TEXT("      %s: function %d (%u %s, %u %s) run on %u %s alias %d, compare %d %g%s"), List == &P.StartConditions ? TEXT("start") : TEXT("complete"),
							Cnd.Function, Cnd.Param1, *Cnd.Param1Form.ToString(), Cnd.Param2, *Cnd.Param2Form.ToString(), Cnd.RunOn, *Cnd.Reference.ToString(), Cnd.Param3,
							int32(Cnd.Compare), Cnd.Value, Cnd.IsOr() ? TEXT(" OR") : TEXT(""));
					}
				}
			}
			for (const FSceneRecord::FAction& A : Scene.Actions)
			{
				const uint16 T = uint16(A.Type);
				UE_LOG(LogCommonwealth, Log, TEXT("    action %u %s alias %d phases %u-%u flags %X %s%s %s"), A.Index, T < 7 ? Types[T] : TEXT("?"), A.Alias, A.StartPhase, A.EndPhase, A.Flags,
					A.Type == FSceneRecord::EAction::Timer ? *FString::Printf(TEXT("%.1f-%.1f s "), A.TimerMin, A.TimerMax) : TEXT(""),
					A.Packages.Num() ? *FString::Printf(TEXT("%d packages "), A.Packages.Num()) : TEXT(""),
					*FirstLine(A.Type == FSceneRecord::EAction::PlayerDialogue ? A.PlayerTopics[0] : A.Topic));
			}
		}
	}
}

void ACEPlayerController::attachmod(const FString& Mod)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Body || !Data) return;
	if (Mod.Equals(TEXT("none"), ESearchCase::IgnoreCase)) { Body->ServerAttachWeaponMod(FCEFormRef()); return; }
	FFormKey Form;
	FString Plugin, Id;
	if (Mod.Split(TEXT(":"), &Plugin, &Id) && Plugin.Contains(TEXT("."))) Form = FFormKey(FName(*Plugin), FParse::HexNumber(*Id) & 0xFFFFFF);
	else Form = Data->GetDatabase().FindByEditorId(CEData::MakeTag("OMOD"), Mod);
	FRecordData Record;
	FObjectModInfo Info;
	if (Form.IsNull() || !Data->GetDatabase().Read(Form, Record, Error) || !CEData::DecodeObjectMod(Record, Info))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("attachmod: no object mod %s"), *Mod);
		return;
	}
	// Apparel mods: on the worn item they fit (one with a keyword the mod targets), host only.
	if (Info.FormType == CEData::MakeTag("ARMO"))
	{
		UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		for (const FCEFormRef& Worn : Body->GetAppearance().Worn)
		{
			FItemRecordInfo Item;
			if (!CEWorld::ReadItem(*Data, Worn.ToKey(), Item) || !Item.Keywords.ContainsByPredicate([&](const FFormKey& K) { return Info.TargetKeywords.Contains(K); })) continue;
			const bool bDone = Scripts && Scripts->CarriedItemMod && Scripts->CarriedItemMod(Body->GetScriptReference(), Worn.ToKey(), Form, true);
			UE_LOG(LogCommonwealth, Log, TEXT("attachmod: %s (%s) on worn %s: %s"), *Info.EditorId, *Form.ToString(), *Worn.ToKey().ToString(), bDone ? TEXT("fitted") : TEXT("not fitted"));
			return;
		}
		UE_LOG(LogCommonwealth, Warning, TEXT("attachmod: nothing worn takes %s"), *Info.EditorId);
		return;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("attachmod: %s (%s) on %s"), *Info.EditorId, *Form.ToString(), *Body->GetEquippedWeapon().ToString());
	Body->ServerAttachWeaponMod(FCEFormRef(Form));
}

void ACEPlayerController::innr(const FString& Rules)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	FFormKey Key = Rules.Contains(TEXT(":")) ? CEData::ParseFormKey(Rules) : Data->GetDatabase().FindByEditorId(CEData::MakeTag("INNR"), Rules);
	FRecordData R;
	FNamingRules Info;
	if (Key.IsNull() || !Data->GetDatabase().Read(Key, R, Error) || !CEData::DecodeNamingRules(R, Info)) { UE_LOG(LogCommonwealth, Log, TEXT("innr: no rules %s"), *Rules); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("innr %s (%s, from %s): target 0x%X, %d rulesets"), *Info.EditorId, *Key.ToString(), *R.Plugin.ToString(), Info.Target, Info.Rulesets.Num());
	for (int32 s = 0; s < Info.Rulesets.Num(); ++s)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("  ruleset %d: %d names"), s, Info.Rulesets[s].Names.Num());
		for (const FNamingRules::FName& N : Info.Rulesets[s].Names)
		{
			FString Keywords;
			for (const FFormKey& K : N.Keywords)
			{
				FRecordData KR;
				Keywords += TEXT(" ") + (Data->GetDatabase().Read(K, KR, Error) ? KR.GetString(CEData::MakeTag("EDID")) : K.ToString());
			}
			UE_LOG(LogCommonwealth, Log, TEXT("    \"%s\" [%u]%s%s"), *Data->GetFieldText(R, N.TextField), N.Index, *Keywords,
				N.bHasProperty ? *FString::Printf(TEXT(" property %u op %u %.2f"), N.Property, N.Op, N.PropertyValue) : TEXT(""));
		}
	}
}

void ACEPlayerController::weaponmods(const FString& Weapon)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	FFormKey Key = Data->GetDatabase().FindByEditorId(CEData::MakeTag("WEAP"), Weapon);
	FItemRecordInfo Info;
	if (Key.IsNull() || !CEWorld::ReadItem(*Data, Key, Info)) { UE_LOG(LogCommonwealth, Log, TEXT("weaponmods: no weapon %s"), *Weapon); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("weaponmods %s: %d default mods, attack %s equip %s"), *Weapon, Info.DefaultMods.Num(), *Info.AttackSound.ToString(), *Info.EquipSound.ToString());
	for (const FFormKey& M : Info.DefaultMods) UE_LOG(LogCommonwealth, Log, TEXT("  default %s"), *M.ToString());
	CEWorld::ForEachWeaponMod(*Data, Info, [](const FObjectModInfo& Mod)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("  mod %s: %d properties"), *Mod.EditorId, Mod.Properties.Num());
		for (const FObjectModInfo::FProperty& P : Mod.Properties)
		{
			UE_LOG(LogCommonwealth, Log, TEXT("    prop %d type %d fn %d v1 %08X v2 %08X %s"), P.Property, P.ValueType, P.Function, P.Value1, P.Value2, *P.Form.ToString());
		}
	});
	const ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	CEWorld::ApplyWeaponMods(*Data, Info, Body && Body->GetEquippedWeapon() == Key ? Body->GetAttachedWeaponMods() : TArray<FFormKey>());
	if (Body) Body->ApplyWeaponEdit(Key, Info);
	UE_LOG(LogCommonwealth, Log, TEXT("weaponmods %s applied: attack %s 2D %s equip %s unequip %s"), *Weapon, *Info.AttackSound.ToString(), *Info.Attack2DSound.ToString(), *Info.EquipSound.ToString(), *Info.UnequipSound.ToString());
	UE_LOG(LogCommonwealth, Log, TEXT("weaponmods %s zoom: %s x%.2f overlay %u imagespace %s offset %s, sighted %.2fs%s"), *Weapon, *Info.ZoomData.ToString(), Info.Zoom.FovMult,
		Info.Zoom.Overlay, *Info.Zoom.ImageSpaceModifier.ToString(), *Info.Zoom.CameraOffset.ToString(), Info.SightedTransitionSeconds, Info.Zoom.bHasScope ? TEXT(", has scope") : TEXT(""));
}

void ACEPlayerController::findforms(const FString& Type, const FString& Part, int32 Max)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data || Type.Len() != 4) return;
	const uint32 Tag = uint32(uint8(Type[0])) | uint32(uint8(Type[1])) << 8 | uint32(uint8(Type[2])) << 16 | uint32(uint8(Type[3])) << 24;
	TArray<FString> Lines;
	for (const FFormKey& Form : Data->GetDatabase().GetFormsOfType(Tag))
	{
		FRecordData R;
		if (!Data->GetDatabase().Read(Form, R, Error)) continue;
		const FString EditorId = R.GetString(CEData::MakeTag("EDID"));
		if (EditorId.Contains(Part)) Lines.Add(FString::Printf(TEXT("%s %s"), *EditorId, *Form.ToString()));
	}
	Lines.Sort();
	UE_LOG(LogCommonwealth, Log, TEXT("findforms %s *%s*: %d"), *Type, *Part, Lines.Num());
	for (int32 i = 0; i < FMath::Min(Max, Lines.Num()); ++i) UE_LOG(LogCommonwealth, Log, TEXT("  %s"), *Lines[i]);
}

void ACEPlayerController::findfield(const FString& Type, const FString& Field, int32 Max)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data || Type.Len() != 4 || Field.Len() != 4) return;
	auto Tag = [](const FString& S) { return uint32(uint8(S[0])) | uint32(uint8(S[1])) << 8 | uint32(uint8(S[2])) << 16 | uint32(uint8(S[3])) << 24; };
	const uint32 Want = Tag(Field);
	int32 Found = 0, Scanned = 0;
	for (const FFormKey& Form : Data->GetDatabase().GetFormsOfType(Tag(Type)))
	{
		FRecordData R;
		++Scanned;
		if (!Data->GetDatabase().Read(Form, R, Error)) continue;
		for (const FRecordData::FField& F : R.Fields)
		{
			if (F.Tag != Want) continue;
			FString Hex;
			for (int32 i = 0; i < FMath::Min(F.Size, 64); ++i) Hex += FString::Printf(TEXT("%02X%s"), R.Data[F.Offset + i], (i % 4 == 3) ? TEXT(" ") : TEXT(""));
			uint32 First = 0;
			R.Read(Want, 0, First);
			UE_LOG(LogCommonwealth, Log, TEXT("findfield %s %s %s (%d bytes): %s -> %s"), *Form.ToString(), *R.GetString(CEData::MakeTag("EDID")), *Field, F.Size, *Hex, *R.ResolveFormId(First).ToString());
			++Found;
			break;
		}
		if (Found >= Max) break;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("findfield %s %s: %d shown, %d scanned"), *Type, *Field, Found, Scanned);
}

void ACEPlayerController::vfsfind(const FString& Prefix, const FString& Suffix, int32 Max)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	const TArray<FString> Paths = Data->GetVfs().FindPaths(Prefix.ToLower(), Suffix.ToLower());
	TMap<FString, int32> ByExtension;
	for (const FString& P : Paths) ByExtension.FindOrAdd(FPaths::GetExtension(P))++;
	FString Counts;
	for (const TPair<FString, int32>& E : ByExtension) Counts += FString::Printf(TEXT(" %s=%d"), *E.Key, E.Value);
	UE_LOG(LogCommonwealth, Log, TEXT("vfsfind %s*%s: %d files:%s"), *Prefix, *Suffix, Paths.Num(), *Counts);
	for (int32 i = 0; i < FMath::Min(Max, Paths.Num()); ++i)
	{
		// Where the copy that wins comes from (the archive, or the loose file).
		FDataVfs::FLocation Where;
		const bool bFound = Data->GetVfs().Locate(Paths[i], Where);
		UE_LOG(LogCommonwealth, Log, TEXT("  %s <- %s"), *Paths[i], bFound ? *Where.Source : TEXT("?"));
	}
}

void ACEPlayerController::dumprecord(const FString& Form)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	FString Left, Right;
	FFormKey Key;
	if (Form.Split(TEXT(":"), &Left, &Right))
	{
		if (Left.Len() == 4 && !Left.Contains(TEXT(".")))
		{
			const uint32 Type = uint32(uint8(Left[0])) | uint32(uint8(Left[1])) << 8 | uint32(uint8(Left[2])) << 16 | uint32(uint8(Left[3])) << 24;
			Key = Data->GetDatabase().FindByEditorId(Type, Right);
		}
		else Key = FFormKey(FName(*Left), FParse::HexNumber(*Right));
	}
	FRecordData Record;
	if (Key.IsNull() || !Data->GetDatabase().Read(Key, Record, Error))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("dumprecord %s: not found %s"), *Form, *Error);
		return;
	}
	const uint32 T = Record.Type;
	UE_LOG(LogCommonwealth, Log, TEXT("dumprecord %s: %s %c%c%c%c from %s, %d fields"), *Form, *Key.ToString(), TCHAR(T & 0xFF), TCHAR((T >> 8) & 0xFF), TCHAR((T >> 16) & 0xFF), TCHAR(T >> 24), *Record.Plugin.ToString(), Record.Fields.Num());
	if (!Record.BaseOverride.IsNull()) UE_LOG(LogCommonwealth, Log, TEXT("  base swapped (Base Object Swapper) to %s"), *Record.BaseOverride.ToString());
	TMap<uint32, int32> Seen;
	for (const FRecordData::FField& F : Record.Fields)
	{
		const int32 Index = Seen.FindOrAdd(F.Tag)++;
		FString Hex;
		for (int32 i = 0; i < FMath::Min(F.Size, 512); ++i) Hex += FString::Printf(TEXT("%02X%s"), Record.Data[F.Offset + i], (i % 4 == 3) ? TEXT(" ") : TEXT(""));
		FString Extra;
		if (F.Size == 4) Extra = TEXT(" form ") + Record.GetFormKey(F.Tag, 0).ToString();
		if (F.Size > 1 && Record.Data[F.Offset + F.Size - 1] == 0 && FChar::IsPrint(TCHAR(Record.Data[F.Offset]))) Extra += TEXT(" \"") + FString(UTF8_TO_TCHAR(reinterpret_cast<const ANSICHAR*>(Record.Data.GetData() + F.Offset))) + TEXT("\"");
		UE_LOG(LogCommonwealth, Log, TEXT("  %c%c%c%c[%d] %d: %s%s"), TCHAR(F.Tag & 0xFF), TCHAR((F.Tag >> 8) & 0xFF), TCHAR((F.Tag >> 16) & 0xFF), TCHAR(F.Tag >> 24), Index, F.Size, *Hex, *Extra);
	}
}

/** The player ("player") or the nearest character whose base editor ID contains Who. */
static ACECharacter* FindCharacterNamed(ACEPlayerController& PC, const FString& Who)
{
	ACECharacter* Best = nullptr;
	if (Who.Equals(TEXT("player"), ESearchCase::IgnoreCase)) Best = Cast<ACECharacter>(PC.GetPawn());
	// "other": another player's body (multiplayer tests).
	else if (Who.Equals(TEXT("other"), ESearchCase::IgnoreCase))
	{
		for (TActorIterator<ACECharacter> It(PC.GetWorld()); It; ++It) if (!It->IsNpc() && *It != PC.GetPawn()) return *It;
	}
	else
	{
		UCEWorldSubsystem* World = PC.GetGameInstance() ? PC.GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		double BestDistance = TNumericLimits<double>::Max();
		for (TActorIterator<ACECharacter> It(PC.GetWorld()); It; ++It)
		{
			if (!It->IsNpc() || !Data) continue;
			// Its reference's form id (hex) names it exactly.
			if (!It->GetScriptReference().IsNull() && (Who.Contains(TEXT(":")) ? CEData::ParseFormKey(Who) == It->GetScriptReference()
				: FCString::Strtoui64(*Who, nullptr, 16) == It->GetScriptReference().LocalId)) return *It;
			FRecordData R;
			if (!Data->GetDatabase().Read(It->GetActorBase(), R, Error) || !R.GetString(CEData::MakeTag("EDID")).Contains(Who)) continue;
			const double D = PC.GetPawn() ? FVector::Dist(It->GetActorLocation(), PC.GetPawn()->GetActorLocation()) : 0.0;
			if (D < BestDistance) { BestDistance = D; Best = *It; }
		}
	}
	return Best;
}

void ACEPlayerController::knockdown(const FString& Who, float Speed)
{
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	if (!Body) { UE_LOG(LogCommonwealth, Warning, TEXT("knockdown: no %s"), *Who); return; }
	Body->KnockDown((-Body->GetActorForwardVector() + FVector(0.0, 0.0, 0.5)).GetSafeNormal() * Speed);
}

void ACEPlayerController::watchpose(const FString& Who, float Seconds)
{
	if (ACECharacter* Body = FindCharacterNamed(*this, Who)) Body->WatchPose(Seconds);
	else UE_LOG(LogCommonwealth, Warning, TEXT("watchpose: no %s"), *Who);
}

void ACEPlayerController::setessential(const FString& Who, int32 bOn)
{
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (Body && Scripts) Scripts->SetScriptEssential(Body->GetScriptReference(), bOn != 0);
	else UE_LOG(LogCommonwealth, Warning, TEXT("setessential: no %s"), *Who);
}

void ACEPlayerController::usebed(const FString& Who)
{
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Body || !Data) { UE_LOG(LogCommonwealth, Warning, TEXT("usebed: no %s"), *Who); return; }
	FFormKey Best;
	double BestDistance = 20000.0;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const ACECellActor::FUsable& U : It->FindUsables(Body->GetActorLocation(), 20000.0))
		{
			if (U.BaseType != CEData::MakeTag("FURN")) continue;
			FRecordData R;
			if (!Data->GetDatabase().Read(U.Base, R, Error)) continue;
			const FString Id = R.GetString(CEData::MakeTag("EDID"));
			if (!(Id.Contains(TEXT("Bed")) || Id.Contains(TEXT("Sleep")))) continue;
			const double D = FVector::Dist(U.Transform.GetLocation(), Body->GetActorLocation());
			if (D < BestDistance) { BestDistance = D; Best = U.Reference; }
		}
	}
	UE_LOG(LogCommonwealth, Log, TEXT("usebed: %s -> %s (%.0f cm)"), *Who, *Best.ToString(), BestDistance);
	if (!Best.IsNull()) Body->UseFurnitureReference(Best);
}

void ACEPlayerController::standup(const FString& Who)
{
	if (ACECharacter* Body = FindCharacterNamed(*this, Who)) Body->LeaveFurniture();
}

void ACEPlayerController::mfg(const FString& Who, int32 Id, int32 Intensity)
{
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Body || !Scripts) { UE_LOG(LogCommonwealth, Warning, TEXT("mfg: no %s"), *Who); return; }
	TArray<uint8> Values;
	if (Id >= 0)
	{
		if (const FCEFaceExpression* Face = Scripts->FindFaceExpression(Body->GetScriptReference())) Values = Face->Values;
		Values.SetNumZeroed(CEWorld::NumMfgMorphs);
		if (Id < CEWorld::NumMfgMorphs) Values[Id] = uint8(FMath::Clamp(Intensity, 0, 100));
	}
	Scripts->SetFaceExpression(Body->GetScriptReference(), MoveTemp(Values));
	UE_LOG(LogCommonwealth, Log, TEXT("mfg: %s %s = %d"), *Body->GetScriptReference().ToString(), Id >= 0 ? *CEWorld::MfgMorphName(Id).ToString() : TEXT("neutral"), Intensity);
}

void ACEPlayerController::artobject(const FString& Who, const FString& Art, float Seconds)
{
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	const FFormKey Key = CEData::ParseFormKey(Art);
	if (!Body || !Scripts || Key.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("artobject: no %s or no form %s"), *Who, *Art); return; }
	Scripts->SetArtObject(Body->GetScriptReference(), Key, Seconds);
}

void ACEPlayerController::soundcat(const FString& Category)
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(this);
	const FFormKey Key = CEData::ParseFormKey(Category);
	if (!Audio || Key.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("soundcat: no audio or no form %s"), *Category); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("soundcat %s: %s"), *Category, *Audio->DescribeCategory(Key));
}

void ACEPlayerController::blastat(const FString& Who, const FString& Explosion, float Distance, const FString& By)
{
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	UCEFireSystem* Fire = UCEFireSystem::Get(this);
	const FFormKey Form = Fire ? Fire->ExplosionNamed(*Explosion) : FFormKey();
	if (!Body || Form.IsNull()) { UE_LOG(LogCommonwealth, Warning, TEXT("blastat: no %s or no explosion %s"), *Who, *Explosion); return; }
	const FVector At = Body->GetActorLocation() + Body->GetActorForwardVector() * Distance - FVector(0.0, 0.0, 60.0);
	ACECharacter* Thrower = By.IsEmpty() ? Cast<ACECharacter>(GetPawn()) : FindCharacterNamed(*this, By);
	if (Thrower && Thrower != Body) UE_LOG(LogCommonwealth, Log, TEXT("blastat: thrown by %s, %s its side"), *Thrower->GetScriptReference().ToString(), Body->IsOnSideOf(*Thrower) ? TEXT("on") : TEXT("not on"));
	Fire->Explode(At, Form, Thrower, FFormKey());
}

void ACEPlayerController::graphevents(const FString& Who, const FString& Filter)
{
	ACECharacter* Best = FindCharacterNamed(*this, Who);
	if (!Best) { UE_LOG(LogCommonwealth, Warning, TEXT("graphevents: no %s"), *Who); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("graphevents %s: %s"), *Who, *Best->DescribeGraphEvents(Filter));
}


void ACEPlayerController::graphtree(const FString& Who, int32 FirstPerson)
{
	ACECharacter* Best = FindCharacterNamed(*this, Who);
	if (!Best) { UE_LOG(LogCommonwealth, Warning, TEXT("graphtree: no %s"), *Who); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("graphtree %s:%s"), *Who, *Best->DescribeGraphTree(FirstPerson != 0));
}

void ACEPlayerController::fpevent(const FString& Events)
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->SendFirstPersonEvents(Events);
}

void ACEPlayerController::fppipboy(int32 bIn)
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->SwapFirstPersonPipboy(bIn != 0);
}

void ACEPlayerController::ToggleQuickBoy()
{
	if (FrontEnd) FrontEnd->ToggleQuickBoy();
}

void ACEPlayerController::quickboy()
{
	ToggleQuickBoy();
}

void ACEPlayerController::pipwristdump()
{
	if (FrontEnd) FrontEnd->DumpPipWrist(FPaths::ProjectSavedDir() / TEXT("PipWrist.png"));
}

void ACEPlayerController::attack(int32 Count)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	for (int32 i = 0; i < FMath::Clamp(Count, 1, 50); ++i)
	{
		FTimerHandle Handle;
		GetWorldTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(Body, [Body] { Body->ServerAttack(); }), 0.05f + i * 0.4f, false);
	}
}

void ACEPlayerController::click()
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	UE_LOG(LogCommonwealth, Log, TEXT("click: %s"), Body->IsInConversation() ? TEXT("in a conversation") : TEXT("attack"));
	Body->ClickAttack();
}

void ACEPlayerController::modav(const FString& Who, const FString& Value, float Amount)
{
	if (!HasAuthority()) return;
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	const FFormKey Form = Data ? FindItem(*Data, Value) : FFormKey();
	if (!Body || Form.IsNull() || !Scripts) { UE_LOG(LogCommonwealth, Warning, TEXT("modav: no %s or %s"), *Value, *Who); return; }
	const FFormKey Ref = Body->GetScriptReference();
	Scripts->SetActorCurrentValue(Ref, Form, Scripts->GetActorValue(Ref, Form) + Amount);
	UE_LOG(LogCommonwealth, Log, TEXT("modav: %s %s now %.1f"), *Ref.ToString(), *Form.ToString(), Scripts->GetActorValue(Ref, Form));
}

void ACEPlayerController::crit()
{
	if (!HasAuthority()) return;
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn()))
	{
		Body->bNextHitCritical = true;
		UE_LOG(LogCommonwealth, Log, TEXT("crit: the next hit is a critical"));
	}
}

void ACEPlayerController::hurt(const FString& Who, float Damage, const FString& By)
{
	if (!HasAuthority()) return;
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	// The striker: the player, or the named character (an enemy's hit on the player, for defeat mods' OnHit).
	ACECharacter* Striker = By.IsEmpty() ? Cast<ACECharacter>(GetPawn()) : FindCharacterNamed(*this, By);
	if (!Body || !Striker) { UE_LOG(LogCommonwealth, Warning, TEXT("hurt: no %s or %s"), *Who, *By); return; }
	// Negative: down to that percentage of its health (tests that need it at a given health whatever hit it before).
	if (Damage < 0.f) Damage = FMath::Max(0.f, Body->GetHealth() + Damage * 0.01f * Body->GetHealthMax());
	UE_LOG(LogCommonwealth, Log, TEXT("hurt: %s for %.1f by %s"), *Body->GetScriptReference().ToString(), Damage, *Striker->GetScriptReference().ToString());
	// An NPC striker is fighting whoever it hit, as one that attacked would be.
	if (Striker->IsNpc() && Striker != Body && Striker->GetCombatTarget() != Body) Striker->StartCombatWith(Body);
	Body->ApplyDamage(Damage, Striker, FFormKey());
}

void ACEPlayerController::strike(const FString& Who, const FString& By, int32 Power)
{
	if (!HasAuthority()) return;
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	ACECharacter* Striker = FindCharacterNamed(*this, By);
	if (!Body || !Striker) { UE_LOG(LogCommonwealth, Warning, TEXT("strike: no %s or %s"), *Who, *By); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("strike: %s by %s%s"), *Body->GetScriptReference().ToString(), *Striker->GetScriptReference().ToString(), Power ? TEXT(" (power attack)") : TEXT(""));
	Striker->DebugMeleeStrike(Body, Power != 0);
}

void ACEPlayerController::saytest(const FString& Who, const FString& Text, float Seconds)
{
	if (!HasAuthority()) return;
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	ACEGameState* State = GetWorld()->GetGameState<ACEGameState>();
	if (!Body || !State) { UE_LOG(LogCommonwealth, Warning, TEXT("saytest: no %s"), *Who); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("saytest: %s at %.0f cm"), *Body->GetScriptReference().ToString(), GetPawn() ? FVector::Dist(GetPawn()->GetActorLocation(), Body->GetActorLocation()) : 0.0);
	State->SpeakForAll(FString(), TEXT("Test Speaker"), Text.Replace(TEXT("_"), TEXT(" ")), Seconds, Body, nullptr, FFormKey(), Body->GetScriptReference(), false);
}

void ACEPlayerController::shotat(const FString& Who, const FString& Weapon, int32 Shots, float Height)
{
	if (!HasAuthority()) return;
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	const FFormKey Form = Data ? FindItem(*Data, Weapon) : FFormKey();
	FItemRecordInfo Info;
	if (!Body || Form.IsNull() || !CEWorld::ReadItem(*Data, Form, Info) || Info.Kind != EItemKind::Weapon) { UE_LOG(LogCommonwealth, Warning, TEXT("shotat: no %s or weapon %s"), *Who, *Weapon); return; }
	const FVector Feet = Body->GetActorLocation() - FVector(0, 0, Body->GetSimpleCollisionHalfHeight());
	const FVector Target = Feet + FVector(0, 0, Height);
	FCEHit Hit;
	Hit.Damage = CEWorld::WeaponDamageByType(Info);
	Hit.Weapon = Form;
	Hit.bHasLine = true;
	Hit.LineFrom = Target + Body->GetActorForwardVector() * 300.0;
	Hit.LineTo = Target - Body->GetActorForwardVector() * 50.0;
	for (int32 i = 0; i < Shots; ++i)
	{
		const float Before = Body->GetHealth();
		Body->TakeHit(Hit, nullptr);
		UE_LOG(LogCommonwealth, Log, TEXT("shotat: %s with %s: health %.1f -> %.1f"), *Body->GetScriptReference().ToString(), *Info.EditorId, Before, Body->GetHealth());
	}
}

void ACEPlayerController::cast(const FString& Spell, const FString& Who)
{
	if (!HasAuthority()) return;
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	const FFormKey Form = Data ? FindItem(*Data, Spell) : FFormKey();
	if (!Body || Form.IsNull() || !Scripts) { UE_LOG(LogCommonwealth, Warning, TEXT("cast: no %s or %s"), *Spell, *Who); return; }
	const ACECharacter* Me = Cast<ACECharacter>(GetPawn());
	const int32 N = Scripts->CastSpell(Form, Me ? Me->GetScriptReference() : FFormKey(), Body->GetScriptReference());
	UE_LOG(LogCommonwealth, Log, TEXT("cast: %s on %s: %d effects"), *Form.ToString(), *Body->GetScriptReference().ToString(), N);
}

void ACEPlayerController::kill(const FString& Who)
{
	if (!HasAuthority()) return;
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	if (!Body) { UE_LOG(LogCommonwealth, Warning, TEXT("kill: no %s"), *Who); return; }
	Body->Kill(Cast<ACECharacter>(GetPawn()) == Body ? nullptr : Cast<ACECharacter>(GetPawn()));
}

void ACEPlayerController::save(const FString& Slot)
{
	ServerSaveGame(Slot);
}

void ACEPlayerController::load(const FString& Slot)
{
	FString Pick = Slot;
	const TArray<FCESaveHeader> Saves = CESave::List();
	if (Pick.IsEmpty())
	{
		if (Saves.IsEmpty()) { ClientNotification(TEXT("No saved games.")); return; }
		Pick = Saves[0].Slot;
	}
	else if (!Saves.ContainsByPredicate([&Pick](const FCESaveHeader& H) { return H.Slot == Pick; }))
	{
		// Part of a name will do (load 0019 for "Save 0019": a name with a space is one word only in quotes); the
		// newest that has it.
		if (const FCESaveHeader* Match = Saves.FindByPredicate([&Pick](const FCESaveHeader& H) { return H.Slot.Contains(Pick); })) Pick = Match->Slot;
	}
	ServerLoadGame(Pick);
}

void ACEPlayerController::ServerSaveGame_Implementation(const FString& Slot)
{
	ACEGameMode* GameMode = GetWorld()->GetAuthGameMode<ACEGameMode>();
	if (!GameMode) return;
	if (!IsLocalController()) { ClientNotification(TEXT("Only the host can save.")); return; }
	const FString Message = GameMode->SaveGame(Slot);
	if (!Message.IsEmpty()) ClientNotification(Message);
}

void ACEPlayerController::ServerLoadGame_Implementation(const FString& Slot)
{
	ACEGameMode* GameMode = GetWorld()->GetAuthGameMode<ACEGameMode>();
	if (!GameMode) return;
	if (!IsLocalController()) { ClientNotification(TEXT("Only the host can load.")); return; }
	ClientNotification(GameMode->LoadGame(Slot));
}

void ACEPlayerController::ClientLoadedCharacter_Implementation()
{
	bCharGenWhenReady = false;
	if (FrontEnd && FrontEnd->GetScreen() == FCEFrontEnd::EScreen::CharGen) FrontEnd->Hide();
}

void ACEPlayerController::animparts(const FString& Reference)
{
	const FFormKey Key = CEData::ParseFormKey(Reference);
	int32 N = 0;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		for (const FString& Line : It->DescribeAnimatedParts(Key))
		{
			UE_LOG(LogTemp, Log, TEXT("animparts %s: %s"), *Key.ToString(), *Line);
			++N;
		}
	}
	if (N == 0) UE_LOG(LogTemp, Log, TEXT("animparts %s: no moving parts loaded"), *Key.ToString());
}

void ACEPlayerController::traceahead(float Distance)
{
	APawn* Me = GetPawn();
	if (!Me) return;
	const FVector Feet = Me->GetActorLocation() - FVector(0, 0, Me->GetSimpleCollisionHalfHeight());
	const FVector Ahead = FRotator(0, GetControlRotation().Yaw, 0).Vector();
	UE_LOG(LogTemp, Log, TEXT("traceahead from game %.0f %.0f %.0f yaw %.0f"), Feet.X * 0.7, -Feet.Y * 0.7, Feet.Z * 0.7, GetControlRotation().Yaw);
	for (const float Up : { 20.f, 50.f, 90.f, 140.f, 180.f })
	{
		for (const float Side : { -30.f, 0.f, 30.f })
		{
			const FVector From = Feet + FVector(0, 0, Up) + FVector(-Ahead.Y, Ahead.X, 0) * Side;
			FCollisionQueryParams Params(SCENE_QUERY_STAT(CETraceAhead), true, Me);
			FHitResult Hit;
			if (!GetWorld()->LineTraceSingleByChannel(Hit, From, From + Ahead * Distance, ECC_Pawn, Params)) continue;
			FString About;
			for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
			{
				About = It->Describe(Hit);
				if (!About.IsEmpty()) break;
			}
			UE_LOG(LogTemp, Log, TEXT("  up %.0f side %.0f: %.0f cm: %s [%s on %s, %s, visible %d]"), Up, Side, Hit.Distance, *About.Left(320),
				Hit.GetComponent() ? *Hit.GetComponent()->GetName() : TEXT("-"), Hit.GetActor() ? *Hit.GetActor()->GetName() : TEXT("-"),
				Hit.GetComponent() ? *Hit.GetComponent()->GetClass()->GetName() : TEXT("-"), Hit.GetComponent() ? int32(Hit.GetComponent()->IsVisible()) : -1);
		}
	}
}

void ACEPlayerController::nearrefs(float Radius, const FString& Filter)
{
	const APawn* Me = GetPawn();
	if (!Me) return;
	const FVector3f Here = CEWorld::ToGamePosition(Me->GetActorLocation());
	TArray<FString> Lines;
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It) It->ListItemsNear(Here, Radius, Filter.ToLower(), Lines);
	UE_LOG(LogCommonwealth, Log, TEXT("nearrefs %.0f '%s' from game %.0f %.0f %.0f: %d"), Radius, *Filter, Here.X, Here.Y, Here.Z, Lines.Num());
	for (const FString& L : Lines) UE_LOG(LogCommonwealth, Log, TEXT("  %s"), *L);
}

void ACEPlayerController::traceat(float X, float Y, float Z)
{
	const FVector Top(X / 0.7, -Y / 0.7, Z / 0.7);
	TArray<FHitResult> Hits;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CETraceAt), true, GetPawn());
	Params.bReturnFaceIndex = true;
	// Overlap-style multi trace: each component once, top down.
	FVector From = Top;
	for (int32 i = 0; i < 12; ++i)
	{
		FHitResult Hit;
		if (!GetWorld()->LineTraceSingleByChannel(Hit, From, Top - FVector(0, 0, 2000), ECC_Pawn, Params)) break;
		Hits.Add(Hit);
		Params.AddIgnoredComponent(Hit.GetComponent());
		From = Hit.ImpactPoint + FVector(0, 0, 1);
	}
	UE_LOG(LogTemp, Log, TEXT("traceat %.0f %.0f from %.0f: %d surfaces"), X, Y, Z, Hits.Num());
	for (const FHitResult& Hit : Hits)
	{
		FString About = Hit.GetComponent() ? Hit.GetComponent()->GetName() : FString(TEXT("?"));
		for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
		{
			const FString D = It->Describe(Hit);
			if (!D.IsEmpty()) { About = D.Left(320); break; }
		}
		int32 Section = -1;
		if (Hit.GetComponent() && Hit.FaceIndex >= 0) Hit.GetComponent()->GetMaterialFromCollisionFaceIndex(Hit.FaceIndex, Section);
		UE_LOG(LogTemp, Log, TEXT("  game z %.0f: %s [%s, section %d, %s]"), Hit.ImpactPoint.Z * 0.7, *About, Hit.GetComponent() ? *Hit.GetComponent()->GetName() : TEXT("-"), Section,
			Hit.GetComponent() && Hit.GetComponent()->Mobility == EComponentMobility::Movable ? TEXT("movable") : TEXT("static"));
	}
}

void ACEPlayerController::nifshapes(const FString& Path)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	TArray64<uint8> Bytes;
	FNifMesh Mesh;
	if (!Data->GetVfs().ReadFile(Path, Bytes, Error) || !CEData::ReadNif(Bytes, Mesh, Error))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("nifshapes %s: %s"), *Path, *Error);
		return;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("nifshapes %s: %d shapes, %d parts"), *Path, Mesh.Shapes.Num(), Mesh.Parts.Num());
	for (int32 i = 0; i < Mesh.Shapes.Num(); ++i)
	{
		const FNifShape& S = Mesh.Shapes[i];
		FBox3f Box(ForceInit);
		for (const FVector3f& V : S.Positions) Box += V;
		// Whether its triangles cover the middle of its own footprint (a lid, not a ring).
		const FVector2f Mid(Box.GetCenter().X, Box.GetCenter().Y);
		bool bCovers = false;
		for (int32 t = 0; t + 2 < S.Indices.Num() && !bCovers; t += 3)
		{
			if (!S.Positions.IsValidIndex(S.Indices[t]) || !S.Positions.IsValidIndex(S.Indices[t + 1]) || !S.Positions.IsValidIndex(S.Indices[t + 2])) continue;
			const FVector2f A(S.Positions[S.Indices[t]]), B(S.Positions[S.Indices[t + 1]]), C(S.Positions[S.Indices[t + 2]]);
			const float D1 = FVector2f::CrossProduct(B - A, Mid - A), D2 = FVector2f::CrossProduct(C - B, Mid - B), D3 = FVector2f::CrossProduct(A - C, Mid - C);
			bCovers = (D1 >= 0 && D2 >= 0 && D3 >= 0) || (D1 <= 0 && D2 <= 0 && D3 <= 0);
		}
		uint8 AlphaLow = 255, AlphaHigh = 0;
		for (const FColor& C : S.Colors) { AlphaLow = FMath::Min(AlphaLow, C.A); AlphaHigh = FMath::Max(AlphaHigh, C.A); }
		UE_LOG(LogCommonwealth, Log, TEXT("  shape %d '%s' part %d: %d triangles, x %.0f..%.0f y %.0f..%.0f z %.0f..%.0f, %s%s%s; flags %08x %08x, %d vertex colours (alpha %d..%d)"), i, *S.Name, S.Part, S.Indices.Num() / 3,
			Box.Min.X, Box.Max.X, Box.Min.Y, Box.Max.Y, Box.Min.Z, Box.Max.Z, *S.Shader.MaterialPath, S.Shader.bEffect ? TEXT(" (effect)") : TEXT(""),
			bCovers ? TEXT(", covers its middle") : TEXT(""), S.Shader.Flags1, S.Shader.Flags2, S.Colors.Num(), S.Colors.Num() ? AlphaLow : 0, AlphaHigh);
	}
	for (int32 p = 0; p < Mesh.Parts.Num(); ++p)
	{
		const FNifPart& Part = Mesh.Parts[p];
		UE_LOG(LogCommonwealth, Log, TEXT("  part %d '%s' (parent %d): rest at %s"), p, *Part.Node, Part.Parent, *FVector3f(Part.Rest.Translation).ToString());
	}
	// Each sequence: how long, and where the parts it moves start and end (translations).
	for (const FNifSequence& Q : Mesh.Sequences)
	{
		FString Moves;
		for (const FNifTrack& T : Q.Tracks)
		{
			if (T.Translations.Num() < 1 || !Mesh.Parts.IsValidIndex(T.Part)) continue;
			const FVector3f A = T.Translations[0].Value, B = T.Translations.Last().Value;
			if (A.Equals(B, 0.5f) && A.Equals(Mesh.Parts[T.Part].Rest.Translation, 0.5f)) continue; // (held at rest)
			Moves += FString::Printf(TEXT(" [%s z %.0f->%.0f]"), *Mesh.Parts[T.Part].Node, A.Z, B.Z);
		}
		UE_LOG(LogCommonwealth, Log, TEXT("  sequence '%s' %.2f..%.2f s, %d tracks:%s"), *Q.Name, Q.StartTime, Q.StopTime, Q.Tracks.Num(), *Moves);
	}
}

void ACEPlayerController::nifphysics(const FString& Path)
{
	UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	TArray64<uint8> Bytes;
	FNifMesh Mesh;
	if (!Data->GetVfs().ReadFile(Path, Bytes, Error) || !CEData::ReadNif(Bytes, Mesh, Error))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("nifphysics %s: %s"), *Path, *Error);
		return;
	}
	const FHavokPhysics& P = Mesh.Physics;
	UE_LOG(LogCommonwealth, Log, TEXT("nifphysics %s: %d bodies, %d constraints"), *Path, P.Bodies.Num(), P.Constraints.Num());
	for (int32 i = 0; i < P.Bodies.Num(); ++i)
	{
		const FHavokBody& B = P.Bodies[i];
		int32 Verts = 0;
		for (const FHavokConvex& C : B.Convexes) Verts += C.Vertices.Num();
		UE_LOG(LogCommonwealth, Log, TEXT("  body %d '%s' %s mass %.1f layer %d pos %s rot %s, %d pieces (%d vertices, radius %.3f)%s"), i, *B.Node,
			B.bDynamic ? TEXT("dynamic") : TEXT("fixed"), B.Mass, B.Layer, *B.Position.ToString(), *B.Rotation.ToString(), B.Convexes.Num(), Verts,
			B.Convexes.Num() ? B.Convexes[0].Radius : 0.f, B.bShapeComplete ? TEXT("") : TEXT(" (incomplete)"));
		if (B.Convexes.Num())
		{
			FString Points;
			for (const FVector3f& V : B.Convexes[0].Vertices) Points += FString::Printf(TEXT(" (%.2f %.2f %.2f)"), V.X, V.Y, V.Z);
			UE_LOG(LogCommonwealth, Log, TEXT("    points%s"), *Points);
		}
	}
	for (const FHavokConstraint& C : P.Constraints)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("  constraint %s: %d -> %d, cone %.2f twist %.2f..%.2f, pivotA %s pivotB %s"), *C.Class, C.BodyA, C.BodyB,
			C.ConeAngle, C.MinAngle, C.MaxAngle, *C.PivotA.ToString(), *C.PivotB.ToString());
	}
}

void ACEPlayerController::placeother(float Distance)
{
	APawn* Me = GetPawn();
	ACECharacter* Other = Me && HasAuthority() ? FindCharacterNamed(*this, TEXT("other")) : nullptr;
	if (!Other) { UE_LOG(LogCommonwealth, Warning, TEXT("placeother: no other player (host only)")); return; }
	const FVector Ahead = FRotator(0.0, GetControlRotation().Yaw, 0.0).Vector();
	const FVector At = Me->GetActorLocation() + Ahead * Distance;
	Other->SetActorLocationAndRotation(At, (-Ahead).Rotation(), false, nullptr, ETeleportType::TeleportPhysics);
	if (AController* Them = Other->GetController()) Them->ClientSetRotation((-Ahead).Rotation());
	UE_LOG(LogCommonwealth, Log, TEXT("placeother: %s at %s"), *Other->GetName(), *At.ToCompactString());
}

void ACEPlayerController::aiinfo(const FString& Who)
{
	const ACECharacter* Body = FindCharacterNamed(*this, Who);
	if (!Body) { UE_LOG(LogCommonwealth, Warning, TEXT("aiinfo: no %s"), *Who); return; }
	UE_LOG(LogCommonwealth, Log, TEXT("aiinfo %s (%s): %s"), *Who, *Body->GetActorReference().ToString(), *Body->DescribeAI());
}

void ACEPlayerController::lookatnpc(const FString& Who, const FString& Bone)
{
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	if (!Body) { UE_LOG(LogCommonwealth, Warning, TEXT("lookatnpc: no %s"), *Who); return; }
	FVector From;
	FRotator Unused;
	GetPlayerViewPoint(From, Unused);
	// At a bone if one's named (a head, for headshots), else the middle of the body.
	const FVector To = !Bone.IsEmpty() && Body->GetMesh()->GetBoneIndex(FName(*Bone)) != INDEX_NONE ? Body->GetMesh()->GetBoneLocation(FName(*Bone)) : Body->GetMesh()->Bounds.Origin;
	SetControlRotation((To - From).Rotation());
	UE_LOG(LogCommonwealth, Log, TEXT("lookatnpc %s (%s): %.0f cm away, body at %s bounds %s, actor at %s, furniture %d"), *Who, *Body->GetActorReference().ToString(), FVector::Dist(To, From), *To.ToCompactString(), *Body->GetMesh()->Bounds.BoxExtent.ToString(), *Body->GetActorLocation().ToCompactString(), Body->IsUsingFurniture() ? 1 : 0);
	// How high its skeleton holds it (the top of the hierarchy, in the mesh's space).
	FString Bones;
	for (int32 b = 0; b < FMath::Min(8, Body->GetMesh()->GetNumBones()); ++b)
	{
		Bones += FString::Printf(TEXT(" %s=%.0f"), *Body->GetMesh()->GetBoneName(b).ToString(), Body->GetMesh()->GetBoneTransform(b, FTransform::Identity).GetLocation().Z);
	}
	UE_LOG(LogCommonwealth, Log, TEXT("lookatnpc %s: bone heights%s"), *Who, *Bones);
	// The spine to the head (where a body's torso and head hang), each mesh's own: position and scale.
	TArray<USkeletalMeshComponent*> Parts;
	Body->GetComponents(Parts);
	for (const USkeletalMeshComponent* Part : Parts)
	{
		if (!Part->GetSkeletalMeshAsset()) continue;
		FString Chain;
		for (int32 b = 0; b < Part->GetNumBones(); ++b)
		{
			const FString Name = Part->GetBoneName(b).ToString();
			if (!Name.Contains(TEXT("Spine")) && !Name.Contains(TEXT("Chest")) && !Name.Contains(TEXT("Neck")) && !Name.Equals(TEXT("HEAD"), ESearchCase::IgnoreCase) && !Name.Contains(TEXT("Hunch"))) continue;
			const FTransform T = Part->GetBoneTransform(b, FTransform::Identity);
			const TArray<FTransform>& Rest = Part->GetSkeletalMeshAsset()->GetRefSkeleton().GetRefBonePose();
			Chain += FString::Printf(TEXT(" %s=(%s s%.2f rest s%.2f)"), *Name, *T.GetLocation().ToCompactString(), T.GetScale3D().GetMax(),
				Rest.IsValidIndex(b) ? Rest[b].GetScale3D().GetMax() : -1.0);
		}
		UE_LOG(LogCommonwealth, Log, TEXT("lookatnpc %s: %s (%d bones, leader %s):%s"), *Who, *GetNameSafe(Part->GetSkeletalMeshAsset()), Part->GetNumBones(),
			*GetNameSafe(Part->LeaderPoseComponent.Get()), *Chain);
	}
	// What hangs from its bones (held objects, art objects), and how high above its feet.
	TArray<UStaticMeshComponent*> Held;
	Body->GetComponents(Held);
	for (const UStaticMeshComponent* C : Held)
	{
		if (C->GetAttachSocketName().IsNone() || !C->GetStaticMesh()) continue;
		UE_LOG(LogCommonwealth, Log, TEXT("lookatnpc %s: %s on %s, %.0f cm up, %.0f cm out"), *Who, *C->GetStaticMesh()->GetName(), *C->GetAttachSocketName().ToString(),
			C->GetComponentLocation().Z - Body->GetActorLocation().Z + Body->GetSimpleCollisionHalfHeight(), FVector::Dist2D(C->GetComponentLocation(), Body->GetActorLocation()));
	}
}

void ACEPlayerController::reload()
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->ConsoleReload();
}

void ACEPlayerController::naf(const FString& Command, const FString& Arg, const FString& Who)
{
	UCEScriptSubsystem* Scripts = GetWorld()->GetSubsystem<UCEScriptSubsystem>();
	if (!Scripts || !HasAuthority()) { UE_LOG(LogCommonwealth, Warning, TEXT("naf: only where the scripts run (the host)")); return; }
	FCENafScenes& Naf = Scripts->GetNafScenes();
	const double Now = GetWorld()->GetTimeSeconds();
	auto KeyOf = [](ACECharacter* Body) { return !Body ? FFormKey() : Body->GetScriptReference(); };
	ACECharacter* Self = Cast<ACECharacter>(GetPawn());
	const FString Name = Command.ToLower() == TEXT("start") || Command.ToLower() == TEXT("idle") ? Who : Command.ToLower() == TEXT("audit") ? FString() : Arg;
	ACECharacter* Other = Name.IsEmpty() ? nullptr : FindCharacterNamed(*this, Name);
	if (!Name.IsEmpty() && !Other) { UE_LOG(LogCommonwealth, Warning, TEXT("naf: no %s"), *Name); return; }
	if (Command.Equals(TEXT("info"), ESearchCase::IgnoreCase))
	{
		const CENaf::FData* D = Naf.GetData();
		UE_LOG(LogCommonwealth, Log, TEXT("naf: %d files, %d positions, %d animations, %d races; %d scenes running"), D ? D->Files : 0,
			D ? D->Positions.Num() : 0, D ? D->Animations.Num() : 0, D ? D->Races.Num() : 0, Naf.GetScenes().Num());
		for (const uint32 Scene : Naf.GetScenes())
		{
			FCENafScenes::FInfo I;
			if (Naf.GetInfo(Scene, I)) UE_LOG(LogCommonwealth, Log, TEXT("naf: scene %u: %s, %d actors, %.0f s left"), Scene, *I.Position, I.Actors.Num(), I.EndsAt > 0.0 ? I.EndsAt - Now : -1.0);
		}
	}
	else if (Command.Equals(TEXT("start"), ESearchCase::IgnoreCase))
	{
		TArray<FFormKey> Actors;
		if (Self) Actors.Add(KeyOf(Self));
		if (Other && Other != Self) Actors.Add(KeyOf(Other));
		FCENafScenes::FSettings Settings;
		Settings.Query.Position = Arg;
		FRandomStream Random{ int32(FPlatformTime::Cycles()) };
		const FCENafScenes::FResult R = Naf.Start(Actors, Settings, Now, Random);
		UE_LOG(LogCommonwealth, Log, TEXT("naf start %s: %s"), *Arg, R.bOk ? *FString::Printf(TEXT("scene %u"), R.Scene) : *R.Error);
	}
	else if (Command.Equals(TEXT("stop"), ESearchCase::IgnoreCase))
	{
		Naf.StopAll(Now);
	}
	else if (Command.Equals(TEXT("idle"), ESearchCase::IgnoreCase) || Command.Equals(TEXT("idlestop"), ESearchCase::IgnoreCase))
	{
		ACECharacter* Body = Other ? Other : Self;
		FCENafScenes::FActor Info;
		if (!Body || !Naf.Host.Play || !Naf.Host.Describe || !Naf.Host.Describe(KeyOf(Body), Info)) return;
		if (Command.Equals(TEXT("idlestop"), ESearchCase::IgnoreCase)) { Naf.Host.Play(KeyOf(Body), nullptr); return; }
		FCENafPlay Play;
		Play.File = Arg.Replace(TEXT("\\"), TEXT("/")).ToLower();
		if (!Play.File.StartsWith(TEXT("meshes/"))) Play.File = TEXT("meshes/") + Play.File;
		Play.Position = Info.Position;
		Play.Heading = Info.Heading;
		Play.StartEvent = TEXT("dyn_ActivationLoop");
		Play.StopEvent = TEXT("IdleForceDefaultState");
		Play.StartTime = Now;
		Naf.Host.Play(KeyOf(Body), &Play);
	}
	else if (Command.Equals(TEXT("audit"), ESearchCase::IgnoreCase))
	{
		UCEWorldSubsystem* World = GetGameInstance() ? GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		if (Data && Naf.GetData()) CENaf::AuditClips(*Naf.GetData(), *Data, Arg.Equals(TEXT("all"), ESearchCase::IgnoreCase));
	}
	else UE_LOG(LogCommonwealth, Warning, TEXT("naf: info | start <position> [who] | stop | idle <clip> [who] | idlestop [who] | audit [all]"));
}

void ACEPlayerController::dismember(const FString& Who, const FString& Part, int32 Explode)
{
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	if (!Body || !Body->DismemberByName(Part, Explode != 0)) UE_LOG(LogCommonwealth, Warning, TEXT("dismember: no %s %s"), *Who, *Part);
}

void ACEPlayerController::holdbreath(int32 bOn)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	if (bOn) Body->SprintPressed(); else Body->SprintReleased();
	const FRotator Sway = Body->ScopeSway(0.f);
	UE_LOG(LogCommonwealth, Log, TEXT("holdbreath %d: holding %d, AP %.1f of %.0f, sway %.3f/%.3f deg, stability %.2f, sights wobble %.2f"), bOn, Body->bHoldingBreath ? 1 : 0,
		Body->GetActionPoints(), Body->GetActionPointsMax(), Sway.Pitch, Sway.Yaw, Body->WeaponStability, Body->SightsWobble());
}

void ACEPlayerController::wheel(int32 Steps)
{
	ACECharacter* Body = Cast<ACECharacter>(GetPawn());
	if (!Body) return;
	for (int32 I = 0; I < FMath::Abs(Steps); ++I) Body->WheelZoom(Steps > 0 ? 1.f : -1.f);
	UE_LOG(LogCommonwealth, Log, TEXT("wheel %d: scope magnification %.2f, %s person"), Steps, Body->ScopeMagnification, Body->IsThirdPerson() ? TEXT("third") : TEXT("first"));
}

void ACEPlayerController::aim(int32 bOn)
{
	if (ACECharacter* Body = Cast<ACECharacter>(GetPawn())) Body->ConsoleAim(bOn != 0);
}

void ACEPlayerController::TickClientScript()
{
	// -CEClientRun="t:cmd|t:cmd" and -CEQuitAfter on a joined client (the game mode runs -CERun, and only the host has
	// one): times from the process start, as clients load the game data while connected.
	static TArray<TPair<double, FString>> Steps = []
	{
		TArray<TPair<double, FString>> Out;
		FString Text;
		TArray<FString> Parts;
		if (FParse::Value(FCommandLine::Get(), TEXT("CEClientRun="), Text, false)) Text.ParseIntoArray(Parts, TEXT("|"));
		for (const FString& P : Parts)
		{
			FString At, Command;
			if (P.Split(TEXT(":"), &At, &Command)) Out.Emplace(FCString::Atod(*At), Command);
		}
		return Out;
	}();
	static const double QuitAfter = [] { double Seconds = 0; FParse::Value(FCommandLine::Get(), TEXT("CEQuitAfter="), Seconds); return Seconds; }();
	const double Now = FPlatformTime::Seconds() - GStartTime;
	while (Steps.Num() && Now >= Steps[0].Key)
	{
		const FString Command = Steps[0].Value;
		Steps.RemoveAt(0);
		UE_LOG(LogCommonwealth, Log, TEXT("Client script: %s"), *Command);
		ConsoleCommand(Command);
	}
	if (QuitAfter > 0 && Now > QuitAfter) FPlatformMisc::RequestExit(false, TEXT("CEQuitAfter"));
}

void ACEPlayerController::openinventory(const FString& Who)
{
	ACECharacter* Body = FindCharacterNamed(*this, Who);
	if (!Body) { UE_LOG(LogCommonwealth, Warning, TEXT("openinventory: no %s"), *Who); return; }
	OpenContainer(Body, true);
}

void ACEPlayerController::pipuse(const FString& Item)
{
	if (FrontEnd) FrontEnd->PipUseItem(CEData::ParseFormKey(Item));
}

void ACEPlayerController::placeinline(const FString& Reference, float Distance)
{
	FVector Eyes;
	FRotator View;
	GetPlayerViewPoint(Eyes, View);
	if (ACECharacter* It = FindCharacterNamed(*this, Reference))
	{
		const FFormKey Key = It->GetScriptReference();
		const FVector Flat = FVector(View.Vector().X, View.Vector().Y, 0.0).GetSafeNormal();
		const FVector At = FVector(Eyes.X, Eyes.Y, GetPawn() ? GetPawn()->GetActorLocation().Z : Eyes.Z) + Flat * Distance;
		It->SetActorLocation(At, false, nullptr, ETeleportType::TeleportPhysics);
		It->SetActorRotation(FRotator(0.0, View.Yaw + 180.0, 0.0));
		UE_LOG(LogCommonwealth, Log, TEXT("placeinline: %s at %s"), *Key.ToString(), *At.ToCompactString());
		return;
	}
}

void ACEPlayerController::pickpocket(const FString& Who)
{
	ACECharacter* Target = FindCharacterNamed(*this, Who);
	if (!Target || !StartPickpocket(Target))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("pickpocket: can't pickpocket %s (sneaking? hostile? companion?)"), *Who);
		return;
	}
	for (const FCEInventoryItem& Entry : OpenedItems())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("pickpocket:   %d x %s: %d%%"), Entry.Count, *Entry.Item.ToKey().ToString(), PickpocketChance(Entry.Item.ToKey(), Entry.Count));
	}
}

void ACEPlayerController::containertake(const FString& Item, int32 Count, int32 Put)
{
	const FFormKey Key = CEData::ParseFormKey(Item);
	if (Key.IsNull()) return;
	ServerTransferItem(FCEFormRef(Key), Count, Put == 0);
}

void ACEPlayerController::ClientEnterArea_Implementation(FName PlacePlugin, uint32 PlaceId, bool bOutside, int32 Slot)
{
	UE_LOG(LogCommonwealth, Log, TEXT("Area: %s %s:%06X (slot %d)"), bOutside ? TEXT("outside in") : TEXT("in"), *PlacePlugin.ToString(), PlaceId, Slot);
	PendingArea = { FFormKey(PlacePlugin, PlaceId), bOutside, Slot };
	bAreaPending = true;
	DeliverArea();
}

void ACEPlayerController::DeliverArea()
{
	// (On joining the game state may not have arrived yet: handed over once it has.)
	ACEGameState* State = bAreaPending ? GetWorld()->GetGameState<ACEGameState>() : nullptr;
	if (!State) return;
	bAreaPending = false;
	State->LoadClientArea(PendingArea.Place, PendingArea.bOutside, PendingArea.Slot);
}

void ACEPlayerController::cocfriend(const FString& Cell)
{
	ACEGameMode* Mode = GetWorld()->GetAuthGameMode<ACEGameMode>();
	ClientMessage(Mode ? Mode->SendFriendToCell(Cell) : FString(TEXT("Only the host sends friends")));
}

void ACEPlayerController::cochost(const FString& Cell)
{
	ACEGameMode* Mode = GetWorld()->GetAuthGameMode<ACEGameMode>();
	ClientMessage(Mode ? Mode->SendHostToCell(Cell) : FString(TEXT("Only the host")));
}

void ACEPlayerController::areas()
{
	FString Text;
	if (const ACEGameMode* Mode = GetWorld()->GetAuthGameMode<ACEGameMode>())
	{
		Text = FString::Printf(TEXT("Host's place in slot %d; %d other place(s):"), Mode->GetHostSlot(), Mode->GetOtherAreas().Num());
		for (const ACEGameMode::FHostArea& A : Mode->GetOtherAreas()) Text += FString::Printf(TEXT(" %s%s (slot %d)"), *A.Place.ToString(), A.bExterior ? TEXT(" outside") : TEXT(""), A.Slot);
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			if (It->Get() && It->Get()->GetPawn()) Text += FString::Printf(TEXT("; %s in slot %d"), *Mode->PlayerNameOf(It->Get()), CEWorld::AreaSlotAt(It->Get()->GetPawn()->GetActorLocation()));
		}
	}
	else if (const ACEGameState* State = GetWorld()->GetGameState<ACEGameState>())
	{
		const ACECellActor* Cell = State->GetClientCell();
		Text = Cell ? FString::Printf(TEXT("Built here: cell %s (slot %d)"), *Cell->GetCell().ToString(), Cell->GetAreaSlot()) : FString(TEXT("Built here: outside (or nothing)"));
	}
	ClientMessage(Text);
	UE_LOG(LogCommonwealth, Display, TEXT("%s"), *Text);
}
