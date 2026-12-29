// SPDX-License-Identifier: MIT
#include "CEWorkshopMode.h"
#include "CEWorkshopIcons.h"
#include "CECharacter.h"
#include "CEFrontEnd.h"
#include "CEInterface.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEUI/SwfInstance.h"
#include "CEUI/SwfLibrary.h"
#include "CEUI/SwfView.h"
#include "CEData/PerkRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorkshop.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "Engine/OverlapResult.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedSkinnedMeshComponent.h"
#include "Components/PostProcessComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Engine/Console.h"
#include "Engine/GameViewportClient.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Components/CapsuleComponent.h"
#include "EngineUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "Materials/MaterialInstanceDynamic.h"

using namespace CEUI;

static TAutoConsoleVariable<float> CVarWireReach(TEXT("ce.Workshop.WireReach"), 3000.f, TEXT("The longest wire (cm) workshop mode lets you run."));
static TAutoConsoleVariable<float> CVarSnapReach(TEXT("ce.Workshop.SnapReach"), 150.f, TEXT("How close (cm) a held piece's snap point must come to a built piece's to join it."));
static TAutoConsoleVariable<bool> CVarConfirmScrap(TEXT("ce.Workshop.ConfirmScrap"), true, TEXT("Scrapping the world's things and repairing broken ones ask first (the game's Scrap %s? box)."));
static TAutoConsoleVariable<int32> CVarWorkshopLog(TEXT("ce.Workshop.Log"), 0, TEXT("1: log workshop mode's keys, picks and placements; 2: where what's held is, each second; 3: what it sits inside, each frame."));
static TAutoConsoleVariable<bool> CVarWorkshopOutline(TEXT("ce.Workshop.Outline"), true, TEXT("What's looked at in workshop mode is outlined round its edges (as drawn); false: the older see-through shell of its model."));
static TAutoConsoleVariable<float> CVarWorkshopOutlineWidth(TEXT("ce.Workshop.OutlineWidth"), 2.f, TEXT("The workshop outline's width in pixels at 720 lines (scaled with the view; up to 4 px)."));

namespace
{
	const FLinearColor Valid(0.25f, 1.f, 0.4f, 1.f), Invalid(1.f, 0.2f, 0.15f, 1.f), Built(0.35f, 0.75f, 1.f, 0.8f), Scrappable(1.f, 0.85f, 0.25f, 0.8f);
	constexpr float TurnSpeed = 90.f;
	constexpr double Reach = 1500.0;

	UCEWorkshopSubsystem* WorkshopOf(const ACEPlayerController* PC) { return PC && PC->GetWorld() ? PC->GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr; }
	/** Where a built thing is in Unreal space (its settlement's place may be in an area slot other than the first). */
	FTransform ItemAtOf(const ACEPlayerController* PC, const FCEWorkshopItem& I)
	{
		UCEWorkshopSubsystem* Ws = WorkshopOf(PC);
		return Ws ? Ws->ItemTransform(I) : CEWorld::ToUnrealTransform(I.Placement);
	}

	FSwfNode* FirstText(FSwfNode* Node)
	{
		if (!Node) return nullptr;
		if (Node->IsText()) return Node;
		for (const TSharedPtr<FSwfNode>& C : Node->GetChildren()) if (FSwfNode* T = FirstText(C.Get())) return T;
		return nullptr;
	}
}

FCEWorkshopMode::FCEWorkshopMode(ACEPlayerController* InOwner) : Owner(InOwner)
{
	if (FSlateApplication::IsInitialized())
	{
		Keys = MakeShared<FCEWorkshopKeys>(InOwner);
		FSlateApplication::Get().RegisterInputPreProcessor(Keys, 0);
	}
}

FCEWorkshopMode::~FCEWorkshopMode()
{
	if (Keys && FSlateApplication::IsInitialized()) FSlateApplication::Get().UnregisterInputPreProcessor(Keys);
	HideActor(Ghost);
	HideActor(Mark);
	HideActor(WireMark);
	if (View && Viewport.IsValid() && bShown) Viewport->RemoveViewportWidgetContent(View.ToSharedRef());
	if (RowView && Viewport.IsValid()) Viewport->RemoveViewportWidgetContent(RowView.ToSharedRef());
}

const CEWorkshop::FCatalog* FCEWorkshopMode::Catalog() const
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(Owner.Get());
	return Ws ? Ws->GetCatalog() : nullptr;
}

const CEWorkshop::FWorkshop* FCEWorkshopMode::Workshop() const
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(Owner.Get());
	return Ws ? Ws->GetWorkshop(Workbench) : nullptr;
}

const CEWorkshop::FMenuNode* FCEWorkshopMode::Current() const
{
	const CEWorkshop::FCatalog* C = Catalog();
	return C ? C->NodeAt(Path) : nullptr;
}

TArray<FCEWorkshopMode::FEntry> FCEWorkshopMode::GetRow() const
{
	TArray<FEntry> Row;
	const CEWorkshop::FMenuNode* Node = Current();
	const CEWorkshop::FCatalog* C = Catalog();
	const CEWorkshop::FWorkshop* W = Workshop();
	if (!Node || !C) return Row;
	// A category shows if something in it can be built at this workbench.
	TFunction<bool(const CEWorkshop::FMenuNode&)> Buildable = [&](const CEWorkshop::FMenuNode& N) -> bool
	{
		for (int32 R : N.Recipes) if (C->IsForWorkshop(C->Recipes[R], W)) return true;
		for (const CEWorkshop::FMenuNode& Child : N.Children) if (Buildable(Child)) return true;
		return false;
	};
	for (const CEWorkshop::FMenuNode& Child : Node->Children)
	{
		if (!Child.IsEmpty() && Buildable(Child)) Row.Add({ &Child, INDEX_NONE, Child.Name });
	}
	for (int32 R : Node->Recipes)
	{
		if (C->IsForWorkshop(C->Recipes[R], W)) Row.Add({ nullptr, R, C->Recipes[R].Name });
	}
	return Row;
}

FFormKey FCEWorkshopMode::PictureOf(const FEntry& Entry) const
{
	const CEWorkshop::FCatalog* C = Catalog();
	if (!C) return FFormKey();
	if (Entry.Recipe != INDEX_NONE) return C->Recipes[Entry.Recipe].Created;
	// A category: the first thing in it that can be built here (as the game's category pictures show one of their own).
	const CEWorkshop::FWorkshop* W = Workshop();
	TArray<const CEWorkshop::FMenuNode*> Open = { Entry.Menu };
	while (Open.Num())
	{
		const CEWorkshop::FMenuNode* N = Open[0];
		Open.RemoveAt(0);
		if (!N) continue;
		for (int32 R : N->Recipes)
		{
			if (C->IsForWorkshop(C->Recipes[R], W) && (!Icons || !Icons->IsEmpty(C->Recipes[R].Created))) return C->Recipes[R].Created;
		}
		for (const CEWorkshop::FMenuNode& Child : N->Children) Open.Add(&Child);
	}
	return FFormKey();
}

/** Place Everywhere's place.ini (its defaults where a line is left commented out, as the file ships). */
struct FCEPlaceSettings
{
	int32 Togglable = 0;
	bool bTimeoutFrozen = false, bSnapDisabled = false, bGroundDisabled = false, bGlobalMove = false;
	TArray<float> RotateSteps = { 0.1f, 0.5f, 1.f, 5.f, 15.f, 45.f, 90.f }, MoveSteps = { 0.1f, 0.5f, 1.f, 5.f, 10.f, 50.f, 100.f }, ScaleSteps = { 1.f, 5.f, 10.f, 25.f, 50.f };
	int32 RotateIdx = 3, MoveIdx = 3, ScaleIdx = 3;
	/** Its key names (lower case) to Windows virtual-key codes. */
	TMap<FString, int32> Keys;
	TMap<FString, FString> Messages;

	bool Is(const TCHAR* Name, const FKey& Key) const
	{
		const int32* Vk = Keys.Find(FString(Name).ToLower());
		if (!Vk) return false;
		// The plain modifier codes stand for either side.
		if (*Vk == 0x10) return Key == EKeys::LeftShift || Key == EKeys::RightShift;
		if (*Vk == 0x11) return Key == EKeys::LeftControl || Key == EKeys::RightControl;
		if (*Vk == 0x12) return Key == EKeys::LeftAlt || Key == EKeys::RightAlt;
		return KeyOf(*Vk) == Key;
	}
	/** A Windows virtual-key code as a key (the punctuation, digits and letters by hand: the engine maps those from characters). */
	static FKey KeyOf(int32 Vk)
	{
		static const TMap<int32, FKey> Oem = {
			{ 0xBA, EKeys::Semicolon }, { 0xBB, EKeys::Equals }, { 0xBC, EKeys::Comma }, { 0xBD, EKeys::Hyphen }, { 0xBE, EKeys::Period }, { 0xBF, EKeys::Slash },
			{ 0xC0, EKeys::Tilde }, { 0xDB, EKeys::LeftBracket }, { 0xDC, EKeys::Backslash }, { 0xDD, EKeys::RightBracket }, { 0xDE, EKeys::Apostrophe },
			{ 0x30, EKeys::Zero }, { 0x31, EKeys::One }, { 0x32, EKeys::Two }, { 0x33, EKeys::Three }, { 0x34, EKeys::Four }, { 0x35, EKeys::Five },
			{ 0x36, EKeys::Six }, { 0x37, EKeys::Seven }, { 0x38, EKeys::Eight }, { 0x39, EKeys::Nine } };
		if (const FKey* K = Oem.Find(Vk)) return *K;
		if (Vk >= 0x41 && Vk <= 0x5A) return FKey(FName(FString::Chr(TCHAR(Vk))));
		return FInputKeyManager::Get().GetKeyFromCodes(Vk, 0);
	}
	FString Message(const TCHAR* Name) const { const FString* M = Messages.Find(FString(Name).ToLower()); return M ? *M : FString(); }

	static TSharedPtr<const FCEPlaceSettings> Load(const FCEGameData& Data)
	{
		if (!Data.HasF4sePlugin(TEXT("place.dll"))) return nullptr;
		TSharedRef<FCEPlaceSettings> S = MakeShared<FCEPlaceSettings>();
		static const TCHAR* const DefaultKeys[][2] = {
			{ TEXT("main"), TEXT("0x77") }, { TEXT("snap"), TEXT("0x70") }, { TEXT("ground"), TEXT("0x71") }, { TEXT("workshopSnap"), TEXT("0x72") },
			{ TEXT("timeoutFreeze"), TEXT("0x74") }, { TEXT("rotateStepMinus"), TEXT("0x6D") }, { TEXT("rotateStepPlus"), TEXT("0x6B") },
			{ TEXT("resetAngles"), TEXT("0x60") }, { TEXT("changeRotateAxis"), TEXT("0x11") }, { TEXT("moveDown"), TEXT("0x62") }, { TEXT("moveUp"), TEXT("0x68") },
			{ TEXT("moveLeft"), TEXT("0x64") }, { TEXT("moveRight"), TEXT("0x66") }, { TEXT("moveBack"), TEXT("0x67") }, { TEXT("moveForth"), TEXT("0x69") },
			{ TEXT("moveStepMinus"), TEXT("0x6F") }, { TEXT("moveStepPlus"), TEXT("0x6A") }, { TEXT("scaleStepMinus"), TEXT("0x22") }, { TEXT("scaleStepPlus"), TEXT("0x21") },
			{ TEXT("scaleDown"), TEXT("0x61") }, { TEXT("scaleUp"), TEXT("0x63") }, { TEXT("scaleReset"), TEXT("0x6E") }, { TEXT("undo"), TEXT("0x08") },
			{ TEXT("copyState"), TEXT("0xBB") }, { TEXT("copyPosX"), TEXT("0x31") }, { TEXT("copyPosY"), TEXT("0x32") }, { TEXT("copyPosZ"), TEXT("0x33") },
			{ TEXT("copyAngleX"), TEXT("0x34") }, { TEXT("copyAngleY"), TEXT("0x35") }, { TEXT("copyAngleZ"), TEXT("0x36") }, { TEXT("copyScale"), TEXT("0x37") },
			{ TEXT("copyAll"), TEXT("0x30") }, { TEXT("rotateLeft"), TEXT("0xBC") }, { TEXT("rotateRight"), TEXT("0xBE") }, { TEXT("globalMoveToggle"), TEXT("0xA4") } };
		static const TCHAR* const DefaultMessages[][2] = {
			{ TEXT("snapOn"), TEXT("Object snap on") }, { TEXT("snapOff"), TEXT("Object snap off") }, { TEXT("groundOn"), TEXT("Surface snap on") },
			{ TEXT("groundOff"), TEXT("Surface snap off") }, { TEXT("workshopOn"), TEXT("Workshop grid snap on") }, { TEXT("workshopOff"), TEXT("Workshop grid snap off") },
			{ TEXT("freezeOn"), TEXT("Workshop timeout off") }, { TEXT("freezeOff"), TEXT("Workshop timeout on") }, { TEXT("placeOn"), TEXT("Place everywhere mode on") },
			{ TEXT("placeOff"), TEXT("Place everywhere mode off") }, { TEXT("rotateStepChange"), TEXT("Angle step changed to %0.1f") },
			{ TEXT("moveStepChange"), TEXT("Angle step changed to %0.1f") }, { TEXT("scaleStepChange"), TEXT("Scale step changed to %d%%") },
			{ TEXT("axisChange"), TEXT("Axis changed to %c") }, { TEXT("scaleChange"), TEXT("Scale set to %d%%") },
			{ TEXT("globalMoveOff"), TEXT("Object movement set relative to player") }, { TEXT("globalMoveOn"), TEXT("Object movement set relative to global axis") },
			{ TEXT("paramsSaved"), TEXT("Object parameters stored") } };
		const TMap<FString, FString> Ini = Data.ReadF4sePluginIni(TEXT("place.ini"));
		auto Value = [&Ini](const TCHAR* Group, const TCHAR* Key) -> FString
		{
			const FString* V = Ini.Find(FString::Printf(TEXT("%s.%s"), Group, *FString(Key).ToLower()));
			return V ? V->TrimStartAndEnd() : FString();
		};
		auto Flag = [&Value](const TCHAR* Key)
		{
			const FString V = Value(TEXT("main"), Key).ToLower();
			return V == TEXT("on") || V == TEXT("1") || V == TEXT("true");
		};
		if (const FString T = Value(TEXT("main"), TEXT("togglable")); !T.IsEmpty()) S->Togglable = FCString::Atoi(*T);
		S->bTimeoutFrozen = Flag(TEXT("timeoutFrozen"));
		S->bSnapDisabled = Flag(TEXT("snapDisabled"));
		S->bGroundDisabled = Flag(TEXT("groundDisabled"));
		S->bGlobalMove = Flag(TEXT("globalMove"));
		auto Steps = [&Value](const TCHAR* Key, TArray<float>& Out)
		{
			// Read up to the first thing that isn't a number.
			const FString V = Value(TEXT("steps"), Key);
			if (V.IsEmpty()) return;
			TArray<FString> Parts;
			V.ParseIntoArrayWS(Parts);
			TArray<float> Read;
			for (const FString& P : Parts)
			{
				if (!P.IsNumeric()) break;
				Read.Add(FCString::Atof(*P));
			}
			if (Read.Num()) Out = MoveTemp(Read);
		};
		Steps(TEXT("rotateSteps"), S->RotateSteps);
		Steps(TEXT("moveSteps"), S->MoveSteps);
		Steps(TEXT("scaleSteps"), S->ScaleSteps);
		auto Index = [&Value](const TCHAR* Key, const TArray<float>& Of, int32& Out)
		{
			const FString V = Value(TEXT("steps"), Key);
			if (!V.IsEmpty()) Out = FCString::Atoi(*V);
			if (!Of.IsValidIndex(Out)) Out = Of.IsValidIndex(3) ? 3 : 0;
		};
		Index(TEXT("rotateStepIdx"), S->RotateSteps, S->RotateIdx);
		Index(TEXT("moveStepIdx"), S->MoveSteps, S->MoveIdx);
		Index(TEXT("scaleStepIdx"), S->ScaleSteps, S->ScaleIdx);
		for (const auto& K : DefaultKeys)
		{
			const FString V = Value(TEXT("keys"), K[0]);
			S->Keys.Add(FString(K[0]).ToLower(), FCString::Strtoi(V.IsEmpty() ? K[1] : *V, nullptr, 0));
		}
		for (const auto& M : DefaultMessages)
		{
			const FString V = Value(TEXT("messages"), M[0]);
			S->Messages.Add(FString(M[0]).ToLower(), V.IsEmpty() ? FString(M[1]) : V);
		}
		return S;
	}
};

void FCEWorkshopMode::Enter(const FFormKey& InWorkbench)
{
	if (bActive && Workbench == InWorkbench) return;
	Workbench = InWorkbench;
	bActive = true;
	Path.Reset();
	Selected = 0;
	Held = EHeld::None;
	LoadPlace();
	UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: %s%s"), *Workbench.ToString(), PlaceEverywhere ? (bPlaceOn ? TEXT(" (Place Everywhere on)") : TEXT(" (Place Everywhere off)")) : TEXT(""));
	Refresh();
}

void FCEWorkshopMode::LoadPlace()
{
	const UCEScriptSubsystem* Scripts = Owner.IsValid() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const TSharedPtr<const FCEGameData> Data = Scripts ? Scripts->GameData() : nullptr;
	const bool bFirst = !PlaceEverywhere.IsValid();
	PlaceEverywhere = Data ? FCEPlaceSettings::Load(*Data) : nullptr;
	if (!PlaceEverywhere)
	{
		// The game's own rules.
		bPlaceOn = false;
		bSnap = bGround = bGrid = true;
		bTimeoutFrozen = bGlobalMove = false;
		return;
	}
	if (!bFirst) return; // (toggles kept from one visit to the next, as the DLL keeps them for the session)
	bPlaceOn = PlaceEverywhere->Togglable != 2;
	bSnap = !PlaceEverywhere->bSnapDisabled;
	bGround = !PlaceEverywhere->bGroundDisabled;
	bGrid = true;
	bTimeoutFrozen = PlaceEverywhere->bTimeoutFrozen;
	bGlobalMove = PlaceEverywhere->bGlobalMove;
	RotateStep = PlaceEverywhere->RotateIdx;
	MoveStep = PlaceEverywhere->MoveIdx;
	ScaleStep = PlaceEverywhere->ScaleIdx;
}

void FCEWorkshopMode::Note(const TCHAR* Message, const FString& Arg) const
{
	if (!PlaceEverywhere || !Owner.IsValid()) return;
	FString Text = PlaceEverywhere->Message(Message);
	if (Text.IsEmpty()) return;
	// Its printf-style messages: the one number (or axis letter) they carry.
	Text = Text.Replace(TEXT("%0.1f"), *Arg).Replace(TEXT("%d"), *Arg).Replace(TEXT("%c"), *Arg).Replace(TEXT("%%"), TEXT("%"));
	Owner->ClientNotification(Text);
	if (CVarWorkshopLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: Place Everywhere: %s"), *Text);
}

bool FCEWorkshopMode::HeldOverlaps(const FTransform& At) const
{
	ACEPlayerController* PC = Owner.Get();
	UWorld* World = PC ? PC->GetWorld() : nullptr;
	UCEWorkshopSubsystem* Ws = WorkshopOf(PC);
	if (!World || !Ws) return false;
	const FBox Local = Ws->LocalBoundsOf(HeldBase);
	if (!Local.IsValid) return false;
	// Its box drawn in a little all round (and more from below): touching a neighbour, standing on a floor, or an edge
	// joined at a snap point isn't sitting inside it.
	FVector Extent = Local.GetExtent(), Centre = Local.GetCenter();
	const FVector Inset(FMath::Max(Extent.X * 0.2, 8.0), FMath::Max(Extent.Y * 0.2, 8.0), FMath::Max(Extent.Z * 0.2, 8.0));
	Extent -= Inset;
	Extent.Z -= 10.0;
	Centre.Z += 10.0;
	if (Extent.X < 2.0 || Extent.Y < 2.0 || Extent.Z < 2.0) return false;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEWorkshopOverlap), false, PC->GetPawn());
	if (Ghost.IsValid()) Params.AddIgnoredActor(Ghost.Get());
	if (Mark.IsValid()) Params.AddIgnoredActor(Mark.Get());
	TArray<FOverlapResult> Overlaps;
	World->OverlapMultiByChannel(Overlaps, At.TransformPosition(Centre), At.GetRotation(), ECC_Visibility, FCollisionShape::MakeBox(Extent), Params);
	for (const FOverlapResult& O : Overlaps)
	{
		UPrimitiveComponent* C = O.GetComponent();
		if (!C || !O.bBlockingHit) continue;
		// The ground (the game sinks things into it freely), and what's held itself (moving a thing built).
		if (const ACECellActor* Cell = Cast<ACECellActor>(C->GetOwner()); Cell && Cell->GetLandscape() == C) continue;
		FHitResult H;
		H.Component = C;
		H.Item = O.ItemIndex;
		if (!HeldReference.IsNull() && Ws->ItemAt(H) == HeldReference) continue;
		if (CVarWorkshopLog.GetValueOnGameThread() >= 3)
		{
			UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: held sits inside %s (%s)"), *C->GetName(), C->GetOwner() ? *C->GetOwner()->GetName() : TEXT("-"));
		}
		return true;
	}
	return false;
}

void FCEWorkshopMode::Adjust(const FFormKey& Reference, const FPlacement& To)
{
	ACEPlayerController* PC = Owner.Get();
	UCEWorkshopSubsystem* Ws = WorkshopOf(PC);
	const FCEWorkshopItem* Item = Ws ? Ws->GetItems().Find(Reference) : nullptr;
	if (!PC || !Item) return;
	Undo.Add({ Reference, Item->Placement });
	if (Undo.Num() > 10) Undo.RemoveAt(0);
	PC->ServerWorkshopAdjust(FCEFormRef(Reference), FCEFormRef(Workbench), FVector(To.Position), FVector(To.Rotation), To.Scale, bTimeoutFrozen);
	if (CVarWorkshopLog.GetValueOnGameThread())
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: adjust %s to %s rot %s scale %.2f"), *Reference.ToString(), *FVector(To.Position).ToCompactString(),
			*FVector(To.Rotation).ToCompactString(), To.Scale);
	}
}

bool FCEWorkshopMode::OnPlaceKey(const FKey& Key)
{
	// Place Everywhere's keys (place.ini [keys]); false: not one of them (or no Place Everywhere).
	if (!PlaceEverywhere) return false;
	const FCEPlaceSettings& S = *PlaceEverywhere;
	auto Toggle = [this](bool& Flag, const TCHAR* On, const TCHAR* Off)
	{
		Flag = !Flag;
		Note(Flag ? On : Off);
		return true;
	};
	if (S.Togglable != 0 && S.Is(TEXT("main"), Key)) return Toggle(bPlaceOn, TEXT("placeOn"), TEXT("placeOff"));
	if (S.Is(TEXT("snap"), Key)) return Toggle(bSnap, TEXT("snapOn"), TEXT("snapOff"));
	if (S.Is(TEXT("ground"), Key)) return Toggle(bGround, TEXT("groundOn"), TEXT("groundOff"));
	if (S.Is(TEXT("workshopSnap"), Key)) return Toggle(bGrid, TEXT("workshopOn"), TEXT("workshopOff"));
	if (S.Is(TEXT("timeoutFreeze"), Key)) return Toggle(bTimeoutFrozen, TEXT("freezeOn"), TEXT("freezeOff"));
	if (S.Is(TEXT("globalMoveToggle"), Key)) return Toggle(bGlobalMove, TEXT("globalMoveOn"), TEXT("globalMoveOff"));
	auto StepChange = [this](int32& Idx, const TArray<float>& Of, int32 By, const TCHAR* Message, bool bWhole)
	{
		Idx = FMath::Clamp(Idx + By, 0, Of.Num() - 1);
		Note(Message, bWhole ? FString::FromInt(FMath::RoundToInt(Of[Idx])) : FString::Printf(TEXT("%.1f"), Of[Idx]));
		return true;
	};
	if (S.Is(TEXT("rotateStepMinus"), Key)) return StepChange(RotateStep, S.RotateSteps, -1, TEXT("rotateStepChange"), false);
	if (S.Is(TEXT("rotateStepPlus"), Key)) return StepChange(RotateStep, S.RotateSteps, 1, TEXT("rotateStepChange"), false);
	if (S.Is(TEXT("moveStepMinus"), Key)) return StepChange(MoveStep, S.MoveSteps, -1, TEXT("moveStepChange"), false);
	if (S.Is(TEXT("moveStepPlus"), Key)) return StepChange(MoveStep, S.MoveSteps, 1, TEXT("moveStepChange"), false);
	if (S.Is(TEXT("scaleStepMinus"), Key)) return StepChange(ScaleStep, S.ScaleSteps, -1, TEXT("scaleStepChange"), true);
	if (S.Is(TEXT("scaleStepPlus"), Key)) return StepChange(ScaleStep, S.ScaleSteps, 1, TEXT("scaleStepChange"), true);
	if (S.Is(TEXT("changeRotateAxis"), Key))
	{
		Axis = (Axis + 1) % 3;
		Note(TEXT("axisChange"), Axis == 0 ? TEXT("X") : Axis == 1 ? TEXT("Y") : TEXT("Z"));
		return true;
	}
	if (S.Is(TEXT("undo"), Key))
	{
		if (Undo.IsEmpty()) return true;
		const FAdjusted Last = Undo.Pop();
		if (ACEPlayerController* PC = Owner.Get())
		{
			PC->ServerWorkshopAdjust(FCEFormRef(Last.Reference), FCEFormRef(Workbench), FVector(Last.Before.Position), FVector(Last.Before.Rotation), Last.Before.Scale, true);
		}
		return true;
	}
	// The rest work on what's outlined (looked at, not picked up).
	static const TCHAR* const OnOutlined[] = { TEXT("copyState"), TEXT("resetAngles"), TEXT("moveDown"), TEXT("moveUp"), TEXT("moveLeft"), TEXT("moveRight"),
		TEXT("moveBack"), TEXT("moveForth"), TEXT("scaleDown"), TEXT("scaleUp"), TEXT("scaleReset"), TEXT("rotateLeft"), TEXT("rotateRight"), TEXT("copyPosX"),
		TEXT("copyPosY"), TEXT("copyPosZ"), TEXT("copyAngleX"), TEXT("copyAngleY"), TEXT("copyAngleZ"), TEXT("copyScale"), TEXT("copyAll") };
	bool bAny = false;
	for (const TCHAR* Name : OnOutlined) bAny |= S.Is(Name, Key);
	if (!bAny) return false;
	UCEWorkshopSubsystem* Ws = WorkshopOf(Owner.Get());
	const FCEWorkshopItem* Item = Held == EHeld::None && bLookedBuilt && Ws ? Ws->GetItems().Find(Looked) : nullptr;
	if (!Item || Item->IsWire()) return true;
	FPlacement P = Item->Placement;
	if (S.Is(TEXT("copyState"), Key))
	{
		Remembered = P;
		Note(TEXT("paramsSaved"));
		return true;
	}
	const float Move = S.MoveSteps[MoveStep], TurnBy = FMath::DegreesToRadians(S.RotateSteps[RotateStep]), Scale = S.ScaleSteps[ScaleStep] / 100.f;
	// Moves: up and down always; the rest along the player's facing (or the world's axes).
	FVector Along = FVector::ZeroVector;
	if (S.Is(TEXT("moveUp"), Key)) Along.Z = 1.0;
	else if (S.Is(TEXT("moveDown"), Key)) Along.Z = -1.0;
	else if (S.Is(TEXT("moveRight"), Key)) Along.X = 1.0;
	else if (S.Is(TEXT("moveLeft"), Key)) Along.X = -1.0;
	else if (S.Is(TEXT("moveForth"), Key)) Along.Y = 1.0;
	else if (S.Is(TEXT("moveBack"), Key)) Along.Y = -1.0;
	if (!Along.IsZero())
	{
		FVector3f Delta(0.f, 0.f, float(Along.Z));
		if (Along.Z == 0.0)
		{
			if (bGlobalMove) Delta = FVector3f(float(Along.X), float(Along.Y), 0.f);
			else if (ACEPlayerController* PC = Owner.Get())
			{
				// The player's forward and right, turned into game space (which mirrors Unreal's Y).
				const FVector Dir = FRotator(0.0, PC->GetControlRotation().Yaw, 0.0).RotateVector(FVector(Along.Y, Along.X, 0.0));
				Delta = FVector3f(float(Dir.X), float(-Dir.Y), 0.f);
			}
		}
		P.Position += Delta * Move;
	}
	else if (S.Is(TEXT("rotateLeft"), Key) || S.Is(TEXT("rotateRight"), Key))
	{
		const float By = S.Is(TEXT("rotateRight"), Key) ? TurnBy : -TurnBy;
		(Axis == 0 ? P.Rotation.X : Axis == 1 ? P.Rotation.Y : P.Rotation.Z) += By;
	}
	else if (S.Is(TEXT("resetAngles"), Key)) P.Rotation.X = P.Rotation.Y = 0.f;
	else if (S.Is(TEXT("scaleUp"), Key) || S.Is(TEXT("scaleDown"), Key) || S.Is(TEXT("scaleReset"), Key))
	{
		P.Scale = S.Is(TEXT("scaleReset"), Key) ? 1.f : FMath::Max(0.01f, P.Scale + (S.Is(TEXT("scaleUp"), Key) ? Scale : -Scale));
		Note(TEXT("scaleChange"), FString::FromInt(FMath::RoundToInt(P.Scale * 100.f)));
	}
	else if (Remembered.IsSet())
	{
		const FPlacement& R = *Remembered;
		const bool bAll = S.Is(TEXT("copyAll"), Key);
		if (bAll || S.Is(TEXT("copyPosX"), Key)) P.Position.X = R.Position.X;
		if (bAll || S.Is(TEXT("copyPosY"), Key)) P.Position.Y = R.Position.Y;
		if (bAll || S.Is(TEXT("copyPosZ"), Key)) P.Position.Z = R.Position.Z;
		if (bAll || S.Is(TEXT("copyAngleX"), Key)) P.Rotation.X = R.Rotation.X;
		if (bAll || S.Is(TEXT("copyAngleY"), Key)) P.Rotation.Y = R.Rotation.Y;
		if (bAll || S.Is(TEXT("copyAngleZ"), Key)) P.Rotation.Z = R.Rotation.Z;
		if (bAll || S.Is(TEXT("copyScale"), Key)) P.Scale = R.Scale;
	}
	else return true;
	Adjust(Item->Reference, P);
	return true;
}

void FCEWorkshopMode::Exit()
{
	if (!bActive) return;
	bActive = false;
	Drop();
	StopWire();
	HideActor(Mark);
	HideActor(WireMark);
	Looked = FFormKey();
	if (Root) Root->SetVisible(false);
	if (RowView) RowView->Pictures.Reset();
	UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: left"));
}

void FCEWorkshopMode::SetStock(const FFormKey& ForWorkbench, const TArray<FCEInventoryItem>& Items, float InPeople, float InHappiness)
{
	if (ForWorkbench != Workbench) return;
	People = InPeople;
	Happiness = InHappiness;
	RatingsAt = -1.0;
	Stock.Reset();
	for (const FCEInventoryItem& I : Items) Stock.Add(I.Item.ToKey(), I.Count);
	Refresh();
}

void FCEWorkshopMode::SetRepairable(const FFormKey& ForWorkbench, TSet<FFormKey>&& Broken)
{
	if (ForWorkbench != Workbench) return;
	Repairable = MoveTemp(Broken);
	// Repaired (or gone): not looked at as broken any more.
	if (bLookedRepair && !Repairable.Contains(Looked)) Looked = FFormKey();
	Refresh();
}

// ---------------------------------------------------------------- holding

void FCEWorkshopMode::Hold(EHeld What, const FFormKey& Base, int32 Recipe, const FFormKey& Reference)
{
	Held = What;
	HeldBase = Base;
	HeldRecipe = Recipe;
	HeldReference = Reference;
	Turn = 0.f;
	if (What == EHeld::Existing)
	{
		// Picked up as it stands: same turn, same distance.
		if (UCEWorkshopSubsystem* Ws = WorkshopOf(Owner.Get()); Ws && Owner.IsValid())
		{
			if (const FCEWorkshopItem* Item = Ws->GetItems().Find(Reference))
			{
				FVector Eyes;
				FRotator ViewRot;
				Owner->GetPlayerViewPoint(Eyes, ViewRot);
				const double ItemYaw = CEWorkshop::YawFromHeading(Item->Placement.Rotation.Z);
				Turn = float(FRotator::NormalizeAxis(ItemYaw - (ViewRot.Yaw + 180.0)));
				Distance = FMath::Clamp(FVector::Dist2D(Eyes, ItemAtOf(Owner.Get(), *Item).GetLocation()), 150.0, Reach);
			}
		}
	}
	if (CVarWorkshopLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: holding %s"), *Base.ToString());
	Refresh();
}

void FCEWorkshopMode::Drop()
{
	if (Held != EHeld::None && CVarWorkshopLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: let go of %s"), *HeldBase.ToString());
	Held = EHeld::None;
	HeldReference = FFormKey();
	HideActor(Ghost);
	Refresh();
}

void FCEWorkshopMode::Place()
{
	ACEPlayerController* PC = Owner.Get();
	const CEWorkshop::FCatalog* C = Catalog();
	if (!PC || !C || Held == EHeld::None) return;
	if (!bHeldValid)
	{
		PC->ClientNotification(TEXT("Can't place that here"));
		return;
	}
	UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: place %s at %s yaw %.0f%s"), *HeldBase.ToString(), *HeldLocation.ToCompactString(), HeldYaw,
		bPointSnapped ? TEXT(" (snapped)") : TEXT(""));
	if (Held == EHeld::New && C->Recipes.IsValidIndex(HeldRecipe))
	{
		PC->ServerWorkshopBuild(FCEFormRef(C->Recipes[HeldRecipe].Recipe), FCEFormRef(Workbench), HeldLocation, float(HeldYaw));
		// Ready to build another of the same, as the game does.
		return;
	}
	PC->ServerWorkshopMove(FCEFormRef(HeldReference), FCEFormRef(Workbench), HeldLocation, float(HeldYaw), PlaceEverywhere.IsValid() && bTimeoutFrozen);
	Drop();
}

bool FCEWorkshopMode::SnapToPoints(FVector& Location, double& Yaw) const
{
	// The game's snapping: a point on what's held joins a matching point on something built ("P-Floor" to "P-Floor",
	// a wall's "P-Floor-Dif" to a floor's edge), the two facing each other; the pair closest together, within reach.
	UCEWorkshopSubsystem* Ws = WorkshopOf(Owner.Get());
	if (!Ws) return false;
	const TArray<UCEWorkshopSubsystem::FSnapPoint>& Mine = Ws->SnapPointsOf(HeldBase);
	if (Mine.IsEmpty()) return false;
	const double ReachCm = CVarSnapReach.GetValueOnGameThread();
	const FTransform Free(FRotator(0.0, Yaw, 0.0), Location);
	double Best = ReachCm;
	FTransform Chosen;
	bool bFound = false;
	for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Ws->GetItems())
	{
		if (Pair.Key == HeldReference) continue;
		const FTransform Item = ItemAtOf(Owner.Get(), Pair.Value);
		if (FVector::Dist(Item.GetLocation(), Location) > 2500.0) continue;
		for (const UCEWorkshopSubsystem::FSnapPoint& Theirs : Ws->SnapPointsOf(Pair.Value.Base))
		{
			const FTransform TheirsWorld = Theirs.Local * Item;
			for (const UCEWorkshopSubsystem::FSnapPoint& Own : Mine)
			{
				if (!UCEWorkshopSubsystem::SnapPointsJoin(Own.Name, Theirs.Name)) continue;
				const double D = FVector::Dist((Own.Local * Free).GetLocation(), TheirsWorld.GetLocation());
				if (D >= Best) continue;
				// Held so that its point sits on theirs, turned to face it.
				Chosen = UCEWorkshopSubsystem::JoinedAt(Own.Local, TheirsWorld);
				Best = D;
				bFound = true;
			}
		}
	}
	if (!bFound) return false;
	Location = Chosen.GetLocation();
	Yaw = Chosen.Rotator().Yaw;
	return true;
}

void FCEWorkshopMode::Snap(FVector& Location, double& Yaw) const
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(Owner.Get());
	if (!Ws || !bSnap) return;
	bPointSnapped = SnapToPoints(Location, Yaw);
	if (bPointSnapped || !bGrid) return;
	// No snap points (or none near): the nearest built thing of the same kind, on its grid.
	// The nearest built thing of the same kind, within its own size or so.
	const FCEWorkshopItem* Best = nullptr;
	double BestDist = 0.0;
	FBox Size(ForceInit);
	for (const UCEWorkshopSubsystem::FPart& P : Ws->PartsOf(HeldBase)) Size += P.Mesh->GetBounds().GetBox().TransformBy(P.Local);
	if (!Size.IsValid) return;
	const FVector Extent = Size.GetSize();
	const double Near = FMath::Max(Extent.X, Extent.Y) * 1.6 + 60.0;
	for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Ws->GetItems())
	{
		if (Pair.Value.Base != HeldBase || Pair.Key == HeldReference) continue;
		const double D = FVector::Dist(ItemAtOf(Owner.Get(), Pair.Value).GetLocation(), Location);
		if (D < Near && (!Best || D < BestDist)) { Best = &Pair.Value; BestDist = D; }
	}
	if (!Best) return;
	const FTransform Other = ItemAtOf(Owner.Get(), *Best);
	FVector Local = Other.InverseTransformPositionNoScale(Location);
	// Its grid: whole sizes along its own axes. Level with it unless clearly a storey up or down (a storey: its own
	// height, or a wall's for flat pieces such as floors).
	const double Storey = FMath::Max(Extent.Z, 280.0);
	double CellX = FMath::RoundToDouble(Local.X / Extent.X), CellY = FMath::RoundToDouble(Local.Y / Extent.Y);
	const double CellZ = FMath::Abs(Local.Z) < Storey * 0.5 ? 0.0 : FMath::RoundToDouble(Local.Z / Storey);
	if (CellX == 0.0 && CellY == 0.0 && CellZ == 0.0)
	{
		// Aimed onto it: the next one along, on the side aimed at (not a second one in the same place).
		const FVector Eyes = Owner.IsValid() && Owner->PlayerCameraManager ? Owner->PlayerCameraManager->GetCameraLocation() : Location;
		const FVector Away = Other.InverseTransformVectorNoScale(Location - Eyes);
		const double Fx = Local.X / Extent.X + Away.X * 1e-4, Fy = Local.Y / Extent.Y + Away.Y * 1e-4;
		if (FMath::Abs(Fx) >= FMath::Abs(Fy)) CellX = Fx >= 0.0 ? 1.0 : -1.0;
		else CellY = Fy >= 0.0 ? 1.0 : -1.0;
	}
	Local = FVector(CellX * Extent.X, CellY * Extent.Y, CellZ * Storey);
	Location = Other.TransformPositionNoScale(Local);
	const double OtherYaw = Other.Rotator().Yaw;
	Yaw = OtherYaw + FMath::RoundToDouble(FRotator::NormalizeAxis(Yaw - OtherYaw) / 90.0) * 90.0;
}

void FCEWorkshopMode::UpdateHeld(float DeltaSeconds)
{
	ACEPlayerController* PC = Owner.Get();
	UWorld* World = PC ? PC->GetWorld() : nullptr;
	if (!World || Held == EHeld::None) return;
	Turn += ((bTurnRight || bMouseTurnRight) ? 1.f : 0.f) * TurnSpeed * DeltaSeconds - ((bTurnLeft || bMouseTurnLeft) ? 1.f : 0.f) * TurnSpeed * DeltaSeconds;
	FVector Eyes;
	FRotator ViewRot;
	PC->GetPlayerViewPoint(Eyes, ViewRot);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CEWorkshopHold), true, PC->GetPawn());
	if (Ghost.IsValid()) Params.AddIgnoredActor(Ghost.Get());
	// Resting where the game sets it down: its "P-WS-Origin" point if it has one (a foundation's pillar foot), else
	// its lowest point (a floor stands on the ground, not half in it). A thing made to hang (a ceiling light, a hanging
	// bulb) goes up against a ceiling instead, when there is one.
	double Bottom = 0.0, Top = 0.0;
	bool bHangs = false;
	if (UCEWorkshopSubsystem* Ws = WorkshopOf(PC))
	{
		const UCEWorkshopSubsystem::FSnapPoint* Origin = Ws->SnapPointsOf(HeldBase).FindByPredicate([](const UCEWorkshopSubsystem::FSnapPoint& P) { return P.Name.Equals(TEXT("P-WS-Origin"), ESearchCase::IgnoreCase); });
		FBox Box(ForceInit);
		for (const UCEWorkshopSubsystem::FPart& P : Ws->PartsOf(HeldBase)) Box += P.Mesh->GetBounds().GetBox().TransformBy(P.Local);
		if (Origin) Bottom = Origin->Local.GetLocation().Z;
		else if (Box.IsValid) Bottom = Box.Min.Z;
		// The game marks where a thing mounts with "P-WS-Autoplace", its Y axis into the surface: up, on its top, for
		// a ceiling light or a hanging bulb.
		const UCEWorkshopSubsystem::FSnapPoint* Mount = Ws->SnapPointsOf(HeldBase).FindByPredicate([&](const UCEWorkshopSubsystem::FSnapPoint& P)
		{
			return P.Name.Equals(TEXT("P-WS-Autoplace"), ESearchCase::IgnoreCase) && FMath::Abs(P.Local.GetRotation().GetAxisY().Z) > 0.7
				&& (!Box.IsValid || P.Local.GetLocation().Z >= Box.Max.Z - 10.0);
		});
		bHangs = Mount != nullptr;
		Top = Mount ? Mount->Local.GetLocation().Z : 0.0;
	}
	// Held out in front, set down on whatever is under it (the ground, a floor already built).
	FVector Out = Eyes + ViewRot.Vector() * Distance;
	FHitResult Hit;
	const bool bHit = World->LineTraceSingleByChannel(Hit, Eyes, Out, ECC_Visibility, Params);
	if (bHit) Out = Hit.ImpactPoint;
	bool bHung = false;
	if (bHangs && bGround)
	{
		// The ceiling looked at, or the one above where they look (a wall's, the floor's).
		FHitResult Up;
		if (bHit && Hit.ImpactNormal.Z < -0.5) bHung = true;
		else if (World->LineTraceSingleByChannel(Up, Out - ViewRot.Vector() * 5.0 + FVector(0, 0, 5.0), Out + FVector(0, 0, 800.0), ECC_Visibility, Params) && Up.ImpactNormal.Z < -0.5)
		{
			Out = Up.ImpactPoint;
			bHung = true;
		}
	}
	FHitResult Floor;
	if (!bHung && bGround && World->LineTraceSingleByChannel(Floor, Out + FVector(0, 0, 150.0), Out - FVector(0, 0, 2000.0), ECC_Visibility, Params)) Out = Floor.ImpactPoint;
	HeldLocation = Out - FVector(0.0, 0.0, bHung ? Top : Bottom);
	if (CVarWorkshopLog.GetValueOnGameThread() >= 2 && (HeldBase != LoggedHangs.Key || bHung != LoggedHangs.Value))
	{
		LoggedHangs = { HeldBase, bHung };
		UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: %s from %.0f to %.0f: %s"), *HeldBase.ToString(), Bottom, Top,
			!bHangs ? TEXT("stands") : bHung ? TEXT("hangs from the ceiling") : TEXT("hangs, no ceiling over it"));
	}
	HeldYaw = FRotator::NormalizeAxis(ViewRot.Yaw + 180.0 + Turn);
	Snap(HeldLocation, HeldYaw);
	const CEWorkshop::FWorkshop* W = Workshop();
	// In the build area (or, Place Everywhere's timeout frozen, a thing built taken out of it), and - the game's rule,
	// lifted by Place Everywhere's mode - not sitting inside something.
	bHeldValid = W && (W->Contains(HeldLocation) || (PlaceEverywhere.IsValid() && bTimeoutFrozen && Held == EHeld::Existing))
		&& (bPlaceOn || !HeldOverlaps(FTransform(FRotator(0.0, HeldYaw, 0.0), HeldLocation)));
	ShowParts(Ghost, GhostBase, HeldBase, FTransform(FRotator(0.0, HeldYaw, 0.0), HeldLocation), false, GhostTint);
	if (UMaterialInstanceDynamic* Tint = GhostTint.Get()) Tint->SetVectorParameterValue(TEXT("Color"), bHeldValid ? Valid : Invalid);
	static double LastLog = 0.0;
	if (CVarWorkshopLog.GetValueOnGameThread() >= 2 && FPlatformTime::Seconds() - LastLog > 1.0)
	{
		LastLog = FPlatformTime::Seconds();
		UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: held at %s yaw %.0f %s (ghost %s)"), *HeldLocation.ToCompactString(), HeldYaw,
			bHeldValid ? TEXT("valid") : TEXT("outside"), Ghost.IsValid() ? *Ghost->GetActorLocation().ToCompactString() : TEXT("none"));
	}
}

// ---------------------------------------------------------------- what's looked at

void FCEWorkshopMode::UpdateLooked()
{
	ACEPlayerController* PC = Owner.Get();
	UWorld* World = PC ? PC->GetWorld() : nullptr;
	UCEWorkshopSubsystem* Ws = WorkshopOf(PC);
	const CEWorkshop::FCatalog* C = Catalog();
	const CEWorkshop::FWorkshop* W = Workshop();
	FFormKey Now, NowBase;
	bool bNowBuilt = false;
	FTransform At;
	if (World && Ws && C && W && Held == EHeld::None)
	{
		FVector Eyes;
		FRotator ViewRot;
		PC->GetPlayerViewPoint(Eyes, ViewRot);
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEWorkshopLook), true, PC->GetPawn());
		if (Mark.IsValid()) Params.AddIgnoredActor(Mark.Get());
		FHitResult Hit;
		const bool bHit = World->LineTraceSingleByChannel(Hit, Eyes, Eyes + ViewRot.Vector() * Reach, ECC_Visibility, Params);
		// Built actors (turrets) first: characters don't stop the look trace, so the aim against their capsules, nearer
		// than what the trace hit.
		const FVector RayEnd = bHit ? Hit.ImpactPoint : Eyes + ViewRot.Vector() * Reach;
		double Nearest = TNumericLimits<double>::Max();
		for (TActorIterator<ACECharacter> It(World); It; ++It)
		{
			const FCEWorkshopItem* Item = Ws->GetItems().Find(It->GetActorReference());
			const UCapsuleComponent* Capsule = It->GetCapsuleComponent();
			if (!Item || !Capsule || It->GetActorReference().IsNull()) continue;
			const FVector Centre = Capsule->GetComponentLocation();
			const FVector OnRay = FMath::ClosestPointOnSegment(Centre, Eyes, RayEnd + ViewRot.Vector() * Capsule->GetScaledCapsuleRadius());
			const FVector Off = OnRay - Centre;
			if (FVector(Off.X, Off.Y, 0.0).Size() > Capsule->GetScaledCapsuleRadius() + 20.0 || FMath::Abs(Off.Z) > Capsule->GetScaledCapsuleHalfHeight() + 20.0) continue;
			const double Along = FVector::Dist(Eyes, OnRay);
			if (Along >= Nearest) continue;
			Nearest = Along;
			Now = Item->Reference;
			NowBase = Item->Base;
			bNowBuilt = true;
			At = ItemAtOf(Owner.Get(), *Item);
		}
		// Things built without collision (lamps, generators): aimed at where the aim crosses their bounds before what
		// the trace hit.
		if (Now.IsNull())
		{
			const double Limit = FVector::Dist(Eyes, RayEnd) + 30.0;
			const FVector Dir = ViewRot.Vector();
			for (const TPair<FFormKey, FCEWorkshopItem>& Pair : Ws->GetItems())
			{
				const FCEWorkshopItem& Item = Pair.Value;
				if (Item.IsWire() || Item.Workbench != Workbench) continue;
				const FTransform ItemAt = ItemAtOf(Owner.Get(), Item);
				if (FVector::DistSquared(ItemAt.GetLocation(), Eyes) > FMath::Square(Reach + 500.0)) continue;
				const FBox Local = Ws->LocalBoundsOf(Item.Base);
				if (!Local.IsValid) continue;
				// In its own space: the ray against its box.
				const FVector From = ItemAt.InverseTransformPosition(Eyes), To = ItemAt.InverseTransformPosition(Eyes + Dir * Limit);
				FVector HitPoint, HitNormal;
				float Time = 0.f;
				if (!FMath::LineExtentBoxIntersection(Local, From, To, FVector::ZeroVector, HitPoint, HitNormal, Time)) continue;
				const double Along = Time * Limit;
				if (Along >= Nearest) continue;
				Nearest = Along;
				Now = Item.Reference;
				NowBase = Item.Base;
				bNowBuilt = true;
				At = ItemAt;
			}
		}
		// Wires (thin, without collision): the one the aim passes close to, before anything else it crosses.
		{
			double WireNearest = FMath::Min(Nearest, FVector::Dist(Eyes, RayEnd) + 30.0);
			const FFormKey Wire = Ws->WireAlong(Eyes, ViewRot.Vector(), Workbench, WireNearest);
			if (!Wire.IsNull())
			{
				const FCEWorkshopItem& Item = Ws->GetItems()[Wire];
				Now = Wire;
				NowBase = Item.Base;
				bNowBuilt = true;
				At = ItemAtOf(Owner.Get(), Item);
			}
		}
		if (Now.IsNull() && bHit && W->Contains(Hit.ImpactPoint))
		{
			Now = Ws->ItemAt(Hit);
			if (!Now.IsNull())
			{
				const FCEWorkshopItem& Item = Ws->GetItems()[Now];
				NowBase = Item.Base;
				bNowBuilt = true;
				At = ItemAtOf(Owner.Get(), Item);
			}
			else if (const ACECellActor* Cell = Cast<ACECellActor>(Hit.GetActor()))
			{
				const FFormKey Ref = Cell->ReferenceAt(Hit);
				FFormKey Base;
				if (!Ref.IsNull() && Cell->FindReference(Ref, At, &Base) && (C->CanScrap(Base) || Repairable.Contains(Ref)) && !Ws->IsScrapped(Ref)) { Now = Ref; NowBase = Base; }
			}
		}
		// Bushes, plants and leaves the trace goes through (no collision, or only a trunk's): aimed at where the aim
		// crosses their model's bounds, if that's before what the trace hit.
		if (!bNowBuilt)
		{
			const double Limit = (bHit ? FVector::Dist(Eyes, Hit.ImpactPoint) : Reach) + 10.0;
			double Best = Limit;
			FFormKey BestRef;
			const ACECellActor* BestCell = nullptr;
			for (TActorIterator<ACECellActor> It(World); It; ++It)
			{
				double Along = 0.0;
				const FFormKey Ref = It->ReferenceAlong(Eyes, ViewRot.Vector(), Best, [&](const FFormKey& R, const FFormKey& Base) { return C->CanScrap(Base) || Repairable.Contains(R); }, Along);
				if (Ref.IsNull() || Ref == Now || Ws->IsScrapped(Ref) || Along >= Best || !W->Contains(Eyes + ViewRot.Vector() * Along)) continue;
				Best = Along;
				BestRef = Ref;
				BestCell = *It;
			}
			FFormKey Base;
			FTransform BestAt;
			if (BestCell && BestCell->FindReference(BestRef, BestAt, &Base)) { Now = BestRef; NowBase = Base; At = BestAt; }
		}
	}
	if (Now != Looked && CVarWorkshopLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: looking at %s (%s)"), *Now.ToString(), *NowBase.ToString());
	const bool bChanged = Now != Looked;
	Looked = Now;
	LookedBase = NowBase;
	bLookedBuilt = bNowBuilt;
	bLookedRepair = !bNowBuilt && Repairable.Contains(Now);
	const FCEWorkshopItem* LookedItem = bLookedBuilt && Ws ? Ws->GetItems().Find(Looked) : nullptr;
	if (!LookedItem || !LookedItem->IsWire()) HideActor(WireMark);
	if (Looked.IsNull()) HideActor(Mark);
	else if (LookedItem && LookedItem->IsWire())
	{
		// A wire: outlined along its curve.
		HideActor(Mark);
		if (bChanged || !WireMark.IsValid()) ShowWireMark(Looked);
	}
	else if (bChanged || !Mark.IsValid())
	{
		MarkReference = FFormKey();
		HideActor(Mark);
		const FLinearColor Color = bLookedBuilt ? Built : bLookedRepair ? Valid : Scrappable;
		if (!CVarWorkshopOutline.GetValueOnGameThread() || !ShowOutline(Looked, LookedBase, At, bLookedBuilt, Color))
		{
			ShowParts(Mark, MarkReference, LookedBase, At, true, MarkTint);
			if (UMaterialInstanceDynamic* Tint = MarkTint.Get()) Tint->SetVectorParameterValue(TEXT("Color"), Color);
		}
	}
	if (bChanged) Refresh();
}

AActor* FCEWorkshopMode::ShowParts(TWeakObjectPtr<AActor>& Slot, FFormKey& Shown, const FFormKey& Base, const FTransform& At, bool bShell,
	TWeakObjectPtr<UMaterialInstanceDynamic>& Tint)
{
	ACEPlayerController* PC = Owner.Get();
	UCEWorkshopSubsystem* Ws = WorkshopOf(PC);
	if (!PC || !Ws) return nullptr;
	if (Slot.IsValid() && Shown == Base)
	{
		Slot->SetActorTransform(At);
		return Slot.Get();
	}
	HideActor(Slot);
	UMaterialInterface* GhostMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_WorkshopGhost.M_CE_WorkshopGhost"));
	FActorSpawnParameters Spawn;
	Spawn.ObjectFlags |= RF_Transient;
	AActor* A = PC->GetWorld()->SpawnActor<AActor>(AActor::StaticClass(), At, Spawn);
	USceneComponent* RootComp = NewObject<USceneComponent>(A);
	A->SetRootComponent(RootComp);
	RootComp->RegisterComponent();
	UMaterialInstanceDynamic* Mid = GhostMaterial ? UMaterialInstanceDynamic::Create(GhostMaterial, A) : nullptr;
	for (const UCEWorkshopSubsystem::FPart& P : Ws->PartsOf(Base))
	{
		UStaticMeshComponent* M = NewObject<UStaticMeshComponent>(A);
		M->SetStaticMesh(P.Mesh);
		M->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		M->SetCastShadow(!bShell);
		M->SetupAttachment(RootComp);
		// A shell round what's there (a touch bigger, so it isn't lost in the surface); the held thing: its own look, tinted.
		M->SetRelativeTransform(bShell ? FTransform(P.Local.GetRotation(), P.Local.GetLocation(), P.Local.GetScale3D() * 1.01) : P.Local);
		if (Mid)
		{
			if (bShell) for (int32 i = 0; i < M->GetNumMaterials(); ++i) M->SetMaterial(i, Mid);
			else M->SetOverlayMaterial(Mid);
		}
		M->RegisterComponent();
	}
	A->SetActorTransform(At);
	if (CVarWorkshopLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: showing %s (%d parts%s) at %s"), *Base.ToString(),
		A->GetComponents().Num() - 1, Mid ? TEXT("") : TEXT(", no ghost material"), *At.GetLocation().ToCompactString());
	Slot = A;
	Shown = Base;
	Tint = Mid;
	return A;
}

bool FCEWorkshopMode::ShowOutline(const FFormKey& Reference, const FFormKey& Base, const FTransform& At, bool bBuilt, const FLinearColor& Color)
{
	ACEPlayerController* PC = Owner.Get();
	UCEWorkshopSubsystem* Ws = WorkshopOf(PC);
	UWorld* World = PC ? PC->GetWorld() : nullptr;
	if (!World || !Ws) return false;
	UMaterialInterface* Outline = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_WorkshopOutline.M_CE_WorkshopOutline"));
	if (!Outline)
	{
		static bool bTold = false;
		if (!bTold) UE_LOG(LogCommonwealth, Warning, TEXT("Workshop mode: M_CE_WorkshopOutline is missing (run Scripts/CreateMaterials.ps1 -Only make_workshop_outline)"));
		bTold = true;
		return false;
	}
	// What's drawn of it: a built thing's parts where it stands, else the cells' own (as Unreal draws them: grown trees,
	// plant species, stand-ins).
	TArray<ACECellActor::FDrawnShape> Shapes;
	if (bBuilt)
	{
		for (const UCEWorkshopSubsystem::FPart& P : Ws->PartsOf(Base)) if (P.Mesh) Shapes.Add({ nullptr, P.Mesh, nullptr, P.Local * At });
	}
	else
	{
		for (TActorIterator<ACECellActor> It(World); It; ++It) It->GetDrawnShapes(Reference, Shapes);
	}
	if (Shapes.IsEmpty()) return false;
	FActorSpawnParameters Spawn;
	Spawn.ObjectFlags |= RF_Transient;
	AActor* A = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Spawn);
	USceneComponent* RootComp = NewObject<USceneComponent>(A);
	A->SetRootComponent(RootComp);
	RootComp->RegisterComponent();
	auto Unseen = [&](UPrimitiveComponent* C, const UPrimitiveComponent* Source)
	{
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->SetCastShadow(false);
		C->SetRenderInMainPass(false);
		C->SetRenderInDepthPass(false);
		C->SetRenderCustomDepth(true);
		C->bHiddenInSceneCapture = true;
		C->bVisibleInReflectionCaptures = false;
		C->bVisibleInRayTracing = false;
		C->bAffectDistanceFieldLighting = false;
		// Its own materials (masked leaves cut the same; wind moves it the same).
		if (Source) for (int32 i = 0; i < Source->GetNumMaterials(); ++i) if (UMaterialInterface* M = Source->GetMaterial(i)) C->SetMaterial(i, M);
		C->SetupAttachment(RootComp);
	};
	for (const ACECellActor::FDrawnShape& S : Shapes)
	{
		if (S.Mesh)
		{
			UStaticMeshComponent* M = NewObject<UStaticMeshComponent>(A);
			M->SetStaticMesh(S.Mesh);
			Unseen(M, S.Source);
			M->SetWorldTransform(S.World);
			M->RegisterComponent();
		}
		else if (S.Skinned)
		{
			UInstancedSkinnedMeshComponent* M = NewObject<UInstancedSkinnedMeshComponent>(A);
			M->SetSkinnedAssetAndUpdate(S.Skinned, false); // (the setter that also tells the engine: the bare one tripped an ensure in editor builds)
			Unseen(M, S.Source);
			if (const UInstancedSkinnedMeshComponent* From = Cast<UInstancedSkinnedMeshComponent>(S.Source)) M->SetTransformProvider(From->GetTransformProvider());
			M->RegisterComponent();
			M->AddInstance(S.World, 0, /*bWorldSpace*/ true);
		}
	}
	UPostProcessComponent* Post = NewObject<UPostProcessComponent>(A);
	Post->bUnbound = true;
	Post->Priority = 1000.f;
	Post->SetupAttachment(RootComp);
	UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(Outline, A);
	Mid->SetVectorParameterValue(TEXT("Color"), Color);
	Mid->SetScalarParameterValue(TEXT("Width"), CVarWorkshopOutlineWidth.GetValueOnGameThread());
	Post->Settings.WeightedBlendables.Array.Add(FWeightedBlendable(1.f, Mid));
	Post->RegisterComponent();
	if (CVarWorkshopLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: outlining %s (%d shapes, %d plant species%s)"), *Reference.ToString(), Shapes.Num(),
		Shapes.FilterByPredicate([](const ACECellActor::FDrawnShape& S) { return S.Skinned != nullptr; }).Num(), bBuilt ? TEXT(", built") : TEXT(""));
	Mark = A;
	MarkReference = FFormKey();
	MarkTint = Mid;
	return true;
}

void FCEWorkshopMode::HideActor(TWeakObjectPtr<AActor>& Slot)
{
	if (AActor* A = Slot.Get()) A->Destroy();
	Slot.Reset();
	if (&Slot == &Ghost) GhostBase = FFormKey();
}

// ---------------------------------------------------------------- wiring

bool FCEWorkshopMode::CanWire(const FFormKey& Reference) const
{
	UCEWorkshopSubsystem* Ws = WorkshopOf(Owner.Get());
	const FCEWorkshopItem* Item = Ws ? Ws->GetItems().Find(Reference) : nullptr;
	if (!Item || Item->IsWire() || Item->Workbench != Workbench || !Ws->PowerTraitsOf(Item->Base).bTakesWires) return false;
	if (WireFrom.IsNull()) return true;
	if (Reference == WireFrom) return false;
	if (FVector::Dist(Ws->WireAttachPoint(WireFrom), Ws->WireAttachPoint(Reference)) > CVarWireReach.GetValueOnGameThread()) return false;
	for (const FFormKey& W : Ws->WiresOn(WireFrom))
	{
		const FCEWorkshopItem& Existing = Ws->GetItems()[W];
		if (Existing.WireFrom == Reference || Existing.WireTo == Reference) return false;
	}
	return true;
}

void FCEWorkshopMode::UpdateWire()
{
	ACEPlayerController* PC = Owner.Get();
	UCEWorkshopSubsystem* Ws = WorkshopOf(PC);
	if (WireFrom.IsNull() || !PC || !Ws || !Ws->GetItems().Contains(WireFrom))
	{
		if (!WireFrom.IsNull()) StopWire();
		return;
	}
	// From its attach point to what's looked at (its attach point, if it can take the wire), else where the aim lands.
	const FVector Start = Ws->WireAttachPoint(WireFrom);
	// (The hint bar shows T only while the wire can be attached: refreshed when that changes.)
	const bool bWasValid = bWireValid;
	bWireValid = bLookedBuilt && CanWire(Looked);
	if (bWireValid != bWasValid) Refresh();
	FVector End;
	if (bWireValid) End = Ws->WireAttachPoint(Looked);
	else
	{
		FVector Eyes;
		FRotator ViewRot;
		PC->GetPlayerViewPoint(Eyes, ViewRot);
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CEWorkshopWire), true, PC->GetPawn());
		if (WireGhost.IsValid()) Params.AddIgnoredActor(WireGhost.Get());
		End = PC->GetWorld()->LineTraceSingleByChannel(Hit, Eyes, Eyes + ViewRot.Vector() * Reach, ECC_Visibility, Params) ? Hit.ImpactPoint : Eyes + ViewRot.Vector() * Distance;
	}
	if (!WireGhost.IsValid())
	{
		UStaticMesh* Cylinder = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
		UMaterialInterface* GhostMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_WorkshopGhost.M_CE_WorkshopGhost"));
		if (!Cylinder) return;
		FActorSpawnParameters Spawn;
		Spawn.ObjectFlags |= RF_Transient;
		AActor* A = PC->GetWorld()->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Spawn);
		UStaticMeshComponent* M = NewObject<UStaticMeshComponent>(A);
		M->SetStaticMesh(Cylinder);
		M->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		M->SetCastShadow(false);
		A->SetRootComponent(M);
		M->RegisterComponent();
		if (GhostMaterial)
		{
			UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(GhostMaterial, A);
			M->SetMaterial(0, Mid);
			WireTint = Mid;
		}
		WireGhost = A;
	}
	// The engine's cylinder: 100 cm across and tall, along Z, centred.
	const FVector Along = End - Start;
	const double Length = FMath::Max(Along.Size(), 1.0);
	WireGhost->SetActorTransform(FTransform(FRotationMatrix::MakeFromZ(Along.GetSafeNormal()).ToQuat(), (Start + End) * 0.5, FVector(0.03, 0.03, Length / 100.0)));
	if (UMaterialInstanceDynamic* Tint = WireTint.Get()) Tint->SetVectorParameterValue(TEXT("Color"), bWireValid ? Valid : Invalid);
}

void FCEWorkshopMode::ShowWireMark(const FFormKey& Wire)
{
	HideActor(WireMark);
	ACEPlayerController* PC = Owner.Get();
	UCEWorkshopSubsystem* Ws = WorkshopOf(PC);
	TArray<FVector> Points;
	if (!PC || !Ws || !Ws->WireCurve(Wire, Points, 12)) return;
	UStaticMesh* Cylinder = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	UMaterialInterface* GhostMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/CEWorld/Materials/M_CE_WorkshopGhost.M_CE_WorkshopGhost"));
	if (!Cylinder) return;
	FActorSpawnParameters Spawn;
	Spawn.ObjectFlags |= RF_Transient;
	AActor* A = PC->GetWorld()->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Spawn);
	USceneComponent* Holder = NewObject<USceneComponent>(A);
	A->SetRootComponent(Holder);
	Holder->RegisterComponent();
	UMaterialInstanceDynamic* Mid = GhostMaterial ? UMaterialInstanceDynamic::Create(GhostMaterial, A) : nullptr;
	if (Mid) Mid->SetVectorParameterValue(TEXT("Color"), Built);
	for (int32 i = 0; i + 1 < Points.Num(); ++i)
	{
		// The engine's cylinder: 100 cm across and tall, along Z, centred; a little thicker than the wire.
		const FVector Along = Points[i + 1] - Points[i];
		UStaticMeshComponent* M = NewObject<UStaticMeshComponent>(A);
		M->SetStaticMesh(Cylinder);
		M->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		M->SetCastShadow(false);
		if (Mid) M->SetMaterial(0, Mid);
		M->SetupAttachment(Holder);
		M->RegisterComponent();
		M->SetWorldTransform(FTransform(FRotationMatrix::MakeFromZ(Along.GetSafeNormal()).ToQuat(), (Points[i] + Points[i + 1]) * 0.5,
			FVector(0.04, 0.04, FMath::Max(Along.Size(), 1.0) / 100.0)));
	}
	WireMark = A;
}

void FCEWorkshopMode::StopWire()
{
	WireFrom = FFormKey();
	bWireValid = false;
	HideActor(WireGhost);
}

// ---------------------------------------------------------------- input

bool FCEWorkshopMode::OnKey(const FKey& Key, bool bDown)
{
	if (!bActive) return false;
	if (Key == EKeys::C || Key == EKeys::Q)
	{
		(Key == EKeys::C ? bTurnLeft : bTurnRight) = bDown;
		return Held != EHeld::None;
	}
	// The game's mouse turning: left button held turns what's held clockwise (seen from above), right anticlockwise.
	if (Key == EKeys::LeftMouseButton || Key == EKeys::RightMouseButton)
	{
		bool& Turning = Key == EKeys::LeftMouseButton ? bMouseTurnRight : bMouseTurnLeft;
		const bool bWas = Turning;
		Turning = bDown && Held != EHeld::None;
		return Turning || bWas;
	}
	if (!bDown) return Key == EKeys::E || Key == EKeys::R || Key == EKeys::Tab || Key == EKeys::Enter || Key == EKeys::T;
	if (CVarWorkshopLog.GetValueOnGameThread()) UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: key %s"), *Key.ToString());
	ACEPlayerController* PC = Owner.Get();
	const TArray<FEntry> Row = GetRow();
	if (Key == EKeys::Escape)
	{
		Exit();
		return true;
	}
	if (!WireFrom.IsNull())
	{
		// Running a wire: T (or E) joins it to what's looked at; Tab or R lets it go.
		if (Key == EKeys::T || Key == EKeys::E)
		{
			if (bWireValid && PC) PC->ServerWorkshopWire(FCEFormRef(WireFrom), FCEFormRef(Looked), FCEFormRef(Workbench));
			if (bWireValid) StopWire();
		}
		else if (Key == EKeys::Tab || Key == EKeys::R) StopWire();
		else return false;
		Refresh();
		return true;
	}
	if (Key == EKeys::T && Held == EHeld::None)
	{
		if (bLookedBuilt && CanWire(Looked)) { WireFrom = Looked; UpdateWire(); Refresh(); }
		return true;
	}
	if (Held != EHeld::None)
	{
		if (Key == EKeys::E || Key == EKeys::Enter) Place();
		else if (Key == EKeys::Tab) Drop();
		else if (Key == EKeys::R)
		{
			// What's held: a thing built goes into storage, a new one is let go.
			if (Held == EHeld::Existing && PC) PC->ServerWorkshopRemove(FCEFormRef(HeldReference), FCEFormRef(Workbench));
			Drop();
		}
		else if (OnPlaceKey(Key)) {}
		else return false;
		return true;
	}
	if (OnPlaceKey(Key))
	{
		Refresh();
		return true;
	}
	if (Key == EKeys::Left || Key == EKeys::Right)
	{
		if (Row.Num()) Selected = (Selected + (Key == EKeys::Right ? 1 : -1) + Row.Num()) % Row.Num();
	}
	else if (Key == EKeys::E && bLookedBuilt)
	{
		// Something built, looked at: picked up to move. (The world's own things stay put: R scraps them.)
		Hold(EHeld::Existing, LookedBase, INDEX_NONE, Looked);
	}
	else if (Key == EKeys::Down || Key == EKeys::Enter || Key == EKeys::E)
	{
		if (Row.IsValidIndex(Selected))
		{
			const FEntry& E = Row[Selected];
			if (E.Menu)
			{
				Path.Add(int32(E.Menu - Current()->Children.GetData()));
				Selected = 0;
			}
			else if (const CEWorkshop::FCatalog* C = Catalog()) Hold(EHeld::New, C->Recipes[E.Recipe].Created, E.Recipe, FFormKey());
		}
	}
	else if (Key == EKeys::R)
	{
		ScrapOrRepairLooked();
	}
	else if (Key == EKeys::Up || Key == EKeys::Tab)
	{
		if (Path.Num()) Selected = Path.Pop();
		else if (Key == EKeys::Tab) Exit();
	}
	else
	{
		return false;
	}
	Refresh();
	return true;
}

void FCEWorkshopMode::ScrapOrRepairLooked()
{
	ACEPlayerController* PC = Owner.Get();
	if (Looked.IsNull() || !PC || bAsking) return;
	const FFormKey Ref = Looked, Bench = Workbench, Base = LookedBase;
	const bool bRepair = bLookedRepair;
	const TWeakObjectPtr<ACEPlayerController> WeakPC(PC);
	auto Go = [WeakPC, Ref, Bench, bRepair]
	{
		ACEPlayerController* P = WeakPC.Get();
		if (!P) return;
		if (bRepair) P->ServerWorkshopRepair(FCEFormRef(Ref), FCEFormRef(Bench));
		else P->ServerWorkshopRemove(FCEFormRef(Ref), FCEFormRef(Bench));
	};
	FCEFrontEnd* Menus = PC->GetFrontEnd();
	// Storing what was built gives it back whole: nothing to ask.
	if (bLookedBuilt || !Menus || !CVarConfirmScrap.GetValueOnGameThread()) { Go(); return; }
	UCEScriptSubsystem* Scripts = PC->GetWorld() ? PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	TSharedPtr<const FCEGameData> Data;
	if (UCEWorldSubsystem* World = PC->GetGameInstance() ? PC->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr) { FString E; Data = World->IsGameDataReady() ? World->GetGameData(E) : nullptr; }
	const CEWorkshop::FCatalog* C = Catalog();
	auto Setting = [Scripts](const TCHAR* Name, const TCHAR* Fallback) { const FString T = Scripts ? Scripts->GetGameSettingString(Name) : FString(); return T.IsEmpty() ? FString(Fallback) : T; };
	const FString Name = Data ? CEInterface::WithoutTags(Data->GetDisplayName(Base)) : FString();
	FString Text;
	TArray<FString> Buttons = { Setting(TEXT("sYes"), TEXT("Yes")), Setting(TEXT("sNo"), TEXT("No")) };
	if (bRepair && C)
	{
		// The game's: "Repair %s for:" and what it takes (or, short of it, what's missing).
		TMap<FFormKey, int32> Have = Stock;
		if (const ACECharacter* Me = Cast<ACECharacter>(PC->GetPawn())) for (const FCEInventoryItem& I : Me->GetInventory()) Have.FindOrAdd(I.Item.ToKey()) += I.Count;
		const IConsoleVariable* Free = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Workshop.Free"));
		bool bEnough = (Free && Free->GetBool()) || ACECharacter::IsGodMode();
		const TArray<TPair<FFormKey, int32>> Cost = C->RepairCost(Base);
		FString Lines;
		bool bShort = false;
		for (const TPair<FFormKey, int32>& Need : Cost)
		{
			const int32 Count = CEWorkshop::CountComponent(*C, Have, Need.Key);
			bShort |= Count < Need.Value;
			Lines += FString::Printf(TEXT("\n%s %d (%d)"), Data ? *CEInterface::WithoutTags(Data->GetDisplayName(Need.Key)) : *Need.Key.ToString(), Need.Value, Count);
		}
		bEnough |= !bShort;
		Text = (bEnough ? Setting(TEXT("sWorkshopRepairItemPrompt"), TEXT("Repair %s for:")) : Setting(TEXT("sWorkshopCannotRepairItemPrompt"), TEXT("You do not have components to repair %s:"))).Replace(TEXT("%s"), *Name) + Lines;
		if (!bEnough) Buttons = { Setting(TEXT("sOk"), TEXT("OK")) };
		if (!bEnough) { bAsking = true; Menus->ShowLocalMessageBox(Text, Buttons, [WeakPC](int32) { if (ACEPlayerController* P = WeakPC.Get()) if (FCEWorkshopMode* M = P->GetWorkshopMode()) M->bAsking = false; }); return; }
	}
	else Text = Setting(TEXT("sWorkshopScrapItemPrompt"), TEXT("Scrap %s?")).Replace(TEXT("%s"), *Name);
	bAsking = true;
	Menus->ShowLocalMessageBox(Text, Buttons, [WeakPC, Go](int32 Button)
	{
		if (ACEPlayerController* P = WeakPC.Get()) if (FCEWorkshopMode* M = P->GetWorkshopMode()) M->bAsking = false;
		if (Button == 0) Go();
	});
}

bool FCEWorkshopMode::OnWheel(float Delta)
{
	if (!bActive || Held == EHeld::None) return false;
	Distance = FMath::Clamp(Distance + Delta * 50.0, 100.0, Reach);
	return true;
}

void FCEWorkshopMode::Tick(float DeltaSeconds)
{
	if (!bActive) return;
	ACEPlayerController* PC = Owner.Get();
	const CEWorkshop::FWorkshop* W = Workshop();
	// Walked out of the settlement (or it's gone): workshop mode ends.
	// (Place Everywhere's timeout frozen: not while carrying something out.)
	const bool bStay = PlaceEverywhere.IsValid() && bTimeoutFrozen && Held == EHeld::Existing;
	if (!PC || !W || !PC->GetPawn() || (!bStay && !W->Contains(PC->GetPawn()->GetActorLocation()) && FVector::Dist(PC->GetPawn()->GetActorLocation(), W->WorldLocation()) > 2000.0))
	{
		Exit();
		return;
	}
	UpdateHeld(DeltaSeconds);
	UpdateLooked();
	UpdateWire();
	if (!bShown) Refresh();
	// Pictures rendered since: into the row.
	if (Icons)
	{
		if (UCEWorkshopSubsystem* Ws = WorkshopOf(PC)) Icons->Tick(*Ws);
		if (Icons->NumRendered() != IconsShown)
		{
			IconsShown = Icons->NumRendered();
			Refresh();
		}
	}
	if (Root) Root->Tick(DeltaSeconds);
}

void FCEWorkshopMode::Command(const FString& Cmd, const FString& Arg)
{
	auto Key = [this](const FKey& K) { OnKey(K, true); OnKey(K, false); };
	if (Cmd == TEXT("exit")) Exit();
	else if (Cmd == TEXT("menu"))
	{
		// "3,1": into the 4th entry, then its 2nd.
		Path.Reset();
		Selected = 0;
		TArray<FString> Parts;
		Arg.ParseIntoArray(Parts, TEXT(","));
		for (const FString& P : Parts) { Selected = FCString::Atoi(*P); Key(EKeys::Down); }
	}
	else if (Cmd == TEXT("pick")) { Selected = FCString::Atoi(*Arg); Refresh(); }
	else if (Cmd == TEXT("ui")) { bLoggedBase = false; Refresh();
		if (View) UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: view %s, visibility %s, parent %d, shown %d, tint %s"), *View->GetTickSpaceGeometry().GetLocalSize().ToString(),
			*View->GetVisibility().ToString(), View->GetParentWidget().IsValid(), bShown, TEXT("-")); UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: root frame %d of %d, %d top children"), Root ? Root->GetFrame() : -1, Root ? Root->GetFrameCount() : -1, Root ? Root->GetChildren().Num() : -1); }
	else if (Cmd == TEXT("find"))
	{
		// Tests: the menu opened at a recipe, by name ("perk": the first needing a perk); its menu path logged.
		const CEWorkshop::FCatalog* C = Catalog();
		const CEWorkshop::FWorkshop* W = Workshop();
		if (!C) return;
		auto Wanted = [&](const CEWorkshop::FRecipe& R)
		{
			if (Arg.Equals(TEXT("perk"), ESearchCase::IgnoreCase)) return R.Conditions.ContainsByPredicate([](const FCondition& X) { return X.Function == 448; });
			if (Arg.Contains(TEXT(":"))) return R.Created == CEData::ParseFormKey(Arg); // what it makes
			return R.Name.Contains(Arg);
		};
		TArray<int32> Trail;
		TFunction<bool(const CEWorkshop::FMenuNode&)> Search = [&](const CEWorkshop::FMenuNode& N) -> bool
		{
			int32 Row = 0;
			for (int32 R : N.Recipes)
			{
				if (!C->IsForWorkshop(C->Recipes[R], W)) continue;
				if (Wanted(C->Recipes[R])) { Selected = Row; return true; }
				++Row;
			}
			for (int32 i = 0; i < N.Children.Num(); ++i)
			{
				Trail.Push(i);
				if (Search(N.Children[i])) return true;
				Trail.Pop();
			}
			return false;
		};
		if (!Search(C->Root)) { UE_LOG(LogCommonwealth, Warning, TEXT("workshop find: no recipe %s"), *Arg); return; }
		Path = Trail;
		// (After the categories shown there.)
		for (const FEntry& E : GetRow()) Selected += E.Menu ? 1 : 0;
		FString Where;
		for (int32 i : Path) Where += FString::Printf(TEXT("%d,"), i);
		UE_LOG(LogCommonwealth, Log, TEXT("workshop find: %s at menu %s pick %d"), *GetRow()[Selected].Name, *Where, Selected);
		Refresh();
	}
	else if (Cmd == TEXT("build"))
	{
		// The pick, whatever is looked at (E would move that instead); or place what's held.
		const TArray<FEntry> Row = GetRow();
		if (Held != EHeld::None) Key(EKeys::E);
		else if (Row.IsValidIndex(Selected) && Row[Selected].Recipe != INDEX_NONE) Hold(EHeld::New, Catalog()->Recipes[Row[Selected].Recipe].Created, Row[Selected].Recipe, FFormKey());
	}
	else if (Cmd == TEXT("grab")) Key(EKeys::E);
	else if (Cmd == TEXT("wire")) Key(EKeys::T);
	else if (Cmd == TEXT("look"))
	{
		// Tests: the view onto something built ("-1": the newest, "-2" the one before...), at its middle.
		UCEWorkshopSubsystem* Ws = WorkshopOf(Owner.Get());
		ACEPlayerController* PC = Owner.Get();
		if (!Ws || !PC) return;
		TArray<const FCEWorkshopItem*> Things;
		// ("wire": the newest wire, at the middle of its curve.)
		const bool bWire = Arg.Equals(TEXT("wire"), ESearchCase::IgnoreCase);
		for (const TPair<FFormKey, FCEWorkshopItem>& I : Ws->GetItems()) if (I.Value.IsWire() == bWire) Things.Add(&I.Value);
		Things.Sort([](const FCEWorkshopItem& A, const FCEWorkshopItem& B) { return A.Reference.LocalId < B.Reference.LocalId; });
		if (bWire)
		{
			TArray<FVector> Points;
			if (Things.IsEmpty() || !Ws->WireCurve(Things.Last()->Reference, Points, 2)) return;
			FVector WireEyes;
			FRotator WireView;
			PC->GetPlayerViewPoint(WireEyes, WireView);
			PC->SetControlRotation((Points[1] - WireEyes).Rotation());
			return;
		}
		const int32 Index = Things.Num() + FCString::Atoi(*Arg);
		if (!Things.IsValidIndex(Index)) return;
		FBox Box(ForceInit);
		for (const UCEWorkshopSubsystem::FPart& P : Ws->PartsOf(Things[Index]->Base)) Box += P.Mesh->GetBounds().GetBox().TransformBy(P.Local);
		const FTransform At = ItemAtOf(Owner.Get(), *Things[Index]);
		// Power things at their wire point (on top, in sight), the rest at their middle.
		const FVector Target = Ws->PowerTraitsOf(Things[Index]->Base).bTakesWires ? Ws->WireAttachPoint(Things[Index]->Reference) - FVector(0, 0, 5)
			: Box.IsValid ? At.TransformPosition(Box.GetCenter()) : At.GetLocation();
		FVector Eyes;
		FRotator ViewRot;
		PC->GetPlayerViewPoint(Eyes, ViewRot);
		PC->SetControlRotation((Target - Eyes).Rotation());
		UE_LOG(LogCommonwealth, Log, TEXT("workshop look: %s"), *Things[Index]->Reference.ToString());
	}
	else if (Cmd == TEXT("repair"))
	{
		// Tests: R on a broken thing of this settlement's, by its reference (as if aimed at).
		const FFormKey Ref = CEData::ParseFormKey(Arg);
		UWorld* World = Owner.IsValid() ? Owner->GetWorld() : nullptr;
		if (!World || !Repairable.Contains(Ref)) { UE_LOG(LogCommonwealth, Warning, TEXT("workshop repair: %s isn't broken here (%d are)"), *Arg, Repairable.Num()); return; }
		FTransform At;
		FFormKey Base;
		for (TActorIterator<ACECellActor> It(World); It; ++It) if (It->FindReference(Ref, At, &Base)) break;
		Looked = Ref;
		LookedBase = Base;
		bLookedBuilt = false;
		bLookedRepair = true;
		ScrapOrRepairLooked();
	}
	else if (Cmd == TEXT("store")) Key(EKeys::R);
	else if (Cmd == TEXT("rotate")) { Turn += FCString::Atof(*Arg); }
	else if (Cmd == TEXT("distance")) { Distance = FCString::Atod(*Arg); }
	else if ((Cmd == TEXT("wheel") || Cmd == TEXT("click")) && FSlateApplication::IsInitialized())
	{
		// Tests: the mouse as Slate gets it (wheel <notches>, click L|R <seconds held>).
		FSlateApplication& App = FSlateApplication::Get();
		const FVector2D At = App.GetCursorPos();
		if (Cmd == TEXT("wheel"))
		{
			App.ProcessMouseWheelOrGestureEvent(FPointerEvent(0, At, At, TSet<FKey>(), EKeys::MouseWheelAxis, FCString::Atof(*Arg), FModifierKeysState()), nullptr);
			UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: wheel %s, held %.0f cm out"), *Arg, Distance);
		}
		else
		{
			TArray<FString> Parts;
			Arg.ParseIntoArrayWS(Parts);
			const FKey Button = Parts.Num() && Parts[0].StartsWith(TEXT("R")) ? EKeys::RightMouseButton : EKeys::LeftMouseButton;
			const float Hold = Parts.Num() > 1 ? FCString::Atof(*Parts[1]) : 0.5f;
			const double YawBefore = HeldYaw;
			App.ProcessMouseButtonDownEvent(nullptr, FPointerEvent(0, At, At, TSet<FKey>({ Button }), Button, 0.f, FModifierKeysState()));
			if (ACEPlayerController* PC = Owner.Get())
			{
				FTimerHandle Handle;
				PC->GetWorldTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(PC, [PC, Button, YawBefore]()
				{
					if (FSlateApplication::IsInitialized())
					{
						const FVector2D Now = FSlateApplication::Get().GetCursorPos();
						FSlateApplication::Get().ProcessMouseButtonUpEvent(FPointerEvent(0, Now, Now, TSet<FKey>(), Button, 0.f, FModifierKeysState()));
					}
					if (const FCEWorkshopMode* M = PC->GetWorkshopMode()) UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: %s held turned it from yaw %.0f to %.0f"), *Button.ToString(), YawBefore, M->GetHeldYaw());
				}), FMath::Max(0.05f, Hold), false);
			}
		}
	}
	else if (Cmd == TEXT("key")) Key(FKey(*Arg));
	else if (Cmd == TEXT("dump"))
	{
		TArray<FString> Lines;
		if (UCEWorkshopSubsystem* Ws = WorkshopOf(Owner.Get())) Ws->DescribeDrawing(Lines);
		for (const FString& L : Lines) UE_LOG(LogCommonwealth, Log, TEXT("workshop dump: %s"), *L);
	}
	else if (Cmd == TEXT("row"))
	{
		const TArray<FEntry> Row = GetRow();
		for (int32 i = 0; i < Row.Num(); ++i) UE_LOG(LogCommonwealth, Log, TEXT("workshop row %d%s: %s%s"), i, i == Selected ? TEXT("*") : TEXT(""), Row[i].Menu ? TEXT("[menu] ") : TEXT(""), *Row[i].Name);
	}
	else if (Cmd == TEXT("ratings"))
	{
		RatingsAt = -1.0;
		RefreshRatings();
		const CEWorkshop::FRatings& R = Ratings;
		UE_LOG(LogCommonwealth, Log, TEXT("workshop ratings: people %.0f food %.1f water %.1f power %.0f (uses %.0f) safety %.0f beds %.0f happiness %.0f%s"),
			R.People, R.Food, R.Water, R.PowerGenerated, R.PowerRequired, R.Safety, R.Beds, R.Happiness, RatingsExtra.IsNull() ? TEXT("") : TEXT(" (with what's held)"));
	}
	else if (Cmd == TEXT("movie"))
	{
		// The movie's node tree (names, type, shown, text) under a path, for laying out what the engine fills.
		InitMovie();
		TFunction<void(const FSwfNode*, int32)> Print = [&Print](const FSwfNode* N, int32 Depth)
		{
			const FSwfMatrix& M = N->GetMatrix();
			UE_LOG(LogCommonwealth, Log, TEXT("workshop movie: %s%s type %d%s at %.0f,%.0f%s%s"), *FString::ChrN(Depth * 2, TEXT(' ')), *N->GetName(), int32(N->GetType()),
				N->IsVisible() ? TEXT("") : TEXT(" hidden"), M.TX, M.TY, N->IsText() ? TEXT(" text: ") : TEXT(""), N->IsText() ? *N->GetText() : TEXT(""));
			if (Depth < 6) for (const TSharedPtr<FSwfNode>& C : N->GetChildren()) Print(C.Get(), Depth + 1);
		};
		if (const FSwfNode* N = Root ? Root->Find(Arg.IsEmpty() ? TEXT("WorkshopBase_mc") : *Arg) : nullptr) Print(N, 0);
	}
	else UE_LOG(LogCommonwealth, Warning, TEXT("workshop: unknown command %s"), *Cmd);
}

// ---------------------------------------------------------------- the movie

bool FCEWorkshopMode::InitMovie()
{
	if (Root) return true;
	ACEPlayerController* PC = Owner.Get();
	Library = PC ? CEInterface::GetLibrary(PC->GetGameInstance()) : nullptr;
	const TSharedPtr<const FSwfMovie> Movie = Library ? Library->Load(TEXT("Interface/Workshop.swf")) : nullptr;
	if (!Movie)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Workshop mode: Interface/Workshop.swf isn't in the game data"));
		return false;
	}
	Root = FSwfNode::Create(Movie, 0);
	View = SNew(SSwfView).Library(Library).Root(Root);
	{
		// What this movie has (a mod's may lay itself out differently): its top clips, and the ones drawn from here.
		FString Top;
		for (const TSharedPtr<FSwfNode>& C : Root->GetChildren()) Top += (Top.IsEmpty() ? TEXT("") : TEXT(", ")) + C->GetName();
		FString Missing;
		for (const TCHAR* Need : { TEXT("WorkshopBase_mc"), TEXT("WorkshopBase_mc.ItemNameBase_mc.ItemName_tf"), TEXT("WorkshopBase_mc.RequirementsBase_mc"), TEXT("WorkshopBase_mc.DisplayPathBase_mc.DisplayPath_tf"), TEXT("WorkshopBase_mc.SelectionBracket_mc") })
		{
			if (!Root->Find(Need)) Missing += (Missing.IsEmpty() ? TEXT("") : TEXT(", ")) + FString(Need);
		}
		UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: movie's top clips: %s; missing: %s"), *Top, Missing.IsEmpty() ? TEXT("none") : *Missing);
	}
	// What the engine doesn't fill yet: the settlement's ratings, perks, what it produces, new-recipe marks.
	for (const TCHAR* Hidden : { TEXT("WorkshopBase_mc.PerkPanel0_mc"), TEXT("WorkshopBase_mc.PerkPanel1_mc"), TEXT("WorkshopBase_mc.IconCardBase_mc"),
		TEXT("WorkshopBase_mc.NewRecipeIcon_mc"), TEXT("WorkshopBase_mc.ButtonBackground_mc") })
	{
		if (FSwfNode* N = Root->Find(Hidden)) N->SetVisible(false);
	}
	// The ratings bar along the top: shown (the movie starts it hidden), filled by Refresh; the trend arrow isn't known.
	if (FSwfNode* Bar = Root->Find(TEXT("WorkshopBase_mc")))
	{
		for (const TSharedPtr<FSwfNode>& C : Bar->GetChildren())
		{
			if (C->GetName().StartsWith(TEXT("Happiness")) || C->GetName().StartsWith(TEXT("HappyBar"))) C->SetVisible(true);
		}
	}
	if (FSwfNode* N = Root->Find(TEXT("WorkshopBase_mc.HappinessHappyBase_mc.HappyArrow_mc"))) N->SetVisible(false);
	return true;
}

void FCEWorkshopMode::SetText(const TCHAR* NodePath, const FString& Text)
{
	if (FSwfNode* N = Root ? Root->Find(NodePath) : nullptr) N->SetText(Text);
}

void FCEWorkshopMode::Refresh()
{
	ACEPlayerController* PC = Owner.Get();
	if (!bActive || !PC || !InitMovie()) return;
	UGameViewportClient* Client = PC->GetWorld() ? PC->GetWorld()->GetGameViewport() : nullptr;
	if (!bShown && Client)
	{
		Client->AddViewportWidgetContent(View.ToSharedRef(), 6);
		Viewport = Client;
		bShown = true;
	}
	Root->SetVisible(true);
	const CEWorkshop::FCatalog* C = Catalog();
	const TArray<FEntry> Row = GetRow();
	Selected = Row.Num() ? FMath::Clamp(Selected, 0, Row.Num() - 1) : 0;
	TSharedPtr<const FCEGameData> Data;
	if (UCEWorldSubsystem* Ws = PC->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>()) { FString E; Data = Ws->IsGameDataReady() ? Ws->GetGameData(E) : nullptr; }

	// Where in the menu ("STRUCTURES > WOOD > FLOORS"), and the row of what's in it, the pick under the bracket.
	FString Where;
	if (C)
	{
		const CEWorkshop::FMenuNode* N = &C->Root;
		for (int32 i : Path)
		{
			if (!N->Children.IsValidIndex(i)) break;
			N = &N->Children[i];
			Where += (Where.IsEmpty() ? TEXT("") : TEXT("  >  ")) + N->Name.ToUpper();
		}
	}
	SetText(TEXT("WorkshopBase_mc.DisplayPathBase_mc.DisplayPath_tf"), Where);
	FSwfNode* Base = Root->Find(TEXT("WorkshopBase_mc"));
	if (Base && View && !bLoggedBase)
	{
		bLoggedBase = true;
		const FBox2f B = View->GetStageBounds(*Base);
		const FSwfMatrix& M = Base->GetTimelineMatrix();
		UE_LOG(LogCommonwealth, Log, TEXT("Workshop mode: base clip visible %d alpha %.2f (add %.2f), at %.0f,%.0f scale %.2f,%.2f, stage bounds %s; root visible %d alpha %.2f; %d children"), Base->IsVisible(), Base->GetAlpha(),
			Base->GetColorTransform().Add.A, M.TX, M.TY, M.A, M.D, *B.ToString(), Root->IsVisible(), Root->GetAlpha(), Base->GetChildren().Num());
	}
	FSwfNode* NameField = Root->Find(TEXT("WorkshopBase_mc.ItemNameBase_mc.ItemName_tf"));
	for (FSwfNode* N : RowNodes) if (Base) Base->RemoveChild(N);
	RowNodes.Reset();
	FSwfNode* Bracket = Root->Find(TEXT("WorkshopBase_mc.SelectionBracket_mc"));
	if (Bracket) Bracket->SetVisible(Row.Num() > 0);
	if (!Icons) Icons = MakeUnique<FCEWorkshopIcons>(PC->GetGameInstance());
	if (!RowView && Client)
	{
		RowView = SNew(SCEWorkshopRow);
		RowView->StageSize = Root->GetMovie().StageSize;
		Client->AddViewportWidgetContent(RowView.ToSharedRef(), 7);
	}
	if (RowView) RowView->Pictures.Reset();
	if (Base && NameField && Bracket && View)
	{
		// The game's row: each entry's picture (rendered from its model), the pick in the selection bracket, its
		// neighbours dimmer either side as far as the row's brackets reach. An entry with no picture (yet, or ever: an
		// actor, a list) shows its name in its place.
		const FBox2f Slot = View->GetStageBounds(*Bracket);
		const FVector2f Centre = Slot.GetCenter();
		const FVector2f Size = Slot.GetSize();
		const float Step = Size.X * 1.08f;
		const int32 Across = FMath::Max(1, int32((Centre.X - 80.f) / Step));
		const float Width = NameField->GetLocalBounds(true).GetSize().X;
		for (int32 d = -Across; d <= Across; ++d)
		{
			const int32 i = Selected + d;
			if (!Row.IsValidIndex(i)) continue;
			const FVector2f At = Centre + FVector2f(d * Step, 0.f);
			const FFormKey Picture = PictureOf(Row[i]);
			const FSlateBrush* Brush = Icons->Get(Picture);
			if (Brush && RowView)
			{
				const FVector2f Half = Size * (d == 0 ? 0.47f : 0.4f);
				RowView->Pictures.Add({ FBox2f(At - Half, At + Half), Brush, d == 0 ? 1.f : 0.55f });
				// A category: its name under its picture (FURNITURE, STRUCTURES, POWER...), as the game's row names them.
				if (Row[i].Menu)
				{
					if (FSwfNode* L = Base->AddChild(FSwfNode::Create(NameField->GetMovieRef(), NameField->GetCharacter()), FString::Printf(TEXT("RowName%d"), i)))
					{
						const float Scale = d == 0 ? 0.9f : 0.75f;
						L->SetText(Row[i].Name.ToUpper());
						L->SetScale(Scale, Scale);
						L->SetPosition(At + FVector2f(-Width * Scale * 0.5f, Size.Y * 0.5f - 30.f));
						L->SetAlpha(d == 0 ? 1.f : 0.6f);
						RowNodes.Add(L);
					}
				}
				continue;
			}
			FSwfNode* T = Base->AddChild(FSwfNode::Create(NameField->GetMovieRef(), NameField->GetCharacter()), FString::Printf(TEXT("Row%d"), i));
			if (!T) continue;
			const float Scale = d == 0 ? 0.6f : 0.5f;
			T->SetText(Row[i].Menu ? Row[i].Name.ToUpper() : Row[i].Name);
			T->SetScale(Scale, Scale);
			T->SetPosition(At + FVector2f(-Width * Scale * 0.5f, -12.f));
			T->SetAlpha(d == 0 ? 1.f : 0.55f);
			RowNodes.Add(T);
		}
	}

	// The pick (or what's looked at, or held): its name, description, what it needs and how much is to hand.
	FString Name, Description;
	const CEWorkshop::FRecipe* Recipe = nullptr;
	if (Held != EHeld::None && C && C->Recipes.IsValidIndex(HeldRecipe)) Recipe = &C->Recipes[HeldRecipe];
	else if (Held == EHeld::None && Row.IsValidIndex(Selected) && Row[Selected].Recipe != INDEX_NONE && C) Recipe = &C->Recipes[Row[Selected].Recipe];
	// (The row's pick, not what the crosshair is on: that one's named in its keys' hints below.)
	if (Held == EHeld::Existing && Data) Name = Data->GetDisplayName(HeldBase);
	else if (Recipe) Name = Recipe->Name;
	else if (Row.IsValidIndex(Selected)) Name = Row[Selected].Name;
	if (Recipe && Data)
	{
		FRecordData R;
		FString E;
		if (Data->GetDatabase().Read(Recipe->Recipe, R, E)) Description = Data->GetText(R, CEData::MakeTag("DESC"));
	}
	SetText(TEXT("WorkshopBase_mc.ItemNameBase_mc.ItemName_tf"), CEInterface::WithoutTags(Name).ToUpper());
	SetText(TEXT("WorkshopBase_mc.DescriptionBase_mc.Description_tf"), Description);

	FSwfNode* List = Root->Find(TEXT("WorkshopBase_mc.RequirementsBase_mc.RequirementsList_mc"));
	for (FSwfNode* N : RequirementNodes) if (List) List->RemoveChild(N);
	RequirementNodes.Reset();
	// What the crosshair is on, when R would scrap (or store) it: what that gives back, as the game's panel lists it.
	// Otherwise what the row's pick needs (what E builds).
	TArray<TPair<FFormKey, int32>> Yield, RepairCost;
	UCEScriptSubsystem* Scripts = PC && PC->GetWorld() ? PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (Held == EHeld::None && WireFrom.IsNull() && !Looked.IsNull() && C)
	{
		const FCEWorkshopItem* LookedItem = bLookedBuilt ? (WorkshopOf(PC) ? WorkshopOf(PC)->GetItems().Find(Looked) : nullptr) : nullptr;
		if (bLookedRepair) RepairCost = C->RepairCost(LookedBase);
		else if (!LookedItem || !LookedItem->IsWire()) Yield = C->ScrapYield(LookedBase);
	}
	const bool bYield = Yield.Num() > 0;
	const TArray<TPair<FFormKey, int32>>* Listed = bYield ? &Yield : RepairCost.Num() ? &RepairCost : Recipe && Recipe->Components.Num() ? &Recipe->Components : nullptr;
	if (FSwfNode* Req = Root->Find(TEXT("WorkshopBase_mc.RequirementsBase_mc"))) Req->SetVisible(Listed != nullptr);
	const FString Header = bYield ? FString(bLookedBuilt ? TEXT("$STORE") : TEXT("$SCRAP")) : FString(TEXT("$REQUIRES"));
	// (Repairing: the game's own heading, REPAIR WITH.)
	const FString RepairHeader = RepairCost.Num() && Scripts ? Scripts->GetGameSettingString(TEXT("sWorkshopMenuRepairText")) : FString();
	SetText(TEXT("WorkshopBase_mc.RequirementsBase_mc.TopListText_tf"), !RepairHeader.IsEmpty() ? RepairHeader : RepairCost.Num() ? FString(TEXT("REPAIR WITH")) : Data ? Data->Translate(Header) : Header.Mid(1));
	for (const TCHAR* Arrow : { TEXT("ScrollUp"), TEXT("ScrollDown") }) if (FSwfNode* N = List ? List->Find(Arrow) : nullptr) N->SetVisible(false);
	if (Listed && List && Data)
	{
		// Carried junk counts too (the host breaks it down as it builds).
		TMap<FFormKey, int32> Have = Stock;
		if (const ACECharacter* Me = Cast<ACECharacter>(PC->GetPawn())) for (const FCEInventoryItem& I : Me->GetInventory()) Have.FindOrAdd(I.Item.ToKey()) += I.Count;
		for (int32 i = 0; i < Listed->Num(); ++i)
		{
			const TPair<FFormKey, int32>& Need = (*Listed)[i];
			const int32 Count = CEWorkshop::CountComponent(*C, Have, Need.Key);
			TSharedPtr<FSwfNode> Entry = FSwfNode::CreateClass(List->GetMovieRef(), TEXT("RequirementsListEntry"));
			FSwfNode* Added = Entry ? List->AddChild(Entry, FString::Printf(TEXT("Req%d"), i)) : nullptr;
			if (!Added) continue;
			Added->SetPosition(FVector2f(0.f, 6.f + 28.f * i));
			// As the game lists them: the component, then how many it takes (or gives) and (how many there are).
			const TOptional<FLinearColor> Shade = bYield || Count >= Need.Value ? TOptional<FLinearColor>() : TOptional<FLinearColor>(FLinearColor(0.55f, 0.55f, 0.55f));
			if (FSwfNode* T = Added->Find(TEXT("textField"))) { T->SetText(CEInterface::WithoutTags(Data->GetDisplayName(Need.Key))); T->SetTextColor(Shade); }
			if (FSwfNode* T = Added->Find(TEXT("count"))) { T->SetText(FString::Printf(TEXT("%d (%d)"), Need.Value, Count)); T->SetTextColor(Shade); }
			if (FSwfNode* Tag = Added->Find(TEXT("TaggedIcon_mc"))) Tag->SetVisible(false);
			RequirementNodes.Add(Added);
		}
	}
	// The perks it needs (HasPerk(rank) == 1 among its conditions), as the game's two perk panels show them.
	TArray<FFormKey> Perks;
	if (Recipe)
	{
		for (const FCondition& Cond : Recipe->Conditions)
		{
			if (Cond.Function == 448 && !Cond.Param1Form.IsNull() && Cond.Test(1.f, Cond.Value) && !Cond.Test(0.f, Cond.Value)) Perks.AddUnique(Cond.Param1Form);
		}
	}
	RefreshPerks(Perks);
	// How many of the pick this settlement has.
	int32 BuiltHere = 0;
	if (Recipe) if (UCEWorkshopSubsystem* Ws = WorkshopOf(PC)) for (const TPair<FFormKey, FCEWorkshopItem>& I : Ws->GetItems()) BuiltHere += I.Value.Workbench == Workbench && I.Value.Base == Recipe->Created ? 1 : 0;
	SetText(TEXT("WorkshopBase_mc.BuiltItemCountText_mc.ItemCount_tf"), Recipe && BuiltHere ? FString::Printf(TEXT("%d"), BuiltHere) : FString());

	RefreshRatings();

	// The hints, as the game's bar has them.
	TArray<TPair<FString, FString>> Hints;
	if (Held != EHeld::None)
	{
		Hints.Emplace(TEXT("E"), Held == EHeld::New ? TEXT("$BUILD") : TEXT("$PLACE"));
		Hints.Emplace(TEXT("C/Q"), TEXT("$ROTATE"));
		Hints.Emplace(TEXT("R"), Held == EHeld::Existing ? TEXT("$STORE") : TEXT("$CANCEL"));
		Hints.Emplace(TEXT("TAB"), TEXT("$BACK"));
	}
	else
	{
		if (!WireFrom.IsNull())
		{
			if (bWireValid) Hints.Emplace(TEXT("T"), TEXT("$ATTACH WIRE"));
		}
		else if (!Looked.IsNull())
		{
			if (bLookedBuilt && CanWire(Looked)) Hints.Emplace(TEXT("T"), TEXT("$ATTACH WIRE"));
			if (bLookedBuilt) Hints.Emplace(TEXT("E"), TEXT("$MOVE"));
			Hints.Emplace(TEXT("R"), bLookedBuilt ? TEXT("$STORE") : bLookedRepair ? TEXT("$REPAIR") : TEXT("$SCRAP"));
		}
		if (!bLookedBuilt && WireFrom.IsNull() && Row.IsValidIndex(Selected)) Hints.Emplace(TEXT("E"), Row[Selected].Menu ? TEXT("$SELECT") : TEXT("$BUILD"));
		Hints.Emplace(TEXT("TAB"), !WireFrom.IsNull() ? TEXT("$CANCEL") : Path.Num() ? TEXT("$BACK") : TEXT("$EXIT"));
	}
	for (TPair<FString, FString>& H : Hints) if (Data) H.Value = Data->Translate(H.Value);
	// What the crosshair is on, by name, on what R does to it (SCRAP TABLE, STORE GENERATOR).
	if (!Looked.IsNull() && Held == EHeld::None && WireFrom.IsNull() && Data)
	{
		const FString LookedName = CEInterface::WithoutTags(Data->GetDisplayName(LookedBase)).ToUpper();
		for (TPair<FString, FString>& H : Hints) if (H.Key == TEXT("R") && !LookedName.IsEmpty()) H.Value += TEXT(" ") + LookedName;
	}
	FSwfNode* Bar = Root->Find(TEXT("WorkshopBase_mc.ButtonHintBar_mc"));
	if (!Bar && Base)
	{
		if (TSharedPtr<FSwfNode> Made = FSwfNode::CreateClass(Root->GetMovieRef(), TEXT("Shared.AS3.BSButtonHintBar")))
		{
			Bar = Base->AddChild(Made, TEXT("ButtonHintBar_mc"));
			if (Bar) Bar->SetPosition(FVector2f(640.f, 660.f));
		}
	}
	if (Bar && View) FCEFrontEnd::LayoutHints(*Bar, Root->GetMovieRef(), *View, Hints);
}

void FCEWorkshopMode::RefreshRatings()
{
	ACEPlayerController* PC = Owner.Get();
	UCEWorkshopSubsystem* Ws = WorkshopOf(PC);
	if (!Ws || !Root) return;
	// What's held counts as if built (the game's bar shows what placing it would make).
	const FFormKey Extra = Held == EHeld::New ? HeldBase : FFormKey();
	const double Now = FPlatformTime::Seconds();
	if (Now - RatingsAt > 0.5 || Extra != RatingsExtra)
	{
		Ratings = Ws->RatingsOf(Workbench, Extra);
		Ratings.People = People;
		Ratings.Happiness = Happiness;
		RatingsAt = Now;
		RatingsExtra = Extra;
	}
	CEWorkshop::FRatings Adds;
	if (!Extra.IsNull()) Adds.AddObject(Ws->RatingValuesOf(Extra));
	TSharedPtr<const FCEGameData> Data;
	if (UCEWorldSubsystem* World = PC && PC->GetGameInstance() ? PC->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr) { FString E; Data = World->IsGameDataReady() ? World->GetGameData(E) : nullptr; }
	const FLinearColor Short(0.95f, 0.25f, 0.2f), Gains(0.35f, 1.f, 0.35f);
	// The movie's own formatted text (size, weight, alignment) with the words put in: its labels hold a "$TOKEN", its
	// values "999".
	auto Fill = [this](FSwfNode* Node, const FString& Placeholder, const FString& With)
	{
		const FString& Template = RatingTemplates.FindOrAdd(Node, Node->GetText());
		if (Template.Contains(Placeholder)) Node->SetText(Template.Replace(*Placeholder, *With), Node->IsHtml() || Template.StartsWith(TEXT("<")));
		else Node->SetText(With.Replace(TEXT(">"), TEXT("")).Replace(TEXT("<"), TEXT("")));
	};
	auto Show = [&](const TCHAR* Base, const TCHAR* Label, const TCHAR* Token, float Value, bool bShort, bool bGains)
	{
		FSwfNode* B = Root->Find(*FString::Printf(TEXT("WorkshopBase_mc.%s"), Base));
		if (!B) return;
		if (FSwfNode* L = B->Find(*FString::Printf(TEXT("%sLabel_tf"), Label)))
		{
			// The happiness label's placeholder is cut short ("$HAPPINES"); the word is the whole one.
			const FString Word = FString(Token) == TEXT("$HAPPINES") ? TEXT("$HAPPINESS") : FString(Token);
			Fill(L, Token, Data ? Data->Translate(Word) : Word.Mid(1));
		}
		if (FSwfNode* V = B->Find(*FString::Printf(TEXT("%sValue_tf"), Label)))
		{
			Fill(V, TEXT(">999<"), FString::Printf(TEXT(">%d<"), FMath::RoundToInt(Value)));
			V->SetTextColor(bGains ? TOptional<FLinearColor>(Gains) : bShort ? TOptional<FLinearColor>(Short) : TOptional<FLinearColor>());
		}
	};
	const CEWorkshop::FRatings& R = Ratings;
	Show(TEXT("HappinessPeopleBase_mc"), TEXT("People"), TEXT("$PEOPLE"), R.People, false, false);
	Show(TEXT("HappinessFoodBase_mc"), TEXT("Food"), TEXT("$FOOD"), R.Food, R.Food < R.People, Adds.Food > 0.f);
	Show(TEXT("HappinessWaterBase_mc"), TEXT("Water"), TEXT("$WATER"), R.Water, R.Water < R.People, Adds.Water > 0.f);
	Show(TEXT("HappinessPowerBase_mc"), TEXT("Power"), TEXT("$POWER"), R.PowerGenerated, R.PowerRequired > R.PowerGenerated, Adds.PowerGenerated > 0.f);
	Show(TEXT("HappinessSafetyBase_mc"), TEXT("Safety"), TEXT("$SAFETY"), R.Safety, R.Safety < R.People, Adds.Safety > 0.f);
	Show(TEXT("HappinessBedsBase_mc"), TEXT("Beds"), TEXT("$BEDS"), R.Beds, R.Beds < R.People, Adds.Beds > 0.f);
	Show(TEXT("HappinessHappyBase_mc"), TEXT("Happy"), TEXT("$HAPPINES"), R.Happiness, R.People > 0.f && R.Happiness < 50.f, false);
	// Size: how full the settlement is, when it has a limit (ce.Workshop.MaxItems; none: no meter).
	const IConsoleVariable* MaxVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Workshop.MaxItems"));
	const int32 Max = MaxVar ? MaxVar->GetInt() : 0;
	if (FSwfNode* Size = Root->Find(TEXT("WorkshopBase_mc.HappinessSizeBase_mc")))
	{
		Size->SetVisible(Max > 0);
		if (FSwfNode* L = Size->Find(TEXT("textField"))) L->SetText(Data ? Data->Translate(TEXT("$SIZE")) : FString(TEXT("SIZE")));
		int32 Here = 0;
		for (const TPair<FFormKey, FCEWorkshopItem>& I : Ws->GetItems()) Here += I.Value.Workbench == Workbench ? 1 : 0;
		const float Full = Max > 0 ? FMath::Clamp(float(Here) / Max, 0.f, 1.f) : 0.f;
		const float WithHeld = Max > 0 ? FMath::Clamp(float(Here + (Extra.IsNull() ? 0 : 1)) / Max, 0.f, 1.f) : 0.f;
		if (FSwfNode* F = Size->Find(TEXT("SizeMeter_mc.Fill_mc"))) F->SetScale(Full, 1.f);
		if (FSwfNode* G = Size->Find(TEXT("SizeMeter_mc.GhostFill_mc"))) G->SetScale(WithHeld, 1.f);
	}
}

// ---------------------------------------------------------------- keys

FCEWorkshopMode* FCEWorkshopKeys::Mode() const
{
	return Owner.IsValid() ? Owner->GetWorkshopMode() : nullptr;
}

void FCEWorkshopKeys::Tick(const float, FSlateApplication&, TSharedRef<ICursor>)
{
	// V held in play: workshop mode, if this is a settlement.
	ACEPlayerController* PC = Owner.Get();
	FCEWorkshopMode* M = Mode();
	if (VDown > 0.0 && PC && M && !M->IsActive() && FPlatformTime::Seconds() - VDown > 0.6)
	{
		VDown = -1.0;
		const FCEFrontEnd* Menus = PC->GetFrontEnd();
		if (!Menus || Menus->GetScreen() == FCEFrontEnd::EScreen::None)
		{
			// In a settlement: its workshop. Elsewhere, as in the game, the camera swings free round the player for as
			// long as V is held (the mouse turns it, the wheel brings it nearer), from where it is, behind them.
			UCEWorkshopSubsystem* Ws = PC->GetWorld() ? PC->GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr;
			ACECharacter* Body = Cast<ACECharacter>(PC->GetPawn());
			if (!Ws || !Body || Ws->FindWorkshopAt(Body->GetActorLocation())) PC->ServerWorkshopHere();
			else if (!(PC->GetScriptInputDisabled() & FCEInputDisabled::CamSwitch))
			{
				if (!Body->IsVanityCamera()) Body->ToggleVanityCamera();
				Body->SetVanityAngles(0.f, -1.f);
				bVanityHeld = Body->IsVanityCamera();
				UE_LOG(LogCommonwealth, Log, TEXT("Camera: vanity while V is held"));
			}
		}
	}
}

bool FCEWorkshopKeys::HandleKeyDownEvent(FSlateApplication&, const FKeyEvent& Event)
{
	// A menu over the workshop (the scrap question, the wait menu) has the keys and the mouse.
	if (const ACEPlayerController* MenuPC = Owner.Get(); MenuPC && MenuPC->IsMenuOnScreen()) return false;
	const UConsole* Console = GEngine && GEngine->GameViewport ? GEngine->GameViewport->ViewportConsole.Get() : nullptr;
	if (Console && Console->ConsoleActive()) return false;
	if (Event.GetKey() == EKeys::V && !Event.IsRepeat()) VDown = FPlatformTime::Seconds();
	FCEWorkshopMode* M = Mode();
	return M && M->IsActive() && !Event.IsRepeat() && M->OnKey(Event.GetKey(), true);
}

bool FCEWorkshopKeys::HandleKeyUpEvent(FSlateApplication&, const FKeyEvent& Event)
{
	FCEWorkshopMode* M = Mode();
	if (Event.GetKey() == EKeys::V)
	{
		// V tapped (let go before holding it opens the workshop): first person <-> third (the game's TogglePOV), in play
		// with no menu up.
		const bool bTap = VDown > 0.0 && FPlatformTime::Seconds() - VDown < 0.6;
		VDown = -1.0;
		ACEPlayerController* PC = Owner.Get();
		if (bVanityHeld)
		{
			bVanityHeld = false;
			ACECharacter* Body = PC ? Cast<ACECharacter>(PC->GetPawn()) : nullptr;
			if (Body && Body->IsVanityCamera()) Body->ToggleVanityCamera();
		}
		const FCEFrontEnd* Menus = PC ? PC->GetFrontEnd() : nullptr;
		if (bTap && PC && (!M || !M->IsActive()) && (!Menus || Menus->GetScreen() == FCEFrontEnd::EScreen::None))
		{
			if (ACECharacter* Body = Cast<ACECharacter>(PC->GetPawn()); Body && !(PC->GetScriptInputDisabled() & FCEInputDisabled::CamSwitch))
			{
				if (Body->IsVanityCamera()) Body->ToggleVanityCamera();
				else Body->SetThirdPerson(!Body->IsThirdPerson(), TEXT("V"));
			}
		}
	}
	return M && M->IsActive() && M->OnKey(Event.GetKey(), false);
}

bool FCEWorkshopKeys::HandleMouseWheelOrGestureEvent(FSlateApplication&, const FPointerEvent& Event, const FPointerEvent*)
{
	FCEWorkshopMode* M = Mode();
	ACEPlayerController* PC = Owner.Get();
	if (ACECharacter* Body = PC && (!M || !M->IsActive()) ? Cast<ACECharacter>(PC->GetPawn()) : nullptr; Body && Body->IsVanityCamera())
	{
		Body->ZoomVanityCamera(Event.GetWheelDelta());
		return true;
	}
	return M && M->OnWheel(Event.GetWheelDelta());
}

bool FCEWorkshopKeys::HandleMouseButtonDownEvent(FSlateApplication&, const FPointerEvent& Event)
{
	// A menu over the workshop (the scrap question, the wait menu) has the keys and the mouse.
	if (const ACEPlayerController* MenuPC = Owner.Get(); MenuPC && MenuPC->IsMenuOnScreen()) return false;
	FCEWorkshopMode* M = Mode();
	return M && M->IsActive() && M->OnKey(Event.GetEffectingButton(), true);
}

bool FCEWorkshopKeys::HandleMouseButtonUpEvent(FSlateApplication&, const FPointerEvent& Event)
{
	// A menu over the workshop (the scrap question, the wait menu) has the keys and the mouse.
	if (const ACEPlayerController* MenuPC = Owner.Get(); MenuPC && MenuPC->IsMenuOnScreen()) return false;
	FCEWorkshopMode* M = Mode();
	return M && M->IsActive() && M->OnKey(Event.GetEffectingButton(), false);
}

void FCEWorkshopMode::RefreshPerks(const TArray<FFormKey>& Perks)
{
	ACEPlayerController* PC = Owner.Get();
	UCEWorldSubsystem* World = PC ? PC->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	const ACECharacter* Me = PC ? Cast<ACECharacter>(PC->GetPawn()) : nullptr;
	const TSet<FFormKey> HeldPerks = Me ? Me->GetPerkSet() : TSet<FFormKey>();
	auto Decode = [&](const FFormKey& Perk, FPerkRecord& Out)
	{
		FRecordData R;
		return Data && Data->GetDatabase().Read(Perk, R, Error) && CEData::DecodePerk(R, Out);
	};
	for (int32 p = 0; p < 2; ++p)
	{
		FSwfNode* Panel = Root ? Root->Find(*FString::Printf(TEXT("WorkshopBase_mc.PerkPanel%d_mc"), p)) : nullptr;
		if (!Panel) continue;
		FPerkRecord Rank;
		const bool bShow = Perks.IsValidIndex(p) && Decode(Perks[p], Rank);
		Panel->SetVisible(bShow);
		if (!bShow) { PerkShown[p] = FFormKey(); continue; }
		const FFormKey Perk = Perks[p];
		// Its rank: ranks chain by NNAM (rings in the game's data, lowest level first); a plain chain counts back from NumRanks.
		TArray<TPair<FFormKey, int32>> Ring;
		bool bRing = false;
		for (FFormKey At = Perk; !At.IsNull() && Ring.Num() < 32;)
		{
			FPerkRecord R;
			if (!Decode(At, R)) break;
			Ring.Emplace(At, R.Level);
			if (R.Next == Perk) { bRing = true; break; }
			At = R.Next;
			if (Ring.ContainsByPredicate([&](const TPair<FFormKey, int32>& X) { return X.Key == At; })) break;
		}
		int32 RankNumber = 1;
		if (bRing)
		{
			Ring.StableSort([](const TPair<FFormKey, int32>& A, const TPair<FFormKey, int32>& B) { return A.Value < B.Value; });
			RankNumber = 1 + Ring.IndexOfByPredicate([&](const TPair<FFormKey, int32>& X) { return X.Key == Perk; });
		}
		else RankNumber = FMath::Max(1, int32(Rank.NumRanks) - (Ring.Num() - 1));
		FString Name = CEInterface::WithoutTags(Data->GetDisplayName(Perk)).TrimStartAndEnd().ToUpper();
		if (Rank.NumRanks > 1 || RankNumber > 1) Name += FString::Printf(TEXT(" %d"), RankNumber);
		if (FSwfNode* T = Panel->Find(TEXT("PerkName_tf"))) T->SetText(Name);
		if (FSwfNode* T = Panel->Find(TEXT("Requires_tf"))) T->SetText(Data->Translate(TEXT("$REQUIRES")));
		if (FSwfNode* Lock = Panel->Find(TEXT("PerkLock_mc"))) Lock->SetVisible(!HeldPerks.Contains(Perk));
		// Its Vault Boy: the perk's own movie, else the game's by the rank's id, else the default (as the perk chart).
		if (PerkShown[p] != Perk && Library)
		{
			PerkShown[p] = Perk;
			if (FSwfNode* Holder = Panel->Find(TEXT("PerkLoaderClip_mc")))
			{
				Holder->RemoveAddedChildren();
				TArray<FString> Tries;
				if (!Rank.Swf.IsEmpty()) Tries.Add(Rank.Swf.StartsWith(TEXT("Interface"), ESearchCase::IgnoreCase) ? Rank.Swf : TEXT("Interface/") + Rank.Swf);
				Tries.Add(FString::Printf(TEXT("Interface/Components/VaultBoys/Perks/PerkClip_%x.swf"), Perk.LocalId));
				Tries.Add(TEXT("Interface/Components/VaultBoys/Perks/PerkClip_Default.swf"));
				for (const FString& Try : Tries)
				{
					const TSharedPtr<const FSwfMovie> Movie = Library->Load(Try.Replace(TEXT("\\"), TEXT("/")));
					if (!Movie) continue;
					if (FSwfNode* Clip = Holder->AddChild(FSwfNode::Create(Movie, 0), TEXT("VaultBoy")))
					{
						// Fit between the panel's "requires" line and the perk's name (panel 0..130 across, 18..96 down;
						// the holder sits at -10,8 in it), centred.
						const FBox2f B = Clip->GetLocalBounds(true);
						const FVector2f Room(110.f, 76.f), Middle(75.f, 49.f);
						const float Fit = B.bIsValid && B.GetSize().X > 1.f && B.GetSize().Y > 1.f ? FMath::Min(Room.X / B.GetSize().X, Room.Y / B.GetSize().Y) : 0.25f;
						Clip->SetScale(Fit, Fit);
						if (B.bIsValid) Clip->SetPosition(Middle - B.GetCenter() * Fit);
						Clip->Play();
					}
					break;
				}
			}
		}
	}
}
