// SPDX-License-Identifier: MIT
// The Pip-Boy: the player's status and inventory, over the view (Tab).
#include "CEFrontEnd.h"
#include "CECharacter.h"
#include "CEPlayerController.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "GameFramework/PlayerState.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	const FLinearColor Phosphor(0.10f, 0.95f, 0.35f);
	const FLinearColor PhosphorDim(0.05f, 0.45f, 0.17f);
	const FLinearColor PipBackground(0.01f, 0.04f, 0.015f, 0.94f);

	FSlateFontInfo PipFont(int32 Size) { return FCoreStyle::GetDefaultFontStyle("Bold", Size); }

	TSharedRef<SWidget> PipText(const FString& Text, int32 Size = 14, const FLinearColor& Color = Phosphor)
	{
		return SNew(STextBlock).Text(FText::FromString(Text)).Font(PipFont(Size)).ColorAndOpacity(Color);
	}

	/** A Pip-Boy button: lit when Selected. */
	TSharedRef<SWidget> PipButton(const FString& Text, int32 Size, TFunction<bool()> Selected, TFunction<void()> OnClick)
	{
		return SNew(SButton)
			.ButtonStyle(FCoreStyle::Get(), "NoBorder")
			.ContentPadding(FMargin(10.f, 3.f))
			.OnClicked_Lambda([OnClick] { OnClick(); return FReply::Handled(); })
			[
				SNew(SBorder)
				.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
				.BorderBackgroundColor_Lambda([Selected] { return Selected() ? FSlateColor(Phosphor) : FSlateColor(FLinearColor::Transparent); })
				.Padding(FMargin(8.f, 2.f))
				[
					SNew(STextBlock).Text(FText::FromString(Text)).Font(PipFont(Size))
					.ColorAndOpacity_Lambda([Selected] { return Selected() ? FSlateColor(FLinearColor(0.f, 0.03f, 0.f)) : FSlateColor(Phosphor); })
				]
			];
	}

	/** INV's categories, in the game's order. */
	struct FCategory { EItemKind Kind; const TCHAR* Name; };
	const FCategory Categories[] = { { EItemKind::Weapon, TEXT("WEAPONS") }, { EItemKind::Apparel, TEXT("APPAREL") }, { EItemKind::Aid, TEXT("AID") },
		{ EItemKind::Misc, TEXT("MISC") }, { EItemKind::Junk, TEXT("JUNK") }, { EItemKind::Ammo, TEXT("AMMO") } };

	EItemKind CategoryOf(EItemKind Kind)
	{
		return Kind == EItemKind::Note || Kind == EItemKind::Key || Kind == EItemKind::Book ? EItemKind::Misc : Kind;
	}

	/** Bottle caps (Caps001): the game's currency. */
	const FFormKey Caps(FName(TEXT("Fallout4.esm")), 0x00000F);

	/** Biped slot names (bit n is slot 30 + n), as the game's apparel shows them. */
	FString SlotNames(uint32 Slots)
	{
		static const TCHAR* Names[] = { TEXT("hair top"), TEXT("hair long"), TEXT("face"), TEXT("body"), TEXT("left hand"), TEXT("right hand"),
			TEXT("torso armour"), TEXT("left arm armour"), TEXT("right arm armour"), TEXT("left leg armour"), TEXT("right leg armour"),
			TEXT("headband"), TEXT("eyes"), TEXT("beard"), TEXT("mouth"), TEXT("neck"), TEXT("ring"), TEXT("scalp") };
		TArray<FString> Out;
		for (int32 i = 0; i < UE_ARRAY_COUNT(Names); ++i) if (Slots & (1u << i)) Out.Add(Names[i]);
		return FString::Join(Out, TEXT(", "));
	}
}

const FItemRecordInfo* FCEFrontEnd::ItemInfo(const FFormKey& Item)
{
	if (const FItemRecordInfo* Found = ItemInfos.Find(Item)) return Found->Kind == EItemKind::None ? nullptr : Found;
	FItemRecordInfo Info;
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Data || !CEWorld::ReadItem(*Data, Item, Info)) Info = FItemRecordInfo();
	const FItemRecordInfo& Added = ItemInfos.Add(Item, Info);
	return Added.Kind == EItemKind::None ? nullptr : &Added;
}

TSharedRef<SWidget> FCEFrontEnd::BuildPipBoy()
{
	PipRevision = -1;
	TSharedRef<SHorizontalBox> Tabs = SNew(SHorizontalBox);
	const TPair<EPipTab, const TCHAR*> TabNames[] = { { EPipTab::Stat, TEXT("STAT") }, { EPipTab::Inv, TEXT("INV") }, { EPipTab::Data, TEXT("DATA") },
		{ EPipTab::Map, TEXT("MAP") }, { EPipTab::Radio, TEXT("RADIO") } };
	for (const TPair<EPipTab, const TCHAR*>& Tab : TabNames)
	{
		const EPipTab Which = Tab.Key;
		Tabs->AddSlot().AutoWidth().Padding(6.f, 0.f)
			[
				PipButton(Tab.Value, 20, [this, Which] { return PipTab == Which; }, [this, Which] { PipTab = Which; PipRevision = -1; RefreshPipBoy(); })
			];
	}
	TSharedRef<SWidget> Out = SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.55f))
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			SNew(SBox).WidthOverride(1080.f).HeightOverride(640.f)
			[
				SNew(SBorder)
				.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
				.BorderBackgroundColor(PipBackground)
				.Padding(FMargin(24.f, 16.f))
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)[ Tabs ]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f)
					[
						SNew(SBox).HeightOverride(2.f)[ SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(PhosphorDim) ]
					]
					+ SVerticalBox::Slot().FillHeight(1.f)[ SAssignNew(PipBody, SVerticalBox) ]
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right)
					[
						PipText(TEXT("Tab / Esc  close"), 11, PhosphorDim)
					]
				]
			]
		];
	RefreshPipBoy();
	return Out;
}

void FCEFrontEnd::RefreshPipBoy()
{
	if (!PipBody) return;
	ACECharacter* Body = GetBody();
	PipRevision = Body ? Body->GetInventoryRevision() : -1;
	PipBody->ClearChildren();
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Body || !Data)
	{
		PipBody->AddSlot().AutoHeight()[ PipText(TEXT("No signal.")) ];
		return;
	}
	auto NameOf = [&](const FFormKey& Item)
	{
		const FString Name = Data->GetDisplayName(Item);
		return Name.IsEmpty() ? Item.ToString() : Name;
	};
	// Totals: weight carried, caps, damage resistance of what's worn.
	float Weight = 0.f;
	int32 Resist = 0;
	for (const FCEInventoryItem& Entry : Body->GetInventory())
	{
		if (const FItemRecordInfo* Info = ItemInfo(Entry.Item.ToKey()))
		{
			Weight += Info->Weight * Entry.Count;
			if (Info->Kind == EItemKind::Apparel && Body->IsEquipped(Entry.Item.ToKey())) Resist += Info->ArmorRating;
		}
	}
	const int32 CapsCount = CEWorld::InventoryCount(Body->GetInventory(), Caps);
	const FString Footer = FString::Printf(TEXT("WEIGHT %.0f/200      CAPS %d      DR %d"), Weight, CapsCount, Resist);

	if (PipTab == EPipTab::Stat)
	{
		const APlayerState* State = Owner.IsValid() ? Owner->GetPlayerState<APlayerState>() : nullptr;
		TSharedRef<SVerticalBox> Lines = SNew(SVerticalBox);
		Lines->AddSlot().AutoHeight().Padding(0.f, 4.f)[ PipText(State ? State->GetPlayerName() : TEXT("Vault Dweller"), 22) ];
		Lines->AddSlot().AutoHeight().Padding(0.f, 2.f)[ PipText(TEXT("LEVEL 1"), 16) ];
		const FFormKey Weapon = Body->GetEquippedWeapon();
		Lines->AddSlot().AutoHeight().Padding(0.f, 12.f, 0.f, 2.f)[ PipText(TEXT("EQUIPPED"), 16, PhosphorDim) ];
		Lines->AddSlot().AutoHeight().Padding(12.f, 2.f)
			[
				PipText(FString::Printf(TEXT("Weapon: %s (%s)"), Weapon.IsNull() ? TEXT("fists") : *NameOf(Weapon), Body->IsWeaponDrawn() ? TEXT("drawn") : TEXT("holstered")))
			];
		for (const FCEFormRef& Worn : Body->GetAppearance().Worn)
		{
			Lines->AddSlot().AutoHeight().Padding(12.f, 2.f)[ PipText(TEXT("Apparel: ") + NameOf(Worn.ToKey())) ];
		}
		Lines->AddSlot().AutoHeight().Padding(0.f, 16.f, 0.f, 2.f)[ PipText(TEXT("S.P.E.C.I.A.L., health and perks are not tracked yet."), 13, PhosphorDim) ];
		PipBody->AddSlot().FillHeight(1.f)[ Lines ];
		PipBody->AddSlot().AutoHeight()[ PipText(Footer, 14) ];
		return;
	}
	if (PipTab != EPipTab::Inv)
	{
		PipBody->AddSlot().FillHeight(1.f).HAlign(HAlign_Center).VAlign(VAlign_Center)[ PipText(TEXT("Not available yet."), 18, PhosphorDim) ];
		return;
	}

	// INV: categories, the category's items, the selected item's stats.
	TSharedRef<SHorizontalBox> CategoryRow = SNew(SHorizontalBox);
	for (const FCategory& Category : Categories)
	{
		const EItemKind Kind = Category.Kind;
		CategoryRow->AddSlot().AutoWidth().Padding(4.f, 0.f)
			[
				PipButton(Category.Name, 14, [this, Kind] { return PipCategory == Kind; }, [this, Kind] { PipCategory = Kind; PipSelected = FFormKey(); RefreshPipBoy(); })
			];
	}
	struct FRow { FFormKey Item; FString Name; int32 Count; bool bEquipped; };
	TArray<FRow> Shown;
	for (const FCEInventoryItem& Entry : Body->GetInventory())
	{
		const FFormKey Item = Entry.Item.ToKey();
		const FItemRecordInfo* Info = ItemInfo(Item);
		if (!Info || CategoryOf(Info->Kind) != PipCategory) continue;
		Shown.Add({ Item, NameOf(Item), Entry.Count, Body->IsEquipped(Item) });
	}
	Shown.Sort([](const FRow& A, const FRow& B) { return A.Name < B.Name; });
	if (!Shown.ContainsByPredicate([&](const FRow& R) { return R.Item == PipSelected; })) PipSelected = Shown.Num() ? Shown[0].Item : FFormKey();

	TSharedRef<SScrollBox> List = SNew(SScrollBox);
	for (const FRow& Row : Shown)
	{
		const FFormKey Item = Row.Item;
		const FString Text = FString::Printf(TEXT("%s %s%s"), Row.bEquipped ? TEXT("■") : TEXT("  "), *Row.Name, Row.Count > 1 ? *FString::Printf(TEXT(" (%d)"), Row.Count) : TEXT(""));
		List->AddSlot()
			[
				PipButton(Text, 15, [this, Item] { return PipSelected == Item; }, [this, Item] { PipSelected = Item; RefreshPipBoy(); })
			];
	}
	if (Shown.IsEmpty()) List->AddSlot()[ PipText(TEXT("Nothing here."), 15, PhosphorDim) ];

	// The selected item: its numbers and what can be done with it.
	TSharedRef<SVerticalBox> Stats = SNew(SVerticalBox);
	auto Stat = [&](const FString& Name, const FString& Value)
	{
		Stats->AddSlot().AutoHeight().Padding(0.f, 2.f)
			[
				SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.03f, 0.18f, 0.07f, 0.8f)).Padding(FMargin(8.f, 3.f))
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1.f)[ PipText(Name, 14) ]
					+ SHorizontalBox::Slot().AutoWidth()[ PipText(Value, 14) ]
				]
			];
	};
	if (const FItemRecordInfo* Info = PipSelected.IsNull() ? nullptr : ItemInfo(PipSelected))
	{
		if (Info->Kind == EItemKind::Weapon)
		{
			Stat(TEXT("Damage"), FString::FromInt(Info->Damage));
			if (!Info->Ammo.IsNull())
			{
				Stat(NameOf(Info->Ammo), FString::FromInt(CEWorld::InventoryCount(Body->GetInventory(), Info->Ammo)));
			}
			Stat(TEXT("Speed"), FString::Printf(TEXT("%.2f"), Info->Speed));
			if (Info->Capacity > 0) Stat(TEXT("Capacity"), FString::FromInt(Info->Capacity));
			if (Info->IsAutomatic()) Stat(TEXT("Automatic"), TEXT("yes"));
		}
		else if (Info->Kind == EItemKind::Apparel)
		{
			Stat(TEXT("Damage resist"), FString::FromInt(Info->ArmorRating));
			const FString Slots = SlotNames(Info->Slots);
			if (!Slots.IsEmpty()) Stat(TEXT("Covers"), Slots);
		}
		Stat(TEXT("Weight"), FString::Printf(TEXT("%.1f"), Info->Weight));
		Stat(TEXT("Value"), FString::FromInt(Info->Value));
		const FFormKey Item = PipSelected;
		TSharedRef<SHorizontalBox> Actions = SNew(SHorizontalBox);
		if (Info->IsEquippable() && !Info->bNonPlayable)
		{
			const bool bEquipped = Body->IsEquipped(Item);
			Actions->AddSlot().AutoWidth().Padding(0.f, 0.f, 8.f, 0.f)
				[
					PipButton(bEquipped ? TEXT("UNEQUIP") : TEXT("EQUIP"), 15, [] { return false; }, [this, Item, bEquipped]
					{
						if (ACECharacter* B = GetBody()) B->ServerEquipItem(FCEFormRef(Item), !bEquipped);
					})
				];
		}
		Actions->AddSlot().AutoWidth()
			[
				PipButton(TEXT("DROP"), 15, [] { return false; }, [this, Item] { if (ACECharacter* B = GetBody()) B->ServerDropItem(FCEFormRef(Item), 1); })
			];
		Stats->AddSlot().AutoHeight().Padding(0.f, 14.f, 0.f, 0.f)[ Actions ];
	}

	PipBody->AddSlot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 0.f, 0.f, 8.f)[ CategoryRow ];
	PipBody->AddSlot().FillHeight(1.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(0.55f).Padding(0.f, 0.f, 16.f, 0.f)[ List ]
			+ SHorizontalBox::Slot().FillWidth(0.45f)[ Stats ]
		];
	PipBody->AddSlot().AutoHeight().Padding(0.f, 6.f, 0.f, 0.f)[ PipText(Footer, 14) ];
}
