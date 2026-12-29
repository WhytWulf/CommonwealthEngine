// SPDX-License-Identifier: MIT
// The container menu (searching a body): the game's own Interface/ContainerMenu.swf, the player's things on the left
// and the container's on the right, driven from here (the server sends what's in the container, CEPlayerContainer.cpp).
#include "CEFrontEnd.h"
#include "CECharacter.h"
#include "CEInterface.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEUI/SwfLibrary.h"
#include "CEUI/SwfView.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SOverlay.h"

using namespace CEUI;

namespace
{
	/** The rows' spacing in the lists (their entries are 18-point lines with a highlight box). */
	constexpr float LootRowHeight = 28.f;

	/** Each side's list (under the movie's Menu_mc), and the entry class it's drawn with. */
	const TCHAR* LootListPath(int32 Side) { return Side == 0 ? TEXT("PlayerInventory_mc.PlayerList_mc") : TEXT("ContainerList_mc"); }
	const TCHAR* LootEntryClass(int32 Side) { return Side == 0 ? TEXT("PlayerListEntry") : TEXT("ContainerListEntry"); }

	/** Bottle caps (Caps001). */
	const FFormKey LootCaps(FName(TEXT("Fallout4.esm")), 0x00000F);

	/** Keys, mouse and wheel for the container menu (the movie view takes no input). */
	class SContainerInput : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SContainerInput) {}
			SLATE_DEFAULT_SLOT(FArguments, Content)
		SLATE_END_ARGS()

		TFunction<bool(const FKeyEvent&)> OnKey;
		TFunction<void(const FVector2D&, bool)> OnPointer;
		TFunction<void(float)> OnWheel;

		void Construct(const FArguments& InArgs) { ChildSlot[InArgs._Content.Widget]; }
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override { return OnKey && OnKey(Event) ? FReply::Handled() : FReply::Unhandled(); }
		virtual FReply OnMouseMove(const FGeometry&, const FPointerEvent& Event) override
		{
			if (OnPointer) OnPointer(Event.GetScreenSpacePosition(), false);
			return FReply::Unhandled();
		}
		virtual FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent& Event) override
		{
			if (OnPointer && Event.GetEffectingButton() == EKeys::LeftMouseButton) OnPointer(Event.GetScreenSpacePosition(), true);
			return FReply::Handled();
		}
		virtual FReply OnMouseWheel(const FGeometry&, const FPointerEvent& Event) override
		{
			if (OnWheel) OnWheel(Event.GetWheelDelta());
			return FReply::Handled();
		}
	};

	TOptional<FLinearColor> LootHighlighted(bool bSelected)
	{
		return bSelected ? TOptional<FLinearColor>(FLinearColor::Black) : TOptional<FLinearColor>();
	}

	/** How many rows a list shows: down to its scroll-down arrow. */
	int32 LootRowsShown(FSwfNode* List)
	{
		const FSwfNode* Down = List ? List->GetChild(TEXT("ScrollDown")) : nullptr;
		return Down ? FMath::Clamp(FMath::FloorToInt32((Down->GetTimelineMatrix().TY - 4.f) / LootRowHeight), 4, 14) : 8;
	}
}

void FCEFrontEnd::ShowContainer(int32 Id, const FString& Name, const TArray<FCEInventoryItem>& Items, const TArray<FCEFormRef>& Equipped, bool bOwned, const TArray<int32>& Chances, bool bWorkbench)
{
	bLootOwned = bOwned;
	bLootWorkbench = bWorkbench;
	// Pickpocketing: each thing's chance, beside its name.
	LootChances.Reset();
	for (int32 i = 0; i < Items.Num() && i < Chances.Num(); ++i) LootChances.Add(Items[i].Item.ToKey(), Chances[i]);
	if (Id == 0)
	{
		// The server closed it (the player walked off, the body's gone).
		if (Screen == EScreen::Container)
		{
			LootId = 0;
			Hide();
		}
		return;
	}
	const bool bNew = Screen != EScreen::Container || LootId != Id;
	LootId = Id;
	LootName = Name;
	LootItems = Items;
	LootEquipped = Equipped;
	if (bNew)
	{
		LootSide = 1;
		LootScroll[0] = LootScroll[1] = 0;
		LootIndex[0] = LootIndex[1] = 0;
		LootSelected[0] = LootSelected[1] = FFormKey();
		UE_LOG(LogCommonwealth, Log, TEXT("Container menu: %s, %d items"), *Name, Items.Num());
		Show(EScreen::Container);
		return;
	}
	RefreshContainer();
}

TSharedRef<SWidget> FCEFrontEnd::BuildContainer()
{
	LootRevision = -1;
	LootLibrary = CEInterface::GetLibrary(Owner.IsValid() ? Owner->GetGameInstance() : nullptr);
	const TSharedPtr<const FSwfMovie> Menu = LootLibrary ? LootLibrary->Load(TEXT("Interface/ContainerMenu.swf")) : nullptr;
	LootRoot = Menu ? FSwfNode::Create(Menu, 0) : nullptr;
	if (!LootRoot)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Container menu: Interface/ContainerMenu.swf isn't in the game data"));
		LootView.Reset();
		return SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.5f));
	}
	// The menu fades itself in from its script; the parts for pickpocketing, bartering and amounts aren't used here.
	if (FSwfNode* MenuClip = LootRoot->Find(TEXT("FilterHolder_mc.Menu_mc"))) MenuClip->SetAlpha(1.f);
	for (const TCHAR* Unused : { TEXT("FilterHolder_mc.Menu_mc.PickpocketInfo_mc"), TEXT("FilterHolder_mc.Menu_mc.QuantityMenu_mc"),
		TEXT("FilterHolder_mc.Menu_mc.PlayerInventory_mc.PlayerSwitchButton_tf"), TEXT("FilterHolder_mc.Menu_mc.ContainerInventory_mc.ContainerSwitchButton_tf"),
		TEXT("FilterHolder_mc.Menu_mc.PlayerInventory_mc.PlayerListHeader.LeftArrow"), TEXT("FilterHolder_mc.Menu_mc.PlayerInventory_mc.PlayerListHeader.RightArrow"),
		TEXT("FilterHolder_mc.Menu_mc.ContainerInventory_mc.ContainerListHeader.LeftArrow"), TEXT("FilterHolder_mc.Menu_mc.ContainerInventory_mc.ContainerListHeader.RightArrow") })
	{
		if (FSwfNode* Node = LootRoot->Find(Unused)) Node->SetVisible(false);
	}
	LootView = SNew(SSwfView).Library(LootLibrary).Root(LootRoot);
	LootView->SetTint(CEInterface::GetHudColor());
	TSharedRef<SContainerInput> Input = SNew(SContainerInput)
		[
			SNew(SOverlay)
			+ SOverlay::Slot()[ SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.35f)) ]
			+ SOverlay::Slot()[ LootView.ToSharedRef() ]
		];
	Input->OnKey = [this](const FKeyEvent& Event) { return ContainerKey(Event); };
	Input->OnPointer = [this](const FVector2D& At, bool bClick) { ContainerPointer(At, bClick); };
	Input->OnWheel = [this](float Delta) { ContainerMove(Delta > 0.f ? -1 : 1); };
	RefreshContainer();
	return Input;
}

void FCEFrontEnd::RefreshContainer()
{
	if (!LootRoot || !LootView) return;
	ACECharacter* Body = GetBody();
	const TSharedPtr<const FCEGameData> Data = GetData();
	LootRevision = Body ? Body->GetInventoryRevision() : -1;
	FSwfNode* MenuClip = LootRoot->Find(TEXT("FilterHolder_mc.Menu_mc"));
	if (!MenuClip) return;

	// What each side lists: items that can be carried, by name.
	auto Fill = [&](TArray<FPipRow>& Out, const TArray<FCEInventoryItem>& Items, TFunctionRef<bool(const FFormKey&)> IsEquipped, const ACECharacter* Holder)
	{
		Out.Reset();
		for (const FCEInventoryItem& Entry : Items)
		{
			const FFormKey Key = Entry.Item.ToKey();
			const FItemRecordInfo* Record = Entry.Count > 0 ? ItemInfo(Key) : nullptr;
			if (!Record || Record->bNonPlayable) continue;
			// (Named with its mods on: the holder's, where we know them; else its default ones.)
			FString Name = Holder ? Holder->DisplayNameOf(Key) : Data ? CEWorld::InstanceName(*Data, Key) : FString();
			if (Name.IsEmpty() && Data) Name = Data->GetDisplayName(Key);
			if (Name.IsEmpty()) Name = Key.ToString();
			Out.Add({ Key, Name, Entry.Count, IsEquipped(Key) });
		}
		Out.Sort([](const FPipRow& A, const FPipRow& B) { return A.Name < B.Name; });
	};
	static const TArray<FCEInventoryItem> Nothing;
	Fill(LootRows[0], Body ? Body->GetInventory() : Nothing, [Body](const FFormKey& Key) { return Body && Body->IsEquipped(Key); }, Body);
	Fill(LootRows[1], LootItems, [this](const FFormKey& Key) { return LootEquipped.Contains(FCEFormRef(Key)); }, Owner.IsValid() ? Owner->GetOpenedBody() : nullptr);
	// Emptied: over to the other side (as the game moves the cursor once the last thing is taken).
	if (LootRows[LootSide].IsEmpty() && LootRows[1 - LootSide].Num()) LootSide = 1 - LootSide;

	for (int32 Side = 0; Side < 2; ++Side)
	{
		TArray<FPipRow>& SideRows = LootRows[Side];
		int32 Selected = SideRows.IndexOfByPredicate([this, Side](const FPipRow& R) { return R.Item == LootSelected[Side]; });
		if (Selected == INDEX_NONE)
		{
			// The one that was there went across: the row now in its place.
			Selected = SideRows.Num() ? FMath::Clamp(LootIndex[Side], 0, SideRows.Num() - 1) : INDEX_NONE;
			LootSelected[Side] = SideRows.Num() ? SideRows[Selected].Item : FFormKey();
		}
		LootIndex[Side] = FMath::Max(Selected, 0);
		FSwfNode* List = MenuClip->Find(LootListPath(Side));
		if (!List) continue;
		const int32 Shown = LootRowsShown(List);
		if (Selected != INDEX_NONE) LootScroll[Side] = FMath::Clamp(LootScroll[Side], FMath::Max(0, Selected - Shown + 1), Selected);
		else LootScroll[Side] = 0;
		List->RemoveAddedChildren();
		for (int32 i = LootScroll[Side]; i < SideRows.Num() && i < LootScroll[Side] + Shown; ++i)
		{
			const FPipRow& R = SideRows[i];
			FSwfNode* Row = List->AddChild(FSwfNode::CreateClass(LootRoot->GetMovieRef(), LootEntryClass(Side)), FString::Printf(TEXT("Row%d"), i));
			if (!Row) break;
			Row->SetPosition(FVector2f(0.f, (i - LootScroll[Side]) * LootRowHeight));
			const bool bSel = Side == LootSide && i == Selected;
			if (FSwfNode* T = Row->GetChild(TEXT("textField")))
			{
				FString Text = R.Count > 1 ? FString::Printf(TEXT("%s (%d)"), *R.Name, R.Count) : R.Name;
				if (const int32* Chance = Side == 1 ? LootChances.Find(R.Item) : nullptr) Text += FString::Printf(TEXT("  [%d%%]"), *Chance);
				T->SetText(Text);
				T->SetTextColor(LootHighlighted(bSel));
			}
			if (FSwfNode* B = Row->GetChild(TEXT("border"))) { B->SetVisible(bSel); B->SetAlpha(1.f); }
			if (FSwfNode* Eq = Row->Find(TEXT("LeftIcon_mc.EquipIcon_mc")))
			{
				Eq->SetVisible(R.bEquipped);
				if (bSel)
				{
					FSwfColorTransform Dark;
					Dark.Mul = FLinearColor(0.f, 0.f, 0.f, 1.f);
					Eq->SetColorTransform(Dark);
				}
			}
			for (const TCHAR* Icon : { TEXT("LeftIcon_mc.BarterIcon_mc"), TEXT("LeftIcon_mc.BestIcon_mc"), TEXT("FavoriteIcon_mc"), TEXT("LegendaryIcon_mc"), TEXT("TaggedForSearchIcon_mc") })
			{
				if (FSwfNode* N = Row->Find(Icon)) N->SetVisible(false);
			}
			// A legendary's star (the entry's isLegendary): its holder's mods on it (a corpse's, the player's), else its own.
			if (FSwfNode* Star = Row->Find(TEXT("LegendaryIcon_mc")); Star && Data)
			{
				const ACECharacter* Holder = Side == 0 ? Body : Owner.IsValid() ? Owner->GetOpenedBody() : nullptr;
				if (CEInterface::IsLegendary(Data, R.Item, Holder ? Holder->ItemModsOf(R.Item) : TArray<FFormKey>()))
				{
					Star->SetVisible(true);
					if (bSel)
					{
						FSwfColorTransform Dark;
						Dark.Mul = FLinearColor(0.f, 0.f, 0.f, 1.f);
						Star->SetColorTransform(Dark);
					}
				}
			}
			// The markers follow the name (ItemListEntry.SetEntryText: 10 past its line; search, legendary, favourite).
			if (const FSwfNode* T = Row->GetChild(TEXT("textField")); T && LootView)
			{
				FSwfNode* const Icons[] = { Row->Find(TEXT("TaggedForSearchIcon_mc")), Row->Find(TEXT("LegendaryIcon_mc")), Row->Find(TEXT("FavoriteIcon_mc")) };
				CEInterface::PlaceEntryIcons(*LootView, *T, 10.f, Icons);
			}
		}
		if (FSwfNode* Up = List->GetChild(TEXT("ScrollUp"))) Up->SetVisible(LootScroll[Side] > 0);
		if (FSwfNode* Down = List->GetChild(TEXT("ScrollDown"))) Down->SetVisible(LootScroll[Side] + Shown < SideRows.Num());
	}

	// Headers: whose side is whose.
	if (FSwfNode* Header = MenuClip->Find(TEXT("PlayerInventory_mc.PlayerListHeader.textField"))) Header->SetText(TEXT("$INVENTORY"));
	if (FSwfNode* Header = MenuClip->Find(TEXT("ContainerInventory_mc.ContainerListHeader.textField"))) Header->SetText(LootName);
	// The player's carry weight and caps under their list.
	if (FSwfNode* W = MenuClip->Find(TEXT("PlayerInventory_mc.PlayerWeight_tf")))
	{
		W->SetText(Body ? FString::Printf(TEXT("%.0f/%.0f"), Body->GetCarriedWeight(), Body->GetCarryCapacity()) : FString());
	}
	if (FSwfNode* C = MenuClip->Find(TEXT("PlayerInventory_mc.PlayerCaps_tf"))) C->SetText(FString::FromInt(Body ? CEWorld::InventoryCount(Body->GetInventory(), LootCaps) : 0));

	// The item card for what's picked out.
	const FFormKey Picked = LootSelected[LootSide];
	const FItemRecordInfo* Item = Picked.IsNull() ? nullptr : ItemInfo(Picked);
	if (FSwfNode* Card = MenuClip->GetChild(TEXT("ItemCard_mc")))
	{
		Card->RemoveAddedChildren();
		TArray<TPair<FString, FString>> CardRows;
		if (Item && Data)
		{
			if (Item->Kind == EItemKind::Weapon)
			{
				CardRows.Emplace(TEXT("$dmg"), FString::FromInt(Item->Damage));
				if (Item->Capacity > 0) CardRows.Emplace(TEXT("Capacity"), FString::FromInt(Item->Capacity));
			}
			else if (Item->Kind == EItemKind::Apparel)
			{
				CardRows.Emplace(TEXT("$dr"), FString::FromInt(Item->ArmorRating));
			}
			const bool bWhole = FMath::IsNearlyEqual(Item->Weight, FMath::RoundToFloat(Item->Weight), 0.05f);
			CardRows.Emplace(TEXT("$wt"), bWhole ? FString::Printf(TEXT("%.0f"), Item->Weight) : FString::Printf(TEXT("%.1f"), Item->Weight));
			CardRows.Emplace(TEXT("$val"), FString::FromInt(Item->Value));
		}
		for (int32 i = 0; i < CardRows.Num(); ++i)
		{
			FSwfNode* Entry = Card->AddChild(FSwfNode::CreateClass(LootRoot->GetMovieRef(), TEXT("ItemCard_StandardEntry")), FString::Printf(TEXT("Entry%d"), i));
			if (!Entry) break;
			Entry->SetPosition(FVector2f(0.f, -(CardRows.Num() - i) * 36.f));
			if (FSwfNode* L = Entry->GetChild(TEXT("Label_tf"))) L->SetText(CardRows[i].Key);
			if (FSwfNode* V = Entry->GetChild(TEXT("Value_tf"))) V->SetText(CardRows[i].Value);
			if (FSwfNode* C = Entry->GetChild(TEXT("Comparison_mc"))) C->GotoLabel(TEXT("None"));
		}
	}

	// What the keys do.
	TArray<TPair<FString, FString>> Hints;
	if (Item) Hints.Emplace(TEXT("E"), LootSide == 1 ? (bLootOwned ? TEXT("STEAL") : TEXT("$TAKE")) : TEXT("$STORE"));
	if (LootRows[1].Num()) Hints.Emplace(TEXT("R"), bLootOwned ? TEXT("STEAL ALL") : TEXT("$TAKE ALL"));
	// A settlement workbench (Transfer): the game's Store All Junk.
	if (bLootWorkbench) Hints.Emplace(TEXT("T"), TEXT("$StoreAllJunk"));
	Hints.Emplace(TEXT("TAB"), TEXT("$EXIT"));
	if (FSwfNode* Bar = MenuClip->GetChild(TEXT("ButtonHintBar_mc"))) LayoutHints(*Bar, LootRoot->GetMovieRef(), *LootView, Hints);
}

void FCEFrontEnd::ContainerMove(int32 Delta)
{
	TArray<FPipRow>& SideRows = LootRows[LootSide];
	if (SideRows.IsEmpty()) return;
	const int32 Was = SideRows.IndexOfByPredicate([this](const FPipRow& R) { return R.Item == LootSelected[LootSide]; });
	const int32 At = FMath::Clamp(Was + Delta, 0, SideRows.Num() - 1);
	if (At == Was) return;
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(TEXT("UIMenuFocus"));
	LootSelected[LootSide] = SideRows[At].Item;
	RefreshContainer();
}

void FCEFrontEnd::ContainerTransfer()
{
	const FPipRow* Row = LootRows[LootSide].FindByPredicate([this](const FPipRow& R) { return R.Item == LootSelected[LootSide]; });
	if (!Row || !Owner.IsValid()) return;
	// The whole stack (the game's amount picker isn't shown).
	Owner->ServerTransferItem(FCEFormRef(Row->Item), Row->Count, LootSide == 1);
}

void FCEFrontEnd::ContainerTakeAll()
{
	if (Owner.IsValid() && LootRows[1].Num()) Owner->ServerTakeAll();
}

bool FCEFrontEnd::ContainerKey(const FKeyEvent& Event)
{
	const FKey Key = Event.GetKey();
	if (Key == EKeys::Tab || Key == EKeys::Escape) { Hide(); return true; }
	if (Key == EKeys::W || Key == EKeys::Up) { ContainerMove(-1); return true; }
	if (Key == EKeys::S || Key == EKeys::Down) { ContainerMove(1); return true; }
	if (Key == EKeys::A || Key == EKeys::Left || Key == EKeys::D || Key == EKeys::Right)
	{
		const int32 Side = Key == EKeys::A || Key == EKeys::Left ? 0 : 1;
		if (Side != LootSide && LootRows[Side].Num())
		{
			LootSide = Side;
			if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(TEXT("UIMenuFocus"));
			RefreshContainer();
		}
		return true;
	}
	if (Key == EKeys::E || Key == EKeys::Enter || Key == EKeys::SpaceBar) { ContainerTransfer(); return true; }
	if (Key == EKeys::R) { ContainerTakeAll(); return true; }
	if (Key == EKeys::T && bLootWorkbench && Owner.IsValid()) { Owner->ServerStoreAllJunkInOpened(); return true; }
	return true; // the menu has the keyboard while it's open
}

bool FCEFrontEnd::MenuKey(const FKey& Key)
{
	if (Screen == EScreen::Perks && Key.IsValid()) return PerkChartKey(Key);
	if (Screen == EScreen::PipBoy && Key.IsValid()) return PipKey(FKeyEvent(Key, FModifierKeysState(), 0, false, 0, 0));
	if (Screen != EScreen::Container || !Key.IsValid()) return false;
	return ContainerKey(FKeyEvent(Key, FModifierKeysState(), 0, false, 0, 0));
}

void FCEFrontEnd::ContainerPointer(const FVector2D& Absolute, bool bClick)
{
	if (!LootView || !LootRoot) return;
	FSwfNode* MenuClip = LootRoot->Find(TEXT("FilterHolder_mc.Menu_mc"));
	if (!MenuClip) return;
	const FVector2f Stage = LootView->AbsoluteToStage(Absolute);
	// Rows: hovering picks (and the side it's on), clicking moves it across.
	for (int32 Side = 0; Side < 2; ++Side)
	{
		FSwfNode* List = MenuClip->Find(LootListPath(Side));
		if (!List) continue;
		for (const TSharedPtr<FSwfNode>& Row : List->GetChildren())
		{
			if (!Row->GetName().StartsWith(TEXT("Row")) || !LootView->GetStageBounds(*Row).IsInside(Stage)) continue;
			const int32 Index = FCString::Atoi(*Row->GetName().Mid(3));
			if (!LootRows[Side].IsValidIndex(Index)) return;
			if (LootSide != Side || LootSelected[Side] != LootRows[Side][Index].Item)
			{
				LootSide = Side;
				LootSelected[Side] = LootRows[Side][Index].Item;
				RefreshContainer();
			}
			if (bClick) ContainerTransfer();
			return;
		}
	}
}
