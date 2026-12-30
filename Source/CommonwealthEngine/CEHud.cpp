// SPDX-License-Identifier: MIT
#include "CEHud.h"
#include "CEHazards.h"
#include "CEHudFramework.h"
#include "CEWorkshopMode.h"
#include "CEWorld/CEAppearance.h"
#include "CECustomMenus.h"
#include "CEWorld/CEModCrafting.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEWeaponModel.h"
#include "CECrime.h"
#include "EngineUtils.h"

#include "CECharacter.h"
#include "CEInterface.h"
#include "CEPlayerController.h"
#include "CEGameState.h"
#include "CEData/PluginHeader.h"
#include "CEUI/SwfView.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEItemEdit.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CommonwealthEngine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"

using namespace CEUI;

static TAutoConsoleVariable<int32> CVarHud(TEXT("ce.Hud"), 1, TEXT("The HUD (the game's HUDMenu movie): 0 hides it."));
static TAutoConsoleVariable<float> CVarHudMessageScale(TEXT("ce.Hud.MessageScale"), 0.8f,
	TEXT("Size of the HUD's notification messages (top left), 1 = as the movie draws them."));

FCEHud::FCEHud(ACEPlayerController* InOwner) : Owner(InOwner) {}

FCEHud::~FCEHud()
{
	if (View && Viewport.IsValid() && bAdded) Viewport->RemoveViewportWidgetContent(View.ToSharedRef());
}

FSwfNode* FCEHud::Find(const TCHAR* Path) const
{
	return Root ? Root->Find(Path) : nullptr;
}

void FCEHud::Hide(const TCHAR* Path) const
{
	if (FSwfNode* Node = Find(Path)) Node->SetVisible(false);
}

void FCEHud::HideUnfilled(const TCHAR* Path)
{
	if (FSwfNode* Node = Find(Path))
	{
		Node->SetVisible(false);
		Unfilled.Add(Node);
	}
}

bool FCEHud::Init()
{
	if (Root || bFailed) return Root.IsValid();
	Library = CEInterface::GetLibrary(Owner.IsValid() ? Owner->GetGameInstance() : nullptr);
	if (!Library) return false; // game data still loading
	const TSharedPtr<const FSwfMovie> Movie = Library->Load(TEXT("Interface/HUDMenu.swf"));
	Root = Movie ? FSwfNode::Create(Movie, 0) : nullptr;
	if (!Root)
	{
		bFailed = true;
		UE_LOG(LogCommonwealth, Warning, TEXT("HUD: Interface/HUDMenu.swf isn't in the game data; no HUD"));
		return false;
	}
	// What the engine has nothing to show in yet.
	for (const TCHAR* Path : { TEXT("SafeRect_mc"), TEXT("RightMeters_mc.HUDActiveEffectsWidget_mc"), TEXT("RightMeters_mc.FatigueWarning_mc"),
		TEXT("RightMeters_mc.FlashLightWidget_mc"), TEXT("RightMeters_mc.ExplosiveAmmoCount_mc"), TEXT("RightMeters_mc.PowerArmorLowBatteryWarning_mc"),
		TEXT("RightMeters_mc.ActionPointMeter_mc.Optional_mc"), TEXT("RightMeters_mc.ActionPointMeter_mc.ActionPointSegments_mc"),
		TEXT("BottomCenterGroup_mc.CritMeter_mc"), TEXT("BottomCenterGroup_mc.PerkVaultBoy_mc"), TEXT("BottomCenterGroup_mc.SubtitleText_mc"),
		TEXT("BottomCenterGroup_mc.CompassWidget_mc.QuestMarkerHolder_mc"),
		TEXT("LeftMeters_mc.HPMeter_mc.Optional_mc"), TEXT("LeftMeters_mc.HPMeter_mc.RadsBar_mc"), TEXT("LeftMeters_mc.RadsMeter_mc"),
		TEXT("LeftMeters_mc.LocationText_mc"), TEXT("CenterGroup_mc.QuickContainerWidget_mc"), TEXT("CenterGroup_mc.ExplosiveIndicatorBase_mc"),
		TEXT("CenterGroup_mc.DirectionalHitIndicatorBase_mc"), TEXT("CenterGroup_mc.HitIndicator_mc"), TEXT("CenterGroup_mc.RolloverWidget_mc.LegendaryIcon_mc"),
		TEXT("CenterGroup_mc.RolloverWidget_mc.TaggedForSearchIcon_mc"), TEXT("TopRightGroup_mc"), TEXT("TopCenterGroup_mc.EnemyHealthMeter_mc"), TEXT("TopCenterGroup_mc.StealthMeter_mc"),
		TEXT("HUDNotificationsGroup_mc.XPMeter_mc"), TEXT("HUDNotificationsGroup_mc.QuestVaultBoy_mc"), TEXT("HUDNotificationsGroup_mc.TutorialText_mc"),
		TEXT("HUDNotificationsGroup_mc.PromptMessageHolder_mc"), TEXT("HUDNotificationsGroup_mc.QuestUpdates_mc") })
	{
		HideUnfilled(Path);
	}
	for (const TCHAR* Group : { TEXT("RightMeters_mc"), TEXT("LeftMeters_mc"), TEXT("TopRightGroup_mc"), TEXT("HUDNotificationsGroup_mc") })
	{
		if (FSwfNode* Node = Find(Group)) Home.Add(Group, Node->GetPosition());
	}
	// Compass letters: one direction marker each, in the holder the markers scroll in.
	if (FSwfNode* Holder = Find(TEXT("BottomCenterGroup_mc.CompassWidget_mc.OtherMarkerHolder_mc")))
	{
		const TCHAR* Letters[] = { TEXT("N"), TEXT("E"), TEXT("S"), TEXT("W") };
		for (int32 i = 0; i < 4; ++i)
		{
			if (FSwfNode* Marker = Holder->AddChild(FSwfNode::CreateClass(Movie, TEXT("DirectionMarkerWidget")), Letters[i]))
			{
				if (FSwfNode* Text = Marker->GetChild(TEXT("Direction_tf"))) Text->SetText(Letters[i]);
				Directions.Emplace(Marker->AsShared(), i * 90.f);
			}
		}
	}
	// The rollover's button hint: one BSButtonHint in its bar.
	if (FSwfNode* Bar = Find(TEXT("CenterGroup_mc.RolloverWidget_mc.ButtonHintBar_mc")))
	{
		auto MakeHint = [&](const TCHAR* Name, const TCHAR* Key)
		{
			FSwfNode* Hint = Bar->AddChild(FSwfNode::CreateClass(Movie, TEXT("Shared.AS3.BSButtonHint")), Name);
			if (!Hint) return Hint;
			if (FSwfNode* Second = Hint->GetChild(TEXT("SecondaryIconHolderInstance"))) Second->SetVisible(false);
			// On a keyboard the game shows the key's name in the text font: "E)".
			if (FSwfNode* Icon = Hint->Find(TEXT("IconHolderInstance.IconAnimInstance.Icon_tf")))
			{
				Icon->SetAutoSize(true);
				Icon->SetText(FString::Printf(TEXT("<font face=\"$MAIN_Font_Bold\">%s)</font>"), Key), true);
			}
			return Hint;
		};
		FSwfNode* Hint = MakeHint(TEXT("Hint"), TEXT("E"));
		FSwfNode* Transfer = MakeHint(TEXT("TransferHint"), TEXT("R"));
		if (Hint) RolloverHint = Hint->AsShared();
		if (Transfer)
		{
			TransferHint = Transfer->AsShared();
			if (FSwfNode* Label = Transfer->GetChild(TEXT("textField_tf"))) { Label->SetAutoSize(true); const FString Said = Library->Translate(TEXT("$TRANSFER")); Label->SetText(Said.StartsWith(TEXT("$")) ? FString(TEXT("Transfer")) : Said); }
			Transfer->SetVisible(false);
		}
	}
	// The notifications' holders (the movie hides them until there's something to show).
	for (const TCHAR* Path : { TEXT("HUDNotificationsGroup_mc"), TEXT("HUDNotificationsGroup_mc.Messages_mc"), TEXT("HUDNotificationsGroup_mc.ObjectiveUpdates_mc") })
	{
		if (FSwfNode* Node = Find(Path)) Node->SetVisible(true);
	}
	View = SNew(SSwfView).Library(Library).Root(Root);
	View->SetTint(CEInterface::GetHudColor());
	View->SetOutline(CEInterface::GetHudShadow());
	View->SetVisibility(EVisibility::HitTestInvisible);
	UE_LOG(LogCommonwealth, Log, TEXT("HUD: drawn from Interface/HUDMenu.swf (%d sprites, %d shapes)"), Movie->Sprites.Num(), Movie->Shapes.Num());
	return true;
}

void FCEHud::Anchor()
{
	// The stage is 1280 wide, fit to the screen's height: side groups move out to the edges of a wider screen.
	const float Extra = View->GetExtraWidth() * 0.5f;
	for (const TPair<FString, FVector2f>& Pair : Home)
	{
		if (FSwfNode* Node = Find(*Pair.Key))
		{
			const bool bRight = Pair.Key.StartsWith(TEXT("Right")) || Pair.Key.StartsWith(TEXT("TopRight"));
			Node->SetPosition(Pair.Value + FVector2f(bRight ? Extra : -Extra, 0.f));
		}
	}
}

void FCEHud::UpdateMeters()
{
	// Health (the character's, replicated) and action points (no AP use yet: full). The bar's fill is its inner clip's width.
	auto SetMeter = [this](const TCHAR* Path, float Fraction, const TCHAR* Label)
	{
		if (FSwfNode* Fill = Find(*FString::Printf(TEXT("%s.MeterBar_mc.MeterBarInternal_mc"), Path)))
		{
			const FSwfMatrix& M = Fill->GetTimelineMatrix();
			Fill->SetScale(M.ScaleX() * FMath::Clamp(Fraction, 0.f, 1.f), M.ScaleY());
		}
		if (FSwfNode* Text = Find(*FString::Printf(TEXT("%s.DisplayText_tf"), Path))) Text->SetText(Label);
	};
	const ACECharacter* Body = Owner.IsValid() ? Cast<ACECharacter>(Owner->GetPawn()) : nullptr;
	const float Health = Body && Body->GetHealthMax() > 0.f ? Body->GetHealth() / Body->GetHealthMax() : 1.f;
	const float Action = Body && Body->GetActionPoints() >= 0.f && Body->GetActionPointsMax() > 0.f ? Body->GetActionPoints() / Body->GetActionPointsMax() : 1.f;
	SetMeter(TEXT("LeftMeters_mc.HPMeter_mc"), Health, TEXT("HP"));
	SetMeter(TEXT("RightMeters_mc.ActionPointMeter_mc"), Action, TEXT("AP"));
	// What the movie's meters keep for scripts (MeterBarWidget.Percent, 0-1): widgets read it (iHUD's low health).
	if (Widgets)
	{
		Widgets->SetHudNumber(TEXT("LeftMeters_mc.HPMeter_mc.MeterBar_mc"), TEXT("Percent"), FMath::Clamp(Health, 0.f, 1.f));
		Widgets->SetHudNumber(TEXT("RightMeters_mc.ActionPointMeter_mc.MeterBar_mc"), TEXT("Percent"), FMath::Clamp(Action, 0.f, 1.f));
	}
	// Radiation: the HP bar's red end (the game's RadsBar_mc, where the movie has one) over the health it took.
	if (FSwfNode* RadBar = Find(TEXT("LeftMeters_mc.HPMeter_mc.RadsBar_mc")))
	{
		const float Taken = Body ? FMath::Clamp(Body->GetRads() / 1000.f, 0.f, 1.f) : 0.f;
		RadBar->SetVisible(Taken > 0.f);
		// (The movie's script would tint it red and grow it from the bar's right end: the same meter as the HP fill.)
		const FSwfMatrix& M = RadBar->GetTimelineMatrix();
		const FBox2f Local = RadBar->GetLocalBounds(true);
		const float Right = Local.bIsValid ? Local.Max.X : 0.f;
		RadBar->SetScale(M.ScaleX() * Taken, M.ScaleY());
		RadBar->SetPosition(FVector2f(M.TX + M.ScaleX() * Right * (1.f - Taken), M.TY));
		CEUI::FSwfColorTransform Red;
		Red.Mul = FLinearColor(0.f, 0.f, 0.f, 1.f);
		Red.Add = FLinearColor(0.93f, 0.12f, 0.08f, 0.f);
		RadBar->SetColorTransform(Red);
	}
	// Sneaking: the stealth meter over the compass says how hidden (the server's word on who has noticed them).
	if (FSwfNode* Stealth = Find(TEXT("TopCenterGroup_mc.StealthMeter_mc")))
	{
		const bool bSneaking = Body && Body->IsSneaking() && !Body->IsUsingFurniture();
		Stealth->SetVisible(bSneaking);
		if (bSneaking)
		{
			static const TCHAR* States[4] = { TEXT("HIDDEN"), TEXT("CAUTION"), TEXT("DETECTED"), TEXT("DANGER") };
			const uint8 State = FMath::Min<uint8>(Body->GetStealthState(), 3);
			if (FSwfNode* Text = Stealth->GetChild(TEXT("StealthTextInstance"))) Text->SetText(States[State]);
		}
	}
}

void FCEHud::UpdateCompass(float Bearing)
{
	// The bar spans 304 units: about 75 degrees each side of where the player faces.
	constexpr float HalfWidth = 152.f, HalfAngle = 75.f;
	for (const TPair<TWeakPtr<FSwfNode>, float>& Pair : Directions)
	{
		const TSharedPtr<FSwfNode> Marker = Pair.Key.Pin();
		if (!Marker) continue;
		const float Delta = FMath::UnwindDegrees(Pair.Value - Bearing);
		const float X = Delta / HalfAngle * HalfWidth;
		Marker->SetVisible(FMath::Abs(X) <= HalfWidth);
		Marker->SetPosition(FVector2f(X, 0.f));
		// Fade towards the ends as the game's does.
		Marker->SetAlpha(FMath::Clamp(1.25f - FMath::Abs(X) / HalfWidth, 0.f, 1.f));
	}
}

void FCEHud::UpdateCrosshair(bool bActivate)
{
	// The crosshair movie has a clip for every change between states (None_Standard...); hold the settled one.
	const ACECharacter* Body = Owner.IsValid() ? Cast<ACECharacter>(Owner->GetPawn()) : nullptr;
	// Down the sights the game shows none (no clip has that name: all hidden).
	const bool bMenu = Owner->GetCustomMenus() && Owner->GetCustomMenus()->TakesInput();
	const FString State = bMenu ? TEXT("None_None") : bActivate ? TEXT("Activate_Activate") : Body && Body->IsAimingDownSights() ? TEXT("None_None")
		: Body && !Body->GetEquippedWeapon().IsNull() ? TEXT("Standard_Standard") : TEXT("Dot_Dot");
	if (State == CrosshairState) return;
	CrosshairState = State;
	if (FSwfNode* Clips = Find(TEXT("CenterGroup_mc.HUDCrosshair_mc.CrosshairBase_mc.CrosshairClips_mc")))
	{
		for (const TSharedPtr<FSwfNode>& Clip : Clips->GetChildren())
		{
			const bool bThis = Clip->GetName() == State;
			Clip->SetVisible(bThis);
			if (bThis) Clip->GotoFrame(Clip->GetFrameCount() - 1);
		}
	}
	if (FSwfNode* Ticks = Find(TEXT("CenterGroup_mc.HUDCrosshair_mc.CrosshairBase_mc.CrosshairTicks_mc"))) Ticks->SetVisible(false);
}

/** Someone (not the viewer) is in this placed furniture. */
static bool IsFurnitureTaken(const ACEPlayerController* PC, const FFormKey& Reference)
{
	for (TActorIterator<ACECharacter> It(PC->GetWorld()); It; ++It)
	{
		if (*It != PC->GetPawn() && It->GetFurnitureInUse() == Reference) return true;
	}
	return false;
}

bool FCEHud::UpdateRollover()
{
	FSwfNode* Widget = Find(TEXT("CenterGroup_mc.RolloverWidget_mc"));
	ACEPlayerController* PC = Owner.Get();
	if (!Widget || !PC) return false;
	// Under a menu (a workbench, barter, a mod's menu) nothing in the world is looked at.
	if (PC->GetCustomMenus() && PC->GetCustomMenus()->TakesInput())
	{
		Widget->SetVisible(false);
		ShowItemCard(nullptr, FFormKey());
		PC->RolloverWorkbench = FFormKey();
		PC->RolloverPerk = FFormKey();
		return false;
	}
	FVector Eyes;
	FRotator Look;
	PC->GetPlayerViewPoint(Eyes, Look);
	// The game's activation reach (as the server checks it).
	constexpr float Reach = 180.f * 1.4286f;
	FHitResult Hit;
	FCollisionQueryParams Params(TEXT("CEHudRollover"), true, PC->GetPawn());
	FString Name, Verb;
	FFormKey CardItem;
	bool bSteal = false;
	// A settlement's workbench: Workshop, and R) Transfer.
	FFormKey Workbench;
	// What's looked at as a reference (for perks' activate choices).
	FFormKey Looked;
	FString CardError;
	UCEWorldSubsystem* CardWorld = PC->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	const TSharedPtr<const FCEGameData> CardData = CardWorld ? CardWorld->GetGameData(CardError) : nullptr;
	bool bHit = PC->GetWorld()->LineTraceSingleByChannel(Hit, Eyes, Eyes + Look.Vector() * Reach, ECC_Visibility, Params);
	// Characters answer the Pawn channel (their capsules ignore Visibility): one nearer than the wall is what's looked at.
	if (FHitResult PawnHit; PC->GetWorld()->LineTraceSingleByChannel(PawnHit, Eyes, Eyes + Look.Vector() * Reach, ECC_Pawn, Params)
		&& Cast<ACECharacter>(PawnHit.GetActor()) && (!bHit || PawnHit.Distance <= Hit.Distance + 1.f))
	{
		Hit = PawnHit;
		bHit = true;
	}
	// Built things without collision (chairs, lamps) are found by their bounds, as activation finds them.
	UCEWorkshopSubsystem* Workshops = PC->GetWorld()->GetSubsystem<UCEWorkshopSubsystem>();
	const FFormKey BuiltLooked = Workshops ? Workshops->ItemAlong(Eyes, Look.Vector(), Reach, &Hit) : FFormKey();
	if (bHit || !BuiltLooked.IsNull())
	{
		UCEWorldSubsystem* World = PC->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		// The living are talked to, the dead searched.
		if (const ACECharacter* Who = Cast<ACECharacter>(Hit.GetActor()); Who && Who->IsNpc() && Data)
		{
			Name = Who->GetDisplayName(*Data);
			Verb = Who->IsDead() ? Library->Translate(TEXT("$Search")) : FString(TEXT("Talk"));
			Looked = Who->GetActorReference();
		}
		else if (UCEWorkshopSubsystem* Ws = Workshops; Ws && Data && !BuiltLooked.IsNull())
		{
			// Something built: a door opens or closes, furniture is sat in (as the game's own).
			const FFormKey Reference = BuiltLooked;
			Looked = Reference;
			if (const FCEWorkshopItem* Item = Ws->GetItems().Find(Reference))
			{
				const uint32 Type = Ws->TypeOf(Item->Base);
				if (Type == CEData::MakeTag("DOOR") && Ws->IsDoorOpen(Reference).IsSet()) Verb = Ws->IsDoorOpen(Reference).GetValue() ? TEXT("Close") : TEXT("Open");
				else if (Type == CEData::MakeTag("FURN") && CEModCrafting::BenchType(*Data, Item->Base) != CEModCrafting::EBench::None) Verb = Library->Translate(TEXT("$Activate"));
				else if (Type == CEData::MakeTag("FURN") && !IsFurnitureTaken(PC, Reference)) Verb = Library->Translate(TEXT("$Sit"));
				else if (Type == CEData::MakeTag("CONT")) Verb = Library->Translate(TEXT("$Search"));
				else if (Type == CEData::MakeTag("ACTI"))
				{
					Verb = Library->Translate(TEXT("$Activate"));
					FRecordData BaseRecord;
					FString ReadError;
					const FString Own = Data->GetDatabase().Read(Item->Base, BaseRecord, ReadError) ? Data->GetText(BaseRecord, CEData::MakeTag("ATTX")).TrimStartAndEnd() : FString();
					if (!Own.IsEmpty()) Verb = Own;
				}
				if (!Verb.IsEmpty()) Name = CEInterface::WithoutTags(Data->GetDisplayName(Item->Base));
				if (const ACEGameState* State = PC->GetWorld()->GetGameState<ACEGameState>(); State && !Verb.IsEmpty())
				{
					const FString Given = State->GivenNameOf(Reference, Item->Base);
					if (!Given.IsEmpty()) Name = Given;
				}
			}
		}
		else if (const ACECellActor* Cell = Cast<ACECellActor>(Hit.GetActor()); Cell && Data)
		{
			// What E would use there (activation's own resolver: what the crosshair is straight on, else its guesses for
			// things that barely collide), so the prompt names what pressing E does; else what the ray touched.
			const ACECellActor* UsedCell = nullptr;
			const ACECellActor::FActivation Would = ACECellActor::ResolveActivationInWorld(PC->GetWorld(), Hit, Eyes, Look.Vector(), Reach, PC->GetPawn(), &UsedCell);
			if (UsedCell && !Would.Reference.IsNull()) Cell = UsedCell;
			const FFormKey Reference = !Would.Reference.IsNull() ? Would.Reference : Cell->ReferenceAt(Hit);
			Looked = Reference;
			FTransform Unused;
			FFormKey Base;
			uint32 Type = 0;
			if (!Reference.IsNull() && Cell->FindReference(Reference, Unused, &Base, &Type) && !Base.IsNull())
			{
				using CEData::MakeTag;
				// An open door (or case lid) shuts.
				if (Type == MakeTag("DOOR")) Verb = Cell->IsDoorOpen(Reference).Get(false) ? TEXT("Close") : TEXT("Open");
				else if (Type == MakeTag("CONT")) Verb = Library->Translate(TEXT("$Search"));
				else if (Type == MakeTag("FURN") && CEWorld::IsPowerArmorFurniture(*Data, Base)) Verb = TEXT("Enter");
				else if (Type == MakeTag("FURN") && CEModCrafting::BenchType(*Data, Base) != CEModCrafting::EBench::None) Verb = Library->Translate(TEXT("$Activate"));
				else if (Type == MakeTag("FURN") && !IsFurnitureTaken(PC, Reference)) Verb = Library->Translate(TEXT("$Sit"));
				else if (Type == MakeTag("ACTI") || Type == MakeTag("TERM")) Verb = Library->Translate(TEXT("$Activate"));
				else if (Type == MakeTag("WEAP") || Type == MakeTag("ARMO") || Type == MakeTag("ALCH") || Type == MakeTag("AMMO") || Type == MakeTag("MISC")
					|| Type == MakeTag("BOOK") || Type == MakeTag("NOTE") || Type == MakeTag("KEYM")) Verb = TEXT("Take");
				if (!Verb.IsEmpty()) Name = Data->GetDisplayName(Base);
				// An activator with no name has no prompt in the game (Vault 111's gear door: only its console says
				// anything); its editor ID isn't a name.
				if (Type == MakeTag("ACTI"))
				{
					FRecordData BaseRecord;
					FString ReadError;
					if (Data->GetDatabase().Read(Base, BaseRecord, ReadError))
					{
						if (Data->GetText(BaseRecord, MakeTag("FULL")).TrimStartAndEnd().IsEmpty()) Name.Reset();
						// Its own word for it (ATTX: a trap's Disarm, a bell's Ring).
						const FString Own = Data->GetText(BaseRecord, MakeTag("ATTX")).TrimStartAndEnd();
						if (!Own.IsEmpty()) Verb = Own;
					}
				}
				// A script's own word for it (SetActivateTextOverride).
				if (const UCEScriptSubsystem* Said = PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>())
				{
					const FString Over = Said->GetActivateTextOverride(Reference);
					if (!Over.IsEmpty()) { Verb = Over; if (Name.IsEmpty()) Name = Data->GetDisplayName(Base); }
				}
				if (Workshops && Workshops->GetWorkshop(Reference))
				{
					Workbench = Reference;
					const UCEScriptSubsystem* Scripts = PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
					const FString Said = Scripts ? Scripts->GetGameSettingString(TEXT("sWorkshop")) : FString();
					Verb = Said.IsEmpty() ? FString(TEXT("Workshop")) : Said;
					if (Name.IsEmpty()) Name = Verb;
				}
				if (const ACEGameState* State = PC->GetWorld()->GetGameState<ACEGameState>(); State && !Verb.IsEmpty())
				{
					const FString Given = State->GivenNameOf(Reference, Base);
					if (!Given.IsEmpty()) Name = Given;
				}
				if (Verb == TEXT("Take"))
				{
					Name = CEInterface::WithoutTags(Name);
					CardItem = Base;
				}
				// Nothing in it (where the contents are known: the host): said, as the game's rollover does, so an empty
				// mailbox isn't mistaken for one that won't open.
				// (A friend: the host says.)
				if (Type == MakeTag("CONT") && !Name.IsEmpty())
				{
					UCEScriptSubsystem* Scripts = PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
					const ACEPlayerController::FRolloverInfo* Info = PC->HasAuthority() ? nullptr : PC->RolloverInfoFor(Reference);
					if (Scripts && (PC->HasAuthority() ? Scripts->GetReferenceItems(Reference).IsEmpty() : Info && Info->bEmpty))
					{
						const FString Empty = Scripts->GetGameSettingString(TEXT("sEmpty"));
						Name = FString::Printf(TEXT("%s (%s)"), *Name, Empty.IsEmpty() ? TEXT("Empty") : *Empty);
					}
				}
				// Someone else's: Steal (Steal From a container), in red, as the game's.
				const bool bItem = Verb == TEXT("Take");
				if ((bItem || Type == MakeTag("CONT")) && CECrime::IsStealing(PC->GetWorld(), *Data, Reference))
				{
					bSteal = true;
					const UCEScriptSubsystem* Scripts = PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
					const FString Said = Scripts ? Scripts->GetGameSettingString(bItem ? TEXT("sSteal") : TEXT("sStealFrom")) : FString();
					Verb = !Said.IsEmpty() ? Said : bItem ? FString(TEXT("Steal")) : FString(TEXT("Steal From"));
				}
				// Locked (and shut): Unlock with its key in the pack, Pick a lock that can be, else just Locked.
				if (Type == MakeTag("DOOR") || Type == MakeTag("CONT"))
				{
					const UCEScriptSubsystem* Scripts = PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
					UCEScriptSubsystem::FLock Lock = Scripts ? Scripts->GetLock(Reference) : UCEScriptSubsystem::FLock();
					if (const ACEGameState* State = PC->GetWorld()->GetGameState<ACEGameState>(); State && !PC->HasAuthority())
					{
						if (const TOptional<bool> Changed = State->GetLockChange(Reference)) Lock.bLocked = *Changed;
					}
					const ACECharacter* Body = Cast<ACECharacter>(PC->GetPawn());
					if (Lock.bLocked && !Cell->IsDoorOpen(Reference).Get(false))
					{
						auto Say = [&](const TCHAR* Setting, const TCHAR* Fallback)
						{
							const FString Text = Scripts ? Scripts->GetGameSettingString(Setting) : FString();
							return Text.IsEmpty() ? FString(Fallback) : Text;
						};
						const FString Level = Scripts ? Scripts->GetLockLevelName(Lock.Level) : FString();
						if (!Lock.Key.IsNull() && Body && CEWorld::InventoryCount(Body->GetInventory(), Lock.Key) > 0) Verb = Say(TEXT("sUnlock"), TEXT("Unlock"));
						else
						{
							// As the game: Pick, or Locked when it can't be (barred, a terminal's, a key's only).
							Verb = Lock.Level <= 100 ? FString(TEXT("Pick")) : Say(TEXT("sLocked"), TEXT("Locked"));
							if (!Level.IsEmpty()) Name = FString::Printf(TEXT("%s (%s)"), *Name, *Level);
						}
					}
				}
			}
		}
	}
	// Water in reach (nothing else looked at): Drink, under the water activator's own word for it (ATTX: South of the
	// Sea's "Drink Hyper"), and its name, else the water type's, else "Water".
	if ((Name.IsEmpty() || Verb.IsEmpty()) && CardData)
	{
		CEWaterUse::FDrinkable Water;
		if (CEWaterUse::DrinkableAlong(PC->GetWorld(), Eyes, Look.Vector(), Reach, PC->GetPawn(), Water))
		{
			const UCEScriptSubsystem* Scripts = PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			const FString Said = Scripts ? Scripts->GetGameSettingString(TEXT("sHUDDrink")) : FString();
			Verb = Said.IsEmpty() ? FString(TEXT("Drink")) : Said;
			Name.Reset();
			FRecordData BaseRecord;
			FString ReadError;
			if (!Water.Base.IsNull() && CardData->GetDatabase().Read(Water.Base, BaseRecord, ReadError))
			{
				const FString Own = CardData->GetText(BaseRecord, CEData::MakeTag("ATTX")).TrimStartAndEnd();
				if (!Own.IsEmpty()) Verb = Own;
				Name = CEInterface::WithoutTags(CardData->GetText(BaseRecord, CEData::MakeTag("FULL")).TrimStartAndEnd());
				// (Its water type's name otherwise: a trough's "Water".)
				const FFormKey Type = BaseRecord.GetFormKey(CEData::MakeTag("WNAM"));
				FRecordData TypeRecord;
				if (Name.IsEmpty() && !Type.IsNull() && CardData->GetDatabase().Read(Type, TypeRecord, ReadError)) Name = CardData->GetText(TypeRecord, CEData::MakeTag("FULL")).TrimStartAndEnd();
			}
			if (Name.IsEmpty()) Name = TEXT("Water");
		}
	}
	// A named activator that's only a box, aimed into or stood in (Conquest's Camping Supplies while placing).
	if ((Name.IsEmpty() || Verb.IsEmpty()) && CardData)
	{
		FFormKey Box;
		double Best = Reach + 1.0;
		for (TActorIterator<ACECellActor> It(PC->GetWorld()); It; ++It)
		{
			double Distance = 0.0;
			const FFormKey Found = It->ActivatorBoxAlong(Eyes, Look.Vector(), Reach, &Distance);
			if (!Found.IsNull() && Distance < Best) { Best = Distance; Box = Found; }
		}
		const UCEScriptSubsystem* Scripts = PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		FRecordData BaseRecord;
		FString ReadError;
		if (!Box.IsNull() && Scripts && CardData->GetDatabase().Read(Scripts->ReferenceBase(Box), BaseRecord, ReadError))
		{
			Name = CEInterface::WithoutTags(CardData->GetText(BaseRecord, CEData::MakeTag("FULL")).TrimStartAndEnd());
			const FString Own = CardData->GetText(BaseRecord, CEData::MakeTag("ATTX")).TrimStartAndEnd();
			Verb = Own.IsEmpty() ? Library->Translate(TEXT("$Activate")) : Own;
			Looked = Box;
		}
	}
	const bool bShow = !Name.IsEmpty() && !Verb.IsEmpty();
	// A perk's activate choice there (the host's: perks and their conditions are the scripts'), on R.
	FString PerkLabel;
	PC->RolloverPerk = FFormKey();
	PC->RolloverDefaultPerk = FFormKey();
	if (bShow && Workbench.IsNull() && !Looked.IsNull() && PC->IsLocalController())
	{
		// The host's own perks here; a friend's from the host (perks and their conditions are the scripts').
		TArray<UCEScriptSubsystem::FPerkActivateChoice> Choices;
		UCEScriptSubsystem* Scripts = PC->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
		if (PC->HasAuthority()) { if (Scripts) Choices = Scripts->GetPerkActivateChoices(UCEScriptSubsystem::PlayerReference(), Looked); }
		else if (const ACEPlayerController::FRolloverInfo* Info = PC->RolloverInfoFor(Looked))
		{
			for (const FCENetPerkChoice& N : Info->Choices) Choices.Add({ N.Perk.ToKey(), uint16(N.EntryId), N.Label, uint16(N.Flags) });
		}
		{
			for (const UCEScriptSubsystem::FPerkActivateChoice& C : Choices)
			{
				// (Run immediately, as well as the default: no prompt of its own.)
				if ((C.Flags & 1) && !(C.Flags & 2)) continue;
				const FString Label = C.Label.IsEmpty() ? Library->Translate(TEXT("$Activate")) : Library->Translate(C.Label);
				PC->RolloverPerkTarget = Looked;
				if ((C.Flags & 2) && PC->RolloverDefaultPerk.IsNull())
				{
					// Replaces the default: E does it, under its name (a corpse's "Harvest" for "Search").
					PC->RolloverDefaultPerk = C.Perk;
					PC->RolloverDefaultPerkEntry = C.EntryId;
					Verb = Label;
				}
				else if (PC->RolloverPerk.IsNull())
				{
					PC->RolloverPerk = C.Perk;
					PC->RolloverPerkEntry = C.EntryId;
					PerkLabel = Label;
				}
			}
		}
	}
	if (Hit.GetActor() != RolloverLogged.Get() && UE_LOG_ACTIVE(LogCommonwealth, Verbose))
	{
		RolloverLogged = Hit.GetActor();
		UE_LOG(LogCommonwealth, Verbose, TEXT("Rollover: %s -> '%s' '%s'"), Hit.GetActor() ? *Hit.GetActor()->GetName() : TEXT("nothing"), *Name, *Verb);
	}
	Widget->SetVisible(bShow);
	ShowItemCard(CardData.Get(), bShow ? CardItem : FFormKey());
	PC->RolloverWorkbench = bShow ? Workbench : FFormKey();
	if (!bShow) return false;
	// A legendary lying there (one that comes with its legendary mod: a named unique): the star before its name.
	const bool bLegendary = !CardItem.IsNull() && CEInterface::IsLegendary(CardData, CardItem, {});
	const FString Text = Name + TEXT("|") + Verb + (bSteal ? TEXT("|steal") : TEXT("")) + (Workbench.IsNull() ? TEXT("") : TEXT("|bench")) + TEXT("|") + PerkLabel
		+ (bLegendary ? TEXT("|legendary") : TEXT(""));
	if (Text != RolloverText)
	{
		RolloverText = Text;
		const TOptional<FLinearColor> Red = bSteal ? TOptional<FLinearColor>(FLinearColor(0.85f, 0.08f, 0.05f)) : TOptional<FLinearColor>();
		FSwfNode* NameField = Widget->GetChild(TEXT("RolloverName_tf"));
		if (NameField) { NameField->SetAutoSize(true); NameField->SetText(Name); NameField->SetTextColor(Red); }
		if (FSwfNode* Star = Widget->GetChild(TEXT("LegendaryIcon_mc")))
		{
			Star->SetVisible(bLegendary && NameField);
			if (bLegendary && NameField && View)
			{
				// As the widget's script places it: left of the name's first line, a little down.
				const FSwfMatrix& M = NameField->GetTimelineMatrix();
				const float Box = NameField->GetLocalBounds(true).GetSize().X;
				const float Line = View->MeasureText(*NameField);
				const float StarWidth = Star->GetLocalBounds(true).GetSize().X * Star->GetScale().X;
				Star->SetPosition(FVector2f(M.TX + FMath::Max(0.f, (Box - Line) * 0.5f) - StarWidth - 5.f, M.TY + 10.f));
			}
		}
		if (const TSharedPtr<FSwfNode> Hint = RolloverHint.Pin())
		{
			if (FSwfNode* Label = Hint->GetChild(TEXT("textField_tf"))) { Label->SetAutoSize(true); Label->SetText(Verb); Label->SetTextColor(Red); }
			if (const TSharedPtr<FSwfNode> Transfer = TransferHint.Pin())
			{
				// R: the workbench's Transfer, or a perk's choice.
				if (FSwfNode* Label = Transfer->GetChild(TEXT("textField_tf")))
				{
					const FString Said = Library->Translate(TEXT("$TRANSFER"));
					Label->SetText(!PerkLabel.IsEmpty() ? PerkLabel : Said.StartsWith(TEXT("$")) ? FString(TEXT("Transfer")) : Said);
				}
				Transfer->SetVisible(!Workbench.IsNull() || !PerkLabel.IsEmpty());
			}
			LayoutRolloverHint();
		}
	}
	return true;
}

namespace
{
	FString ShortNumber(float Value)
	{
		return FMath::IsNearlyEqual(Value, FMath::RoundToFloat(Value), 0.05f) ? FString::Printf(TEXT("%.0f"), Value) : FString::Printf(TEXT("%.1f"), Value);
	}

	/** The card's lines for an item: its effects or damage or protection, its components, then weight and value. */
	TArray<FString> ItemCardLines(const FCEGameData& Data, const FFormKey& Item)
	{
		using CEData::MakeTag;
		TArray<FString> Lines;
		FItemRecordInfo Info;
		FRecordData Record;
		FString Error;
		if (!CEWorld::ReadItem(Data, Item, Info) || !Data.GetDatabase().Read(Item, Record, Error)) return Lines;
		if (Info.Kind == EItemKind::Weapon && Info.TotalDamage() > 0) Lines.Add(FString::Printf(TEXT("DMG %d"), Info.TotalDamage()));
		if (Info.Kind == EItemKind::Apparel && Info.ArmorRating > 0) Lines.Add(FString::Printf(TEXT("DR %d"), Info.ArmorRating));
		// Food and chems: each effect (EFID) with its strength and how long (EFIT: magnitude, area, duration).
		if (Record.Type == MakeTag("ALCH"))
		{
			TArray<FString> Effects;
			FFormKey Effect;
			for (const FRecordData::FField& Field : Record.Fields)
			{
				const uint8* Bytes = Record.Data.GetData() + Field.Offset;
				if (Field.Tag == MakeTag("EFID") && Field.Size >= 4)
				{
					uint32 Raw = 0;
					FMemory::Memcpy(&Raw, Bytes, 4);
					Effect = Record.ResolveFormId(Raw);
				}
				else if (Field.Tag == MakeTag("EFIT") && Field.Size >= 12 && !Effect.IsNull())
				{
					float Magnitude = 0.f;
					uint32 Duration = 0;
					FMemory::Memcpy(&Magnitude, Bytes, 4);
					FMemory::Memcpy(&Duration, Bytes + 8, 4);
					FString EffectName = CEInterface::WithoutTags(Data.GetDisplayName(Effect));
					FRecordData M;
					// Effects without a name of their own (a script's, a hidden one) aren't listed, as the game's card.
					if (Data.GetDatabase().Read(Effect, M, Error) && !Data.GetText(M, MakeTag("FULL")).IsEmpty())
					{
						FString Line = EffectName;
						if (Magnitude > 0.f) Line += TEXT(" ") + ShortNumber(Magnitude);
						if (Duration > 0) Line += FString::Printf(TEXT(" (%ds)"), Duration);
						Effects.AddUnique(Line);
					}
					Effect = FFormKey();
				}
			}
			Lines.Append(Effects);
		}
		// Junk: what it scraps into (CVPA: component, count), or what scripts made it of (MiscObject.SetMiscComponents).
		TArray<FString> Parts;
		auto AddPart = [&Parts, &Data](const FFormKey& Component, int64 Count)
		{
			const FString Part = CEInterface::WithoutTags(Data.GetDisplayName(Component));
			if (!Part.IsEmpty() && Count > 0) Parts.Add(Count > 1 ? FString::Printf(TEXT("%s x%lld"), *Part, Count) : Part);
		};
		const TSharedRef<const FCERecordEdits> Edits = CEWorld::GetRecordEdits(Data);
		if (const FCERecordEdits::FCounts* Set = Edits->ItemComponents(Item))
		{
			for (const TPair<FFormKey, int32>& C : *Set) AddPart(C.Key, C.Value);
		}
		else
		{
			const TConstArrayView<uint8> Components = Record.Get(MakeTag("CVPA"));
			for (int32 i = 0; i + 8 <= Components.Num(); i += 8)
			{
				uint32 Raw = 0, Count = 0;
				FMemory::Memcpy(&Raw, Components.GetData() + i, 4);
				FMemory::Memcpy(&Count, Components.GetData() + i + 4, 4);
				AddPart(Record.ResolveFormId(Raw), Count);
			}
		}
		if (Parts.Num()) Lines.Add(FString::Join(Parts, TEXT(", ")));
		Lines.Add(FString::Printf(TEXT("WT %s    VAL %d"), *ShortNumber(Info.Weight), Info.Value));
		return Lines;
	}
}

void FCEHud::ShowItemCard(const FCEGameData* Data, const FFormKey& Item)
{
	const int32 Edits = CEWorld::GetRecordEditRevision();
	if (Item == ItemCardShown && Edits == ItemCardEdits) return;
	ItemCardShown = Item;
	ItemCardEdits = Edits;
	FSwfNode* Widget = Find(TEXT("CenterGroup_mc.RolloverWidget_mc"));
	for (const TWeakPtr<FSwfNode>& Was : ItemCardRows)
	{
		// (Only one still there: a script may have taken it out.)
		const TSharedPtr<FSwfNode> Row = Was.Pin();
		if (Widget && Row && Row->GetParent() == Widget) Widget->RemoveChild(Row.Get());
	}
	ItemCardRows.Reset();
	FSwfNode* NameField = Widget ? Widget->GetChild(TEXT("RolloverName_tf")) : nullptr;
	if (!Data || Item.IsNull() || !NameField) return;
	// Lines in the name's own text field style, smaller, under the button hint.
	const TArray<FString> Lines = ItemCardLines(*Data, Item);
	const FVector2f NamePos(NameField->GetTimelineMatrix().TX, NameField->GetTimelineMatrix().TY);
	constexpr float Scale = 0.75f;
	const float Width = NameField->GetLocalBounds(true).GetSize().X;
	for (int32 i = 0; i < Lines.Num(); ++i)
	{
		FSwfNode* Row = Widget->AddChild(FSwfNode::Create(NameField->GetMovieRef(), NameField->GetCharacter()), FString::Printf(TEXT("ItemCard%d"), i));
		if (!Row) break;
		Row->SetScale(Scale, Scale);
		// Centred under the name: the field is centre-aligned, so shrinking it moves its middle; put it back.
		Row->SetPosition(FVector2f(NamePos.X + Width * (1.f - Scale) * 0.5f, 66.f + i * 22.f));
		Row->SetAutoSize(true);
		Row->SetText(Lines[i]);
		Row->SetAlpha(0.9f);
		ItemCardRows.Add(Row->AsShared());
	}
}

void FCEHud::LayoutRolloverHint()
{
	// The game's script lays the bar out: the key, its action beside it, brackets round both, centred under the name.
	// Without it every piece sits at the bar's origin (and the empty brackets look like a second crosshair).
	const TSharedPtr<FSwfNode> Main = RolloverHint.Pin();
	const TSharedPtr<FSwfNode> Transfer = TransferHint.Pin();
	FSwfNode* Bar = Main ? Main->GetParent() : nullptr;
	if (!Bar || !View) return;
	// Each shown hint: its key, its action beside it; the hints side by side, spaced.
	TArray<TPair<FSwfNode*, float>, TInlineAllocator<2>> Shown;
	for (FSwfNode* Hint : { Main.Get(), Transfer && Transfer->GetParent() == Bar ? Transfer.Get() : nullptr })
	{
		FSwfNode* Icon = Hint ? Hint->Find(TEXT("IconHolderInstance.IconAnimInstance.Icon_tf")) : nullptr;
		FSwfNode* Label = Hint ? Hint->GetChild(TEXT("textField_tf")) : nullptr;
		if (!Icon || !Label || (Hint != Main.Get() && !Hint->IsVisible())) continue;
		const float IconWidth = View->MeasureText(*Icon) + 10.f;
		Label->SetPosition(FVector2f(IconWidth, Label->GetTimelineMatrix().TY));
		Shown.Emplace(Hint, IconWidth + View->MeasureText(*Label) + 6.f);
	}
	if (Shown.IsEmpty()) return;
	constexpr float Gap = 24.f;
	float Total = Gap * (Shown.Num() - 1);
	for (const TPair<FSwfNode*, float>& S : Shown) Total += S.Value;
	float X = -Total * 0.5f;
	for (const TPair<FSwfNode*, float>& S : Shown) { S.Key->SetPosition(FVector2f(X, 0.f)); X += S.Value + Gap; }
	if (FSwfNode* L = Bar->GetChild(TEXT("ButtonBracket_Left_mc"))) L->SetPosition(FVector2f(-Total * 0.5f - 14.f, L->GetTimelineMatrix().TY));
	if (FSwfNode* R = Bar->GetChild(TEXT("ButtonBracket_Right_mc"))) R->SetPosition(FVector2f(Total * 0.5f + 6.f, R->GetTimelineMatrix().TY));
}

void FCEHud::UpdateAmmo()
{
	FSwfNode* Ammo = Find(TEXT("RightMeters_mc.AmmoCount_mc"));
	const ACECharacter* Body = Owner.IsValid() ? Cast<ACECharacter>(Owner->GetPawn()) : nullptr;
	UCEWorldSubsystem* World = Owner.IsValid() ? Owner->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	if (!Ammo) return;
	FItemRecordInfo Weapon;
	const bool bRead = Body && Data && !Body->GetEquippedWeapon().IsNull() && CEWorld::ReadItem(*Data, Body->GetEquippedWeapon(), Weapon);
	if (bRead) Body->ApplyEquippedWeaponMods(*Data, Weapon);
	if (!bRead || Weapon.Ammo.IsNull())
	{
		Ammo->SetVisible(false);
		return;
	}
	Ammo->SetVisible(true);
	const int32 Carried = CEWorld::InventoryCount(Body->GetInventory(), Weapon.Ammo);
	// The magazine (not loaded yet: it will fill from what's carried); the rest in reserve.
	const int32 Loaded = Body->GetLoadedRounds();
	const int32 Clip = FMath::Min(Carried, Loaded >= 0 ? Loaded : FMath::Max(1, Weapon.Capacity));
	if (FSwfNode* Field = Ammo->GetChild(TEXT("ClipCount_tf"))) Field->SetText(FString::FromInt(Clip));
	if (FSwfNode* Field = Ammo->GetChild(TEXT("ReserveCount_tf"))) Field->SetText(FString::FromInt(Carried - Clip));
}

void FCEHud::Tick(float DeltaSeconds, bool bShown)
{
	if (!Owner.IsValid() || !Init()) return;
	HudClock += DeltaSeconds;
	if (FeaturedUntil > 0.0 && HudClock >= FeaturedUntil)
	{
		FeaturedUntil = 0.0;
		if (FSwfNode* Boy = Find(TEXT("HUDNotificationsGroup_mc.QuestVaultBoy_mc")))
		{
			Boy->SetVisible(false);
			if (FSwfNode* Holder = Boy->GetChild(TEXT("VaultBoyImageInternal_mc"))) Holder->RemoveAddedChildren();
		}
	}
	UGameViewportClient* Client = Owner->GetWorld() ? Owner->GetWorld()->GetGameViewport() : nullptr;
	if (!bAdded && Client)
	{
		Client->AddViewportWidgetContent(View.ToSharedRef(), 5);
		Viewport = Client;
		bAdded = true;
	}
	const bool bVisible = (bShown || bDialogueMode) && CVarHud.GetValueOnGameThread() != 0 && Owner->GetPawn() != nullptr;
	View->SetVisibility(bVisible ? EVisibility::HitTestInvisible : EVisibility::Collapsed);
	// The colour and outline Settings chose (changed there while playing: from the next frame).
	View->SetTint(CEInterface::GetHudColor());
	View->SetOutline(CEInterface::GetHudShadow());
	// Workshop mode has the bottom of the screen (the build row, its hints): the meters and the compass make way, as
	// the game's HUD does there; notifications stay.
	const bool bWorkshop = Owner->GetWorkshopMode() && Owner->GetWorkshopMode()->IsActive();
	if (bWorkshop != bWorkshopHidden)
	{
		bWorkshopHidden = bWorkshop;
		for (const TCHAR* Group : { TEXT("LeftMeters_mc"), TEXT("RightMeters_mc"), TEXT("BottomCenterGroup_mc.CompassWidget_mc") })
		{
			if (FSwfNode* Node = Find(Group)) Node->SetVisible(!bWorkshop);
		}
	}
	MakeWidgets();
	Widgets->Tick(DeltaSeconds, bVisible && !bDialogueMode);
	if (!bDialogueMode) UpdateNotifications(DeltaSeconds, bVisible);
	if (SubtitleUntil > 0.0 && FPlatformTime::Seconds() > SubtitleUntil)
	{
		SubtitleUntil = 0.0;
		Hide(TEXT("BottomCenterGroup_mc.SubtitleText_mc"));
	}
	if (!bVisible) return;
	Anchor();
	if (bDialogueMode) return;
	UpdateMeters();
	UpdateAmmo();
	// Bearing: 0 north (the game's +Y, Unreal's -Y), 90 east.
	UpdateCompass(FMath::UnwindDegrees(float(Owner->GetControlRotation().Yaw) + 90.f));
	UpdateCrosshair(UpdateRollover());
}

void FCEHud::ShowSubtitle(const FString& Speaker, const FString& Text, float Seconds)
{
	if (!Init()) return;
	FSwfNode* Clip = Find(TEXT("BottomCenterGroup_mc.SubtitleText_mc"));
	if (!Clip) return;
	if (FSwfNode* Line = Find(TEXT("BottomCenterGroup_mc.SubtitleText_mc.SubtitleText_tf"))) Line->SetText(Text);
	if (FSwfNode* Name = Find(TEXT("BottomCenterGroup_mc.SubtitleText_mc.SpeakerName_tf"))) Name->SetText(Speaker);
	Clip->SetVisible(!Text.IsEmpty());
	SubtitleUntil = FPlatformTime::Seconds() + FMath::Max(1.f, Seconds);
}

namespace
{
	/** "root1.A.B.visible" -> ("A.B", "visible"). */
	bool SplitScriptPath(const FString& Path, FString& OutNode, FString& OutProperty)
	{
		FString Rest = Path;
		if (Rest.StartsWith(TEXT("root1."), ESearchCase::IgnoreCase)) Rest.RightChopInline(6);
		else if (Rest.StartsWith(TEXT("root."), ESearchCase::IgnoreCase) || Rest.StartsWith(TEXT("_root."), ESearchCase::IgnoreCase)) Rest = Rest.Mid(Rest.Find(TEXT(".")) + 1);
		return Rest.Split(TEXT("."), &OutNode, &OutProperty, ESearchCase::IgnoreCase, ESearchDir::FromEnd);
	}
}

bool FCEHud::SetScriptValue(const FString& Path, const FString& Value)
{
	FString NodePath, Property;
	if (!Init() || !SplitScriptPath(Path, NodePath, Property)) return false;
	FSwfNode* Node = Find(*NodePath);
	if (!Node) return false;
	if (Property.Equals(TEXT("visible"), ESearchCase::IgnoreCase) || Property.Equals(TEXT("_visible"), ESearchCase::IgnoreCase))
	{
		const bool bShow = Value.ToBool() || FCString::Atof(*Value) != 0.f;
		if (bShow && Unfilled.Contains(Node))
		{
			UE_LOG(LogCommonwealth, Verbose, TEXT("HUD: %s stays hidden (nothing to show in it)"), *NodePath);
			return true;
		}
		Node->SetVisible(bShow);
		return true;
	}
	if (Property.Equals(TEXT("alpha"), ESearchCase::IgnoreCase) || Property.Equals(TEXT("_alpha"), ESearchCase::IgnoreCase))
	{
		// AS2's _alpha is 0-100; AS3's alpha 0-1.
		const float A = FCString::Atof(*Value);
		Node->SetAlpha(FMath::Clamp(Property[0] == '_' ? A / 100.f : A, 0.f, 1.f));
		return true;
	}
	if (Property.Equals(TEXT("text"), ESearchCase::IgnoreCase) || Property.Equals(TEXT("htmlText"), ESearchCase::IgnoreCase))
	{
		Node->SetText(Value, Property.Equals(TEXT("htmlText"), ESearchCase::IgnoreCase));
		return true;
	}
	return false;
}

TOptional<FString> FCEHud::GetScriptValue(const FString& Path)
{
	FString NodePath, Property;
	if (!Init() || !SplitScriptPath(Path, NodePath, Property)) return {};
	FSwfNode* Node = Find(*NodePath);
	if (!Node) return {};
	if (Property.Equals(TEXT("visible"), ESearchCase::IgnoreCase) || Property.Equals(TEXT("_visible"), ESearchCase::IgnoreCase)) return FString(Node->IsVisible() ? TEXT("true") : TEXT("false"));
	if (Property.Equals(TEXT("alpha"), ESearchCase::IgnoreCase)) return FString::SanitizeFloat(Node->GetAlpha());
	if (Property.Equals(TEXT("_alpha"), ESearchCase::IgnoreCase)) return FString::SanitizeFloat(Node->GetAlpha() * 100.f);
	return {};
}

void FCEHud::SetDialogueMode(bool bOn, const FVector2f& Offset)
{
	if (!Init()) return;
	FSwfNode* Group = Find(TEXT("BottomCenterGroup_mc"));
	FSwfNode* Clip = Find(TEXT("BottomCenterGroup_mc.SubtitleText_mc"));
	if (bOn && !bDialogueMode)
	{
		if (Clip) SubtitleHome = Clip->GetPosition();
		// Everything else shown is hidden, remembered to show again.
		auto HideOthers = [this](FSwfNode* Parent, FSwfNode* Keep)
		{
			if (!Parent) return;
			for (const TSharedPtr<FSwfNode>& Child : Parent->GetChildren())
			{
				if (!Child || Child.Get() == Keep || !Child->IsVisible()) continue;
				Child->SetVisible(false);
				DialogueHidden.Add(Child);
			}
		};
		HideOthers(Root.Get(), Group);
		HideOthers(Group, Clip);
	}
	else if (!bOn && bDialogueMode)
	{
		for (const TWeakPtr<FSwfNode>& Was : DialogueHidden) if (const TSharedPtr<FSwfNode> N = Was.Pin()) N->SetVisible(true);
		DialogueHidden.Reset();
	}
	if (Clip && (bOn || bDialogueMode)) Clip->SetPosition(SubtitleHome + (bOn ? Offset : FVector2f::ZeroVector));
	bDialogueMode = bOn;
}

void FCEHud::HideSubtitle()
{
	if (FSwfNode* Clip = Find(TEXT("BottomCenterGroup_mc.SubtitleText_mc"))) Clip->SetVisible(false);
	SubtitleUntil = 0.0;
}

void FCEHud::MakeWidgets()
{
	if (Widgets) return;
	// (HUDFramework's scripts see this HUD's movie as HUDMenu once it's made.)
	Widgets = MakeUnique<FCEHudFramework>(Owner.Get(), [this]() { return Init() ? Root : TSharedPtr<FSwfNode>(); });
}

void FCEHud::PushMessage(const FString& Text)
{
	if (FCEHudFramework::IsWidgetMessage(Text))
	{
		MakeWidgets();
		Widgets->Message(Text);
		return;
	}
	if (Text.IsEmpty()) return;
	// The same line again while it's still waiting adds nothing.
	if (PendingMessages.Num() && PendingMessages.Last() == Text) return;
	if (PendingMessages.Num() >= 32) PendingMessages.RemoveAt(0);
	PendingMessages.Add(Text);
}

void FCEHud::ShowFeatured(const FString& Text, const FString& Swf, float Seconds)
{
	PushMessage(Text);
	if (!Init() || Swf.IsEmpty()) return;
	FSwfNode* Boy = Find(TEXT("HUDNotificationsGroup_mc.QuestVaultBoy_mc"));
	FSwfNode* Holder = Boy ? Boy->GetChild(TEXT("VaultBoyImageInternal_mc")) : nullptr;
	if (!Holder) return;
	FString Path = Swf.Replace(TEXT("\\"), TEXT("/"));
	if (!Path.StartsWith(TEXT("Interface/"), ESearchCase::IgnoreCase)) Path = TEXT("Interface/") + Path;
	const TSharedPtr<const FSwfMovie> Movie = Library->Load(Path);
	if (!Movie)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("HUD: featured movie %s isn't in the game data"), *Path);
		return;
	}
	Holder->RemoveAddedChildren();
	if (FSwfNode* Clip = Holder->AddChild(FSwfNode::Create(Movie, 0), TEXT("Featured"))) Clip->Play();
	Boy->SetVisible(true);
	// The movie plays its few seconds through; the message's own time is a floor.
	FeaturedUntil = HudClock + FMath::Max(Seconds, 5.f);
}

void FCEHud::PushQuest(const FCEQuestNotice& Notice)
{
	if (Notice.bQuiet || Notice.GetKind() == FCEQuestUpdate::EKind::Description) return;
	if (PendingQuests.Num() >= 64) PendingQuests.RemoveAt(0);
	PendingQuests.Add(Notice);
}

void FCEHud::Restack(FSwfNode* Holder, TArray<TWeakPtr<FSwfNode>>& Items, int32 EndFrame, const TCHAR* TextPath)
{
	float Y = 0.f;
	for (int32 i = 0; i < Items.Num(); )
	{
		const TSharedPtr<FSwfNode> Held = Items[i].Pin();
		FSwfNode* Item = Held.Get();
		// Taken out by a script (HUD widgets can): forgotten.
		if (!Item || Item->GetParent() != Holder)
		{
			Items.RemoveAt(i);
			continue;
		}
		// Played to its end: gone.
		if (!Item->IsPlaying() && Item->GetFrame() >= EndFrame)
		{
			Holder->RemoveChild(Item);
			Items.RemoveAt(i);
			continue;
		}
		Item->SetPosition(FVector2f(0.f, Y));
		const FBox2f Bounds = Item->GetLocalBounds(true);
		float Bottom = Bounds.bIsValid ? FMath::Max(Bounds.Max.Y, 20.f) : 28.f;
		// The text's own height: a message longer than its line wraps, and the next one goes below all of it.
		if (FSwfNode* Field = TextPath && View ? Item->Find(TextPath) : nullptr)
		{
			FVector2f End(0.f, View->MeasureTextBottom(*Field));
			for (const FSwfNode* N = Field; N && N != Item; N = N->GetParent()) End = N->GetMatrix().Transform(End);
			Bottom = FMath::Max(Bottom, End.Y);
		}
		Y += Bottom + 2.f;
		++i;
	}
}

void FCEHud::UpdateNotifications(float DeltaSeconds, bool bShown)
{
	FSwfNode* Messages = Find(TEXT("HUDNotificationsGroup_mc.Messages_mc"));
	FSwfNode* Objectives = Find(TEXT("HUDNotificationsGroup_mc.ObjectiveUpdates_mc"));
	FSwfNode* Header = Find(TEXT("HUDNotificationsGroup_mc.QuestUpdates_mc"));
	if (!Messages || !Objectives || !Header) return;
	const TSharedPtr<const FSwfMovie>& Movie = Root->GetMovieRef();
	constexpr int32 MaxMessages = 4, MaxObjectives = 5;

	// The quest header: in, held while its objectives show, out.
	if (HeaderSeconds > 0.f)
	{
		HeaderAge += DeltaSeconds;
		const float Fade = FMath::Min(FMath::Clamp(HeaderAge / 0.25f, 0.f, 1.f), FMath::Clamp((HeaderSeconds - HeaderAge) / 0.5f, 0.f, 1.f));
		Header->SetVisible(true);
		Header->SetAlpha(Fade);
		if (HeaderAge >= HeaderSeconds)
		{
			HeaderSeconds = 0.f;
			HeaderQuest = FFormKey();
			Header->SetVisible(false);
		}
	}

	// Start what's waiting while the HUD is up.
	auto Text = [](FSwfNode* Item, const TCHAR* Path, const FString& Value) { if (FSwfNode* F = Item->Find(Path)) F->SetText(Value); };
	while (bShown && PendingQuests.Num() && ObjectiveItems.Num() < MaxObjectives)
	{
		using EKind = FCEQuestUpdate::EKind;
		const FCEQuestNotice& N = PendingQuests[0];
		const EKind Kind = N.GetKind();
		const bool bHeader = Kind == EKind::Added || Kind == EKind::Completed || Kind == EKind::Failed;
		// A new header waits for the one showing; objectives of another quest wait for it too.
		if (HeaderSeconds > 0.f && (bHeader || N.Quest.ToKey() != HeaderQuest)) break;
		if (bHeader)
		{
			const UCEScriptSubsystem* Scripts = Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>();
			const TCHAR* Setting = Kind == EKind::Added ? TEXT("sQuestAddedText") : Kind == EKind::Completed ? TEXT("sQuestCompletedText") : TEXT("sQuestFailed");
			FString Type = Scripts ? Scripts->GetGameSettingString(Setting) : FString();
			if (Type.IsEmpty()) Type = Kind == EKind::Added ? TEXT("Quest added") : Kind == EKind::Completed ? TEXT("Quest completed") : TEXT("Quest failed");
			Text(Header, TEXT("UpdateType_tf"), Type.ToUpper());
			Text(Header, TEXT("QuestName_tf"), N.QuestName);
			HeaderQuest = N.Quest.ToKey();
			HeaderAge = 0.f;
			HeaderSeconds = 5.f;
		}
		if (N.ObjectiveIndex != INDEX_NONE && !N.Objective.IsEmpty())
		{
			if (FSwfNode* Item = Objectives->AddChild(FSwfNode::CreateClass(Movie, TEXT("HUDObjectiveItem")), FString::Printf(TEXT("Objective%d"), NextItem++)))
			{
				// To the first frame of its fade in before filling it, so what's filled is what the timeline keeps.
				const int32 End = Item->FindLabel(TEXT("FastFadeOut"));
				Item->GotoLabel(TEXT("FadeIn"));
				Item->PlayTo(End > 0 ? End - 1 : Item->GetFrameCount() - 1);
				Text(Item, TEXT("HUDObjectiveItemInternal_mc.ObjectiveMessage_tf"), N.Objective);
				if (FSwfNode* Icon = Item->Find(TEXT("HUDObjectiveItemInternal_mc.ObjectiveIcons_mc")))
				{
					Icon->GotoLabel(Kind == EKind::ObjectiveCompleted ? TEXT("Completed") : Kind == EKind::ObjectiveFailed ? TEXT("Failed") : TEXT("Added"));
					Icon->Stop();
				}
				ObjectiveItems.Add(Item->AsShared());
			}
		}
		PendingQuests.RemoveAt(0);
	}
	while (bShown && PendingMessages.Num() && MessageItems.Num() < MaxMessages)
	{
		if (FSwfNode* Item = Messages->AddChild(FSwfNode::CreateClass(Movie, TEXT("HUDMessageItem")), FString::Printf(TEXT("Message%d"), NextItem++)))
		{
			Item->GotoLabel(TEXT("FadeIn"));
			Item->PlayTo(Item->GetFrameCount() - 1);
			Text(Item, TEXT("HUDMessageItemInternal_mc.MessageText_tf"), PendingMessages[0]);
			// As the game's script does: the field grows to the wrapped text instead of cutting it at one line.
			if (FSwfNode* F = Item->Find(TEXT("HUDMessageItemInternal_mc.MessageText_tf"))) F->SetAutoSize(true);
			if (FSwfNode* Icon = Item->Find(TEXT("HUDMessageItemInternal_mc.RadioStationIcon_mc"))) Icon->SetVisible(false);
			MessageItems.Add(Item->AsShared());
		}
		PendingMessages.RemoveAt(0);
	}

	// Each item's own timeline plays it in, holds and plays it out; the HUD's view ticks them.
	auto EndOf = [](TArray<TWeakPtr<FSwfNode>>& Items, bool bObjective)
	{
		// (The first still there: the items are all the movie's same class.)
		for (const TWeakPtr<FSwfNode>& Was : Items)
		{
			const TSharedPtr<FSwfNode> First = Was.Pin();
			if (!First) continue;
			const int32 Fast = bObjective ? First->FindLabel(TEXT("FastFadeOut")) : INDEX_NONE;
			return Fast > 0 ? Fast - 1 : First->GetFrameCount() - 1;
		}
		return 0;
	};
	Restack(Messages, MessageItems, EndOf(MessageItems, false), TEXT("HUDMessageItemInternal_mc.MessageText_tf"));
	Restack(Objectives, ObjectiveItems, EndOf(ObjectiveItems, true));
	{
		const float Scale = FMath::Clamp(CVarHudMessageScale.GetValueOnGameThread(), 0.3f, 2.f);
		const FSwfMatrix& M = Messages->GetTimelineMatrix();
		Messages->SetScale(M.ScaleX() * Scale, M.ScaleY() * Scale);
	}
	// Below the header while it shows, else where the header was.
	Objectives->SetPosition(FVector2f(Objectives->GetTimelineMatrix().TX, HeaderSeconds > 0.f ? Objectives->GetTimelineMatrix().TY : Header->GetTimelineMatrix().TY));
}
