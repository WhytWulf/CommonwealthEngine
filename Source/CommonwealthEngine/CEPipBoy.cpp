// SPDX-License-Identifier: MIT
// The Pip-Boy (Tab): the game's own Pip-Boy movies (Interface/PipboyMenu.swf and its pages), driven from here.
#include "CEFrontEnd.h"
#include "CEPipBoyTabs.h"
#include "CEPipItem3D.h"
#include "HAL/IConsoleManager.h"
#include "CEWorld/CEAudio.h"
#include "CECharacter.h"
#include "CEGameState.h"
#include "CEInterface.h"
#include "CEPlayerController.h"
#include "CESettings.h"
#include "CEUI/SwfView.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEExteriorActor.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CECoordinates.h"
#include "CEData/RecordData.h"
#include "CEData/DdsFile.h"
#include "Engine/GameInstance.h"
#include "Engine/Texture2D.h"
#include "Styling/SlateBrush.h"
#include "CommonwealthEngine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerState.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Layout/SScrollBox.h"
#include "CEWorld/CEInputCodes.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SBackgroundBlur.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Engine.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

using namespace CEUI;

static TAutoConsoleVariable<bool> CVarPipItem3D(TEXT("ce.PipBoy.Item3D"), true, TEXT("The Pip-Boy INV page shows the chosen item in 3D."));

namespace
{
	/** INV's categories, in the game's order. */
	struct FCategory { EItemKind Kind; const TCHAR* Name; const TCHAR* BottomLabel; };
	const FCategory Categories[] = {
		{ EItemKind::Weapon, TEXT("$Weapons"), TEXT("InvPage_Weapons") }, { EItemKind::Apparel, TEXT("$Apparel"), TEXT("InvPage_Apparel") },
		{ EItemKind::Aid, TEXT("AID"), TEXT("InvPage_Aid") }, { EItemKind::Misc, TEXT("MISC"), TEXT("InvPage_Misc") },
		{ EItemKind::Junk, TEXT("JUNK"), TEXT("InvPage_Misc") }, { EItemKind::Ammo, TEXT("AMMO"), TEXT("InvPage_Misc") } };

	EItemKind CategoryOf(EItemKind Kind)
	{
		return Kind == EItemKind::Note || Kind == EItemKind::Key || Kind == EItemKind::Book ? EItemKind::Misc : Kind;
	}

	/** Bottle caps (Caps001): the game's currency. */
	const FFormKey Caps(FName(TEXT("Fallout4.esm")), 0x00000F);

	/** Each page: its movie, its name field in the header, its sub pages. */
	struct FPage { const TCHAR* Movie; const TCHAR* Field; TArray<const TCHAR*> SubTabs; };
	const FPage& PageInfo(int32 Tab)
	{
		static const FPage Pages[] = {
			{ TEXT("Interface/Pipboy_StatsPage.swf"), TEXT("STAT_tf"), { TEXT("STATUS"), TEXT("S.P.E.C.I.A.L."), TEXT("PERKS") } },
			{ TEXT("Interface/Pipboy_InvPage.swf"), TEXT("INV_tf"), {} },
			{ TEXT("Interface/Pipboy_DataPage.swf"), TEXT("DATA_tf"), { TEXT("$QUESTS"), TEXT("WORKSHOPS"), TEXT("$STATS") } },
			{ TEXT("Interface/Pipboy_MapPage.swf"), TEXT("MAP_tf"), { TEXT("$World Map"), TEXT("$Local Map") } },
			{ TEXT("Interface/Pipboy_RadioPage.swf"), TEXT("RADIO_tf"), {} } };
		return Pages[FMath::Clamp(Tab, 0, 4)];
	}

	/** List rows on screen at once (the lists are 405 tall, rows 40). */
	constexpr int32 RowsShown = 10;
	constexpr float RowHeight = 40.f;

	/** Keys, mouse and wheel for the Pip-Boy (the movie view itself takes no input). */
	class SPipBoyInput : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SPipBoyInput) {}
			SLATE_DEFAULT_SLOT(FArguments, Content)
		SLATE_END_ARGS()

		TFunction<bool(const FKeyEvent&)> OnKey;
		TFunction<void(const FVector2D&, bool)> OnPointer;
		TFunction<void(float, const FVector2D&)> OnWheel;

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
			if (OnWheel) OnWheel(Event.GetWheelDelta(), Event.GetScreenSpacePosition());
			return FReply::Handled();
		}
	};

	/**
	 * The world map picture in grey, as the Pip-Boy's screen shows it (then tinted like the rest): decoded on the CPU and
	 * averaged down to 2048 or less. Null if its format isn't one decoded here (BC1, BC3, RGBA8, BGRA8).
	 */
	UTexture2D* LoadMonochromeMap(const FCEGameData& Data, const FString& Path)
	{
		TArray64<uint8> Bytes;
		FString Error;
		FDdsImage Image;
		if (!Data.GetVfs().ReadFile(Path, Bytes, Error) || !CEData::ReadDds(MoveTemp(Bytes), Image, Error) || Image.Mips.Num() == 0)
		{
			UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy map: %s: %s"), *Path, *Error);
			return nullptr;
		}
		int32 Mip = 0;
		while (Mip + 1 < Image.Mips.Num() && Image.Mips[Mip].Width > 2048) ++Mip;
		const FDdsImage::FMip& M = Image.Mips[Mip];
		const int32 W = M.Width, H = M.Height;
		const uint8* Src = Image.Data.GetData() + M.Offset;
		TArray<uint8> Grey;
		Grey.SetNumZeroed(W * H);
		auto Luma = [](int32 R, int32 G, int32 B) { return uint8((R * 77 + G * 150 + B * 29) >> 8); };
		if (Image.Format == EDdsFormat::BC1 || Image.Format == EDdsFormat::BC3)
		{
			// The colour block (BC3 has 8 bytes of alpha before it): two 565 end points, 2-bit indices.
			const int32 BlockSize = Image.Format == EDdsFormat::BC1 ? 8 : 16, ColorAt = BlockSize - 8;
			const int32 BW = FMath::Max(1, (W + 3) / 4), BH = FMath::Max(1, (H + 3) / 4);
			if (int64(BW) * BH * BlockSize > M.Size)
			{
				UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy map: %s mip %d (%dx%d) is %lld bytes, short"), *Path, Mip, W, H, M.Size);
				return nullptr;
			}
			for (int32 by = 0; by < BH; ++by)
			{
				for (int32 bx = 0; bx < BW; ++bx)
				{
					const uint8* Block = Src + (int64(by) * BW + bx) * BlockSize + ColorAt;
					const uint16 C0 = Block[0] | (Block[1] << 8), C1 = Block[2] | (Block[3] << 8);
					auto Expand = [](uint16 C, int32& R, int32& G, int32& B) { R = ((C >> 11) & 31) * 255 / 31; G = ((C >> 5) & 63) * 255 / 63; B = (C & 31) * 255 / 31; };
					int32 R0, G0, B0, R1, G1, B1;
					Expand(C0, R0, G0, B0);
					Expand(C1, R1, G1, B1);
					uint8 L[4];
					L[0] = Luma(R0, G0, B0);
					L[1] = Luma(R1, G1, B1);
					if (C0 > C1 || BlockSize == 16) { L[2] = uint8((2 * L[0] + L[1]) / 3); L[3] = uint8((L[0] + 2 * L[1]) / 3); }
					else { L[2] = uint8((L[0] + L[1]) / 2); L[3] = 0; }
					const uint32 Bits = Block[4] | (Block[5] << 8) | (Block[6] << 16) | (uint32(Block[7]) << 24);
					for (int32 p = 0; p < 16; ++p)
					{
						const int32 x = bx * 4 + (p & 3), y = by * 4 + (p >> 2);
						if (x < W && y < H) Grey[y * W + x] = L[(Bits >> (p * 2)) & 3];
					}
				}
			}
		}
		else if (Image.Format == EDdsFormat::RGBA8 || Image.Format == EDdsFormat::BGRA8)
		{
			if (int64(W) * H * 4 > M.Size) return nullptr;
			const bool bBgra = Image.Format == EDdsFormat::BGRA8;
			for (int32 i = 0; i < W * H; ++i)
			{
				const uint8* P = Src + int64(i) * 4;
				Grey[i] = bBgra ? Luma(P[2], P[1], P[0]) : Luma(P[0], P[1], P[2]);
			}
		}
		else
		{
			UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy map: %s is format %d; shown in colour"), *Path, int32(Image.Format));
			return nullptr;
		}
		// Down to 2048 at most (the picture may have no smaller mips), box-averaged; grey in all three channels.
		int32 Step = 1;
		while (FMath::Max(W, H) / Step > 2048) Step *= 2;
		const int32 OW = FMath::Max(1, W / Step), OH = FMath::Max(1, H / Step);
		TArray<FColor> Out;
		Out.SetNumUninitialized(OW * OH);
		for (int32 y = 0; y < OH; ++y)
		{
			for (int32 x = 0; x < OW; ++x)
			{
				uint32 Sum = 0;
				for (int32 sy = 0; sy < Step; ++sy)
				{
					const uint8* Row = Grey.GetData() + int64(y * Step + sy) * W + x * Step;
					for (int32 sx = 0; sx < Step; ++sx) Sum += Row[sx];
				}
				const uint8 V = uint8(Sum / (Step * Step));
				Out[y * OW + x] = FColor(V, V, V, 255);
			}
		}
		UTexture2D* Texture = UTexture2D::CreateTransient(OW, OH, PF_B8G8R8A8);
		if (!Texture) return nullptr;
		Texture->SRGB = true;
		Texture->Filter = TF_Bilinear;
		Texture->AddressX = Texture->AddressY = TA_Clamp;
		void* Mip0 = Texture->GetPlatformData()->Mips[0].BulkData.Lock(LOCK_READ_WRITE);
		FMemory::Memcpy(Mip0, Out.GetData(), Out.Num() * sizeof(FColor));
		Texture->GetPlatformData()->Mips[0].BulkData.Unlock();
		Texture->UpdateResource();
		return Texture;
	}

	TOptional<FLinearColor> Highlighted(bool bSelected)
	{
		return bSelected ? TOptional<FLinearColor>(FLinearColor::Black) : TOptional<FLinearColor>();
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

FCEFrontEnd::FPipLook FCEFrontEnd::PipLook() const
{
	FPipLook Look;
	// The game's: the world blurred behind, the Pip-Boy's own dark screen under the menu.
	Look.Blur = 12.f;
	Look.Black = 0.8f;
	const TSharedPtr<const FCEGameData> Data = GetData();
	UCEScriptSubsystem* Scripts = Owner.IsValid() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Data || !Scripts || !Data->HasF4sePlugin(TEXT("BakaFullscreenPipboy.dll"))) return Look;
	// Baka Fullscreen Pip-Boy: its MCM settings (its defaults, the player's changes).
	const TMap<FString, FString>& Ini = Scripts->McmSettings(TEXT("BakaFullscreenPipboy"));
	auto Num = [&Ini](const TCHAR* Key, float Default) { const FString* V = Ini.Find(FString(Key).ToLower() + TEXT(":pipboy")); return V && !V->IsEmpty() ? FCString::Atof(**V) : Default; };
	auto Flag = [&Num](const TCHAR* Key, bool Default) { return Num(Key, Default ? 1.f : 0.f) != 0.f; };
	if (!Flag(TEXT("bEnable"), true)) return Look;
	const ACECharacter* Body = GetBody();
	const bool bArmoured = Body && Body->IsInPowerArmor();
	if (Flag(TEXT("bPowerArmorOnly"), false) && !bArmoured) return Look;
	Look.bBaka = true;
	Look.Blur = Flag(TEXT("bBackgroundBlur"), true) ? 12.f : 0.f;
	const float Alpha = FMath::Clamp(Num(TEXT("fBackgroundAlpha"), 1.f), 0.f, 1.f);
	const bool bBlack = Flag(TEXT("bBackground"), false), bSmall = Flag(TEXT("bBackgroundSmall"), false);
	Look.Black = bBlack && !bSmall ? Alpha : 0.f;
	Look.BlackBehindMenu = bBlack && bSmall ? Alpha : 0.f;
	Look.Scale = FMath::Clamp(Num(TEXT("fPipboyMenuScale"), 1.f), 0.1f, 2.f);
	Look.Offset = FVector2D(Num(TEXT("fPipboyMenuX"), 0.f), Num(TEXT("fPipboyMenuY"), 0.f));
	Look.BackgroundScale = FMath::Clamp(Num(TEXT("fPipboyBackgroundScale"), 1.f), 0.1f, 2.f);
	Look.BackgroundOffset = FVector2D(Num(TEXT("fPipboyBackgroundX"), 0.f), Num(TEXT("fPipboyBackgroundY"), 0.f));
	// The terminal: Baka's numbers move the game's terminal movie (drawn at the stage's left) to the middle at its
	// defaults (135, 0, x0.92); ours is in the middle already, so they count from those.
	Look.TerminalScale = FMath::Clamp(Num(TEXT("fTerminalMenuScale"), 0.92f) / 0.92f, 0.1f, 2.f);
	Look.TerminalOffset = FVector2D(Num(TEXT("fTerminalMenuX"), 135.f) - 135.f, Num(TEXT("fTerminalMenuY"), 0.f));
	Look.bItemOnScreen = true;
	Look.ItemAt = FVector2D(FMath::Clamp(Num(TEXT("fPipboy3DItemScreenPosX"), 0.68f), 0.f, 1.f), FMath::Clamp(Num(TEXT("fPipboy3DItemScreenPosY"), 0.28f), 0.f, 1.f));
	Look.ItemScale = FMath::Clamp(Num(TEXT("fPipboy3DItemScale"), 0.6f), 0.05f, 3.f);
	Look.bColour = Flag(bArmoured ? TEXT("bUseColorPA") : TEXT("bUseColor"), true);
	return Look;
}

TSharedRef<SWidget> FCEFrontEnd::PipItemWidget(const FPipLook& Look, bool bOnScreen)
{
	PipItemView = SNew(SCEPipItem3D);
	PipItemView->Brush = [this]() { return PipItem3D && PipTab == EPipTab::Inv && !PipReadPanel.IsValid() ? PipItem3D->GetBrush() : nullptr; };
	if (bOnScreen)
	{
		// Baka's: the middle at its fractions of the screen; its scale against the game's own size.
		PipItemView->At = Look.ItemAt;
		PipItemView->Height = 0.5f * Look.ItemScale;
	}
	else
	{
		PipItemView->StageSize = PipRoot ? PipRoot->GetMovie().StageSize : FVector2f(876.f, 700.f);
	}
	PipItemView->bMono = Look.bColour || bPipWristShown || PipWristWanted();
	PipItemView->Tint = PipItemView->bMono ? CEInterface::GetPipBoyColor() : FLinearColor::White;
	return PipItemView.ToSharedRef();
}

void FCEFrontEnd::PipItemTick(float DeltaSeconds)
{
	if (!PipItemView || !Owner.IsValid() || !CVarPipItem3D.GetValueOnGameThread()) return;
	ACECharacter* Body = GetBody();
	const TSharedPtr<const FCEGameData> Data = GetData();
	UCEWorldSubsystem* World = Owner->GetGameInstance() ? Owner->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
	if (!Body || !Data || !Cache) return;
	if (!PipItem3D) PipItem3D = MakeShared<FCEPipItem3D>(Owner->GetGameInstance());
	const FFormKey Item = PipTab == EPipTab::Inv && !PipReadPanel.IsValid() ? PipSelected : FFormKey();
	PipItem3D->SetMono(PipItemView->bMono);
	PipItem3D->Tick(*Data, *Cache, Item, Item.IsNull() ? TArray<FFormKey>() : Body->CraftedModsOf(Item), DeltaSeconds);
}

TSharedRef<SWidget> FCEFrontEnd::PipBackdrop(bool bSmall, float Alpha)
{
	// The full one for the screen's shape (16:10, 16:9, 21:9), as Baka picks it.
	FVector2D Size(1280.0, 720.0);
	if (GEngine && GEngine->GameViewport) GEngine->GameViewport->GetViewportSize(Size);
	const double Aspect = Size.X / FMath::Max(1.0, Size.Y);
	const TCHAR* Name = bSmall ? TEXT("Interface/PipboyBackgroundMenuSmall.swf")
		: Aspect > 2.0 ? TEXT("Interface/PipboyBackgroundMenu21x9.swf") : Aspect < 1.7 ? TEXT("Interface/PipboyBackgroundMenu16x10.swf") : TEXT("Interface/PipboyBackgroundMenu.swf");
	const TSharedPtr<const FSwfMovie> Movie = PipLibrary ? PipLibrary->Load(Name) : nullptr;
	if (!Movie && !bSmall && PipLibrary)
	{
		if (const TSharedPtr<const FSwfMovie> Plain = PipLibrary->Load(TEXT("Interface/PipboyBackgroundMenu.swf"))) return PipBackdropView(Plain, Alpha);
	}
	if (Movie) return PipBackdropView(Movie, Alpha);
	return SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, Alpha));
}

TSharedRef<SWidget> FCEFrontEnd::PipBackdropView(const TSharedPtr<const FSwfMovie>& Movie, float Alpha)
{
	TSharedRef<SSwfView> View = SNew(SSwfView).Library(PipLibrary).Root(FSwfNode::Create(Movie, 0));
	View->SetTint(FLinearColor(0.f, 0.f, 0.f, Alpha));
	return View;
}

float FCEFrontEnd::PipLookUnit() const
{
	// Slate units per pixel of a 1280x720 screen.
	FVector2D Size(1280.0, 720.0);
	if (GEngine && GEngine->GameViewport) GEngine->GameViewport->GetViewportSize(Size);
	const float Dpi = FSlateApplication::IsInitialized() ? FSlateApplication::Get().GetApplicationScale() : 1.f;
	return float(Size.Y / 720.0) / FMath::Max(0.01f, Dpi);
}

TSharedRef<SWidget> FCEFrontEnd::BuildPipBoy()
{
	PipRevision = -1;
	PipPage = nullptr;
	PipLibrary = CEInterface::GetLibrary(Owner.IsValid() ? Owner->GetGameInstance() : nullptr);
	const TSharedPtr<const FSwfMovie> Menu = PipLibrary ? PipLibrary->Load(TEXT("Interface/PipboyMenu.swf")) : nullptr;
	PipRoot = Menu ? FSwfNode::Create(Menu, 0) : nullptr;
	if (!PipRoot)
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Pip-Boy: Interface/PipboyMenu.swf isn't in the game data"));
		PipView.Reset();
		return SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.8f));
	}
	PipView = SNew(SSwfView).Library(PipLibrary).Root(PipRoot);
	const FPipLook Look = PipLook();
	// On the wrist (the game's way, or Baka's Quick-Boy): the menu goes on the Pip-Boy's screen, the world stays in view.
	const bool bWrist = PipWristWanted();
	if (!bWrist) PipWristEnd();
	if (bWrist)
	{
		PipView->SetTint(CEInterface::GetPipBoyColor());
		TSharedRef<SPipBoyInput> WristInput = SNew(SPipBoyInput)[ SAssignNew(PipOverlay, SOverlay) ];
		PipInput = WristInput;
		WristInput->OnKey = [this](const FKeyEvent& Event) { return PipKey(Event); };
		WristInput->OnWheel = [this](float Delta, const FVector2D& At) { PipWheel(Delta, At); };
		PipSetTab(int32(PipTab), PipSubTab[int32(PipTab)]);
		// The item in 3D on the screen with the menu, where the game puts it.
		PipWristBegin(SNew(SOverlay) + SOverlay::Slot()[ PipView.ToSharedRef() ] + SOverlay::Slot()[ PipItemWidget(Look, false) ]);
		return WristInput;
	}
	PipView->SetTint(Look.bColour ? CEInterface::GetPipBoyColor() : FLinearColor::White);
	auto Black = [](float Alpha) { return SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, Alpha)); };
	// The menu where Baka Fullscreen Pip-Boy puts it (its offsets are in a 1280x720 screen's pixels).
	// The INV item in 3D: where Baka says on the screen, else in the menu's frame (moved and scaled with it).
	TSharedRef<SWidget> MenuArea = SNew(SOverlay) + SOverlay::Slot()[ PipView.ToSharedRef() ]
		+ SOverlay::Slot()[ Look.bItemOnScreen ? SNullWidget::NullWidget : PipItemWidget(Look, false) ];
	if (Look.Scale != 1.f || Look.Offset != FVector2D::ZeroVector)
	{
		MenuArea->SetRenderTransformPivot(FVector2D(0.5, 0.5));
		MenuArea->SetRenderTransform(FSlateRenderTransform(FScale2D(Look.Scale), Look.Offset * PipLookUnit()));
	}
	// Baka's backdrop: all over (Black), or the menu's size behind it where its own numbers put it.
	TSharedRef<SWidget> Backdrop = SNullWidget::NullWidget;
	if (Look.BlackBehindMenu > 0.f)
	{
		Backdrop = PipBackdrop(true, Look.BlackBehindMenu);
		Backdrop->SetRenderTransformPivot(FVector2D(0.5, 0.5));
		Backdrop->SetRenderTransform(FSlateRenderTransform(FScale2D(Look.BackgroundScale), Look.BackgroundOffset * PipLookUnit()));
	}
	else if (Look.bBaka && Look.Black > 0.f)
	{
		Backdrop = PipBackdrop(false, Look.Black);
	}
	TSharedRef<SPipBoyInput> Input = SNew(SPipBoyInput)
		[
			SAssignNew(PipOverlay, SOverlay)
			+ SOverlay::Slot()[ Look.Blur > 0.f ? StaticCastSharedRef<SWidget>(SNew(SBackgroundBlur).BlurStrength(Look.Blur)) : SNullWidget::NullWidget ]
			+ SOverlay::Slot()[ !Look.bBaka && Look.Black > 0.f ? StaticCastSharedRef<SWidget>(Black(Look.Black)) : SNullWidget::NullWidget ]
			+ SOverlay::Slot()[ Backdrop ]
			+ SOverlay::Slot()[ MenuArea ]
			+ SOverlay::Slot()[ Look.bItemOnScreen ? PipItemWidget(Look, true) : SNullWidget::NullWidget ]
		];
	UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: %s; blur %.0f, black %.2f (behind the menu %.2f), menu at %s x%.2f, %s"),
		Look.bBaka ? TEXT("Baka Fullscreen Pip-Boy's settings") : TEXT("the game's look"), Look.Blur, Look.Black, Look.BlackBehindMenu,
		*Look.Offset.ToString(), Look.Scale, Look.bColour ? TEXT("Pip-Boy colour") : TEXT("uncoloured"));
	PipInput = Input;
	Input->OnKey = [this](const FKeyEvent& Event) { return PipKey(Event); };
	Input->OnPointer = [this](const FVector2D& At, bool bClick) { PipPointer(At, bClick); };
	Input->OnWheel = [this](float Delta, const FVector2D& At) { PipWheel(Delta, At); };
	PipSetTab(int32(PipTab), PipSubTab[int32(PipTab)]);
	return Input;
}

void FCEFrontEnd::PipSetTab(int32 Tab, int32 SubTab)
{
	if (!PipRoot) return;
	Tab = (Tab + 5) % 5;
	const int32 SubCount = PipSubCount(Tab);
	SubTab = SubCount > 0 ? (SubTab + SubCount) % SubCount : 0;
	const bool bNewPage = !PipPage || int32(PipTab) != Tab;
	if (PipPage && (bNewPage || PipSubTab[Tab] != SubTab))
	{
		const bool bRight = bNewPage ? (Tab == (int32(PipTab) + 1) % 5) : SubTab > PipSubTab[Tab];
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(bRight ? TEXT("UIPipBoyRotaryHorizontalRight") : TEXT("UIPipBoyRotaryHorizontalLeft"));
	}
	PipTab = EPipTab(Tab);
	PipSubTab[Tab] = SubTab;
	PipScroll = 0;
	if (bNewPage)
	{
		PipRoot->RemoveAddedChildren();
		PipPage = nullptr;
		if (const TSharedPtr<const FSwfMovie> Movie = PipLibrary->Load(PageInfo(Tab).Movie))
		{
			// Under the menu's frame (header, bottom bar, hints), as the game loads pages into it.
			const FSwfNode* Menu = PipRoot->GetChild(TEXT("Menu_mc"));
			PipPage = PipRoot->AddChild(FSwfNode::Create(Movie, 0), TEXT("Page"), Menu ? Menu->GetDepth() - 1 : INDEX_NONE);
		}
		static IConsoleVariable* DumpPages = IConsoleManager::Get().RegisterConsoleVariable(TEXT("ce.UI.PipDumpPages"), false,
			TEXT("Log each Pip-Boy page's display tree as it opens (for finding its fields)."));
		if (PipPage && DumpPages->GetBool())
		{
			TArray<FString> Lines;
			PipPage->Describe(Lines, 7);
			UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy page %s:\n%s"), PageInfo(Tab).Movie, *FString::Join(Lines, TEXT("\n")));
		}
		if (PipPage)
		{
			// Placeholders the game's scripts hide or fill.
			for (const TCHAR* Path : { TEXT("ModalFadeRect_mc"), TEXT("ComponentList_mc"), TEXT("ComponentOwnersList_mc"), TEXT("List_mc.border"),
				TEXT("CompanionMessages"), TEXT("MessageHolder_mc"), TEXT("StatusTab_mc.ActiveEffects_HideRect"), TEXT("StatusTab_mc.ActiveEffects_mc"),
				TEXT("PerksTab_mc.List_mc.border"), TEXT("SPECIALTab_mc.List_mc.border") })
			{
				if (FSwfNode* Node = PipPage->Find(Path)) Node->SetVisible(false);
			}
			// Lists' scroll arrows show only when there's more than fits (INV sets its own).
			TArray<FSwfNode*> Stack = { PipPage };
			while (Stack.Num())
			{
				FSwfNode* Node = Stack.Pop();
				if (Node->GetName() == TEXT("ScrollUp") || Node->GetName() == TEXT("ScrollDown")) Node->SetVisible(false);
				for (const TSharedPtr<FSwfNode>& Child : Node->GetChildren()) Stack.Add(Child.Get());
			}
			// The walking Vault Boy on STATUS is a movie of its own (the body, then the head in it).
			if (FSwfNode* Boy = PipPage->Find(TEXT("StatusTab_mc.ConditionBoy_mc")))
			{
				if (FSwfNode* Body = Boy->AddChild(FSwfNode::Create(PipLibrary->Load(TEXT("Interface/Components/ConditionClips/Condition_Body_0.swf")), 0), TEXT("Body")))
				{
					Body->Play();
					if (FSwfNode* Head = Body->GetChild(TEXT("Head_mc")))
					{
						// The head's frames aren't an animation: each is a condition (the game shows frame HeadFlags + 1 and
						// stops there). Played, it flicked through them all; the plain one (frame 1) until conditions are shown.
						if (FSwfNode* Face = Head->AddChild(FSwfNode::Create(PipLibrary->Load(TEXT("Interface/Components/ConditionClips/Condition_Head.swf")), 0), TEXT("Head")))
						{
							Face->GotoFrame(0);
							Face->Stop();
						}
					}
				}
			}
		}
	}
	PipRevision = -1;
	RefreshPipBoy();
}

void FCEFrontEnd::PipSetHints(const TArray<TPair<FString, FString>>& Hints)
{
	FSwfNode* Bar = PipRoot ? PipRoot->Find(TEXT("Menu_mc.ButtonHintBar_mc")) : nullptr;
	if (Bar && PipView) LayoutHints(*Bar, PipRoot->GetMovieRef(), *PipView, Hints);
}

void FCEFrontEnd::LayoutHints(FSwfNode& BarRef, const TSharedPtr<const FSwfMovie>& Movie, SSwfView& View, const TArray<TPair<FString, FString>>& Hints)
{
	FSwfNode* Bar = &BarRef;
	const SSwfView* PipView = &View;
	Bar->RemoveAddedChildren();
	TArray<FSwfNode*> Made;
	TArray<float> Widths;
	float Total = 0.f;
	for (const TPair<FString, FString>& Hint : Hints)
	{
		FSwfNode* Node = Bar->AddChild(FSwfNode::CreateClass(Movie, TEXT("Shared.AS3.BSButtonHint")), Hint.Value);
		if (!Node) continue;
		if (FSwfNode* Second = Node->GetChild(TEXT("SecondaryIconHolderInstance"))) Second->SetVisible(false);
		FSwfNode* Icon = Node->Find(TEXT("IconHolderInstance.IconAnimInstance.Icon_tf"));
		FSwfNode* Text = Node->GetChild(TEXT("textField_tf"));
		if (!Icon || !Text) continue;
		// On a keyboard the game shows the key's name in the text font, e.g. "E)".
		Icon->SetAutoSize(true);
		Text->SetAutoSize(true);
		Icon->SetText(FString::Printf(TEXT("<font face=\"$MAIN_Font_Bold\">%s)</font>"), *Hint.Key), true);
		Text->SetText(Hint.Value);
		// The key, then its action beside it.
		const float IconWidth = PipView->MeasureText(*Icon) + 10.f;
		Text->SetPosition(FVector2f(IconWidth, Text->GetTimelineMatrix().TY));
		const float Width = IconWidth + PipView->MeasureText(*Text) + 6.f;
		Made.Add(Node);
		Widths.Add(Width);
		Total += Width;
	}
	const float Gap = 24.f;
	Total += Gap * FMath::Max(0, Made.Num() - 1);
	float X = -Total * 0.5f;
	for (int32 i = 0; i < Made.Num(); ++i)
	{
		Made[i]->SetPosition(FVector2f(X, 0.f));
		X += Widths[i] + Gap;
	}
	if (FSwfNode* L = Bar->GetChild(TEXT("ButtonBracket_Left_mc"))) { L->SetPosition(FVector2f(-Total * 0.5f - 14.f, L->GetTimelineMatrix().TY)); L->SetVisible(Made.Num() > 0); }
	if (FSwfNode* R = Bar->GetChild(TEXT("ButtonBracket_Right_mc"))) { R->SetPosition(FVector2f(Total * 0.5f + 6.f, R->GetTimelineMatrix().TY)); R->SetVisible(Made.Num() > 0); }
}

void FCEFrontEnd::RefreshPipBoy()
{
	if (!PipRoot || !PipView) return;
	ACECharacter* Body = GetBody();
	const TSharedPtr<const FCEGameData> Data = GetData();
	PipRevision = Body ? Body->GetPipRevision() : -1;
	const int32 Tab = int32(PipTab);
	const FPage& Info = PageInfo(Tab);

	// Header: the five pages, the shown one bracketed, and its sub pages either side of the chosen one.
	if (FSwfNode* Header = PipRoot->Find(TEXT("Menu_mc.Header_mc.PageHeader_mc")))
	{
		if (FSwfNode* Field = Header->GetChild(Info.Field))
		{
			const FBox2f Box = Field->GetLocalBounds();
			const float Width = PipView->MeasureText(*Field);
			const float Center = Field->GetPosition().X + Box.GetCenter().X;
			const float Left = Center - Width * 0.5f - 12.f, Right = Center + Width * 0.5f + 12.f;
			if (FSwfNode* SL = Header->GetChild(TEXT("Selector_Left"))) SL->SetPosition(FVector2f(Left - 9.f, SL->GetTimelineMatrix().TY));
			if (FSwfNode* SR = Header->GetChild(TEXT("Selector_Right"))) SR->SetPosition(FVector2f(Right + 9.f, SR->GetTimelineMatrix().TY));
			// The line along the top runs out from the brackets to the screen's sides.
			if (FSwfNode* LB = Header->GetChild(TEXT("LeftBorder")))
			{
				const FSwfMatrix& M = LB->GetTimelineMatrix();
				const float Unit = FMath::Max(1e-3f, LB->GetLocalBounds(true).GetSize().X);
				LB->SetScale(FMath::Max(0.f, Left - 9.f - M.TX) / Unit, M.ScaleY());
			}
			if (FSwfNode* RB = Header->GetChild(TEXT("RightBorder")))
			{
				const FSwfMatrix& M = RB->GetTimelineMatrix();
				const float Unit = FMath::Max(1e-3f, RB->GetLocalBounds(true).GetSize().X);
				const float From = Right + 9.f;
				RB->SetPosition(FVector2f(From, M.TY));
				RB->SetScale(FMath::Max(0.f, M.TX - From) / Unit, M.ScaleY());
			}
		}
	}
	TArray<FString> SubNames;
	if (PipTab == EPipTab::Inv)
	{
		for (const FCategory& C : Categories) SubNames.Add(C.Name);
	}
	else
	{
		for (const TCHAR* Name : Info.SubTabs) SubNames.Add(Name);
		if (Data) for (const CEPipBoyTabs::FTab* Extra : CEPipBoyTabs::TabsFor(*Data, Tab)) SubNames.Add(Extra->Name);
	}
	if (FSwfNode* Tabs = PipRoot->Find(TEXT("Menu_mc.Header_mc.TabHeader_mc")))
	{
		Tabs->SetVisible(SubNames.Num() > 0);
		// Centred under the page's name.
		if (FSwfNode* Field = PipRoot->Find(*FString::Printf(TEXT("Menu_mc.Header_mc.PageHeader_mc.%s"), Info.Field)))
		{
			Tabs->SetPosition(FVector2f(Field->GetPosition().X + Field->GetLocalBounds().GetCenter().X, Tabs->GetTimelineMatrix().TY));
		}
		const int32 Sub = PipSubTab[Tab];
		// The game's script spaces them by their widths: centred on the chosen one, a gap between each.
		TMap<int32, float> SlotX;
		{
			FSwfNode* Probe = Tabs->Find(TEXT("AlphaHolder.Selected.textField_tf"));
			auto WidthOf = [&](int32 At)
			{
				if (!Probe || !SubNames.IsValidIndex(At)) return 0.f;
				const FString Saved = Probe->GetText();
				Probe->SetText(SubNames[At]);
				const float W = PipView->MeasureText(*Probe);
				Probe->SetText(Saved);
				return W;
			};
			const float Gap = 22.f;
			SlotX.Add(0, 0.f);
			float Right = WidthOf(Sub) * 0.5f, Left = -Right;
			for (int32 k = 1; k <= 2; ++k)
			{
				const float WR = WidthOf(Sub + k), WL = WidthOf(Sub - k);
				SlotX.Add(k, Right + Gap + WR * 0.5f);
				Right += Gap + WR;
				SlotX.Add(-k, Left - Gap - WL * 0.5f);
				Left -= Gap + WL;
			}
		}
		const TPair<const TCHAR*, int32> Slots[] = { { TEXT("LeftTwo"), -2 }, { TEXT("LeftOne"), -1 }, { TEXT("Selected"), 0 }, { TEXT("RightOne"), 1 }, { TEXT("RightTwo"), 2 } };
		for (const TPair<const TCHAR*, int32>& Slot : Slots)
		{
			FSwfNode* Item = Tabs->Find(*FString::Printf(TEXT("AlphaHolder.%s"), Slot.Key));
			if (!Item) continue;
			const int32 At = Sub + Slot.Value;
			Item->SetVisible(SubNames.IsValidIndex(At));
			Item->SetPosition(FVector2f(SlotX[Slot.Value], Item->GetTimelineMatrix().TY));
			Item->SetAlpha(Slot.Value == 0 ? 1.f : FMath::Abs(Slot.Value) == 1 ? 0.5f : 0.25f);
			if (FSwfNode* Text = Item->GetChild(TEXT("textField_tf")); Text && SubNames.IsValidIndex(At))
			{
				Text->SetAutoSize(true);
				Text->SetText(SubNames[At]);
			}
		}
	}
	for (const TCHAR* Trigger : { TEXT("Menu_mc.Header_mc.LeftTriggerButton_mc"), TEXT("Menu_mc.Header_mc.RightTriggerButton_mc") })
	{
		if (FSwfNode* Node = PipRoot->Find(Trigger)) Node->SetVisible(false);
	}

	// Totals for the bottom bar.
	if (FSwfNode* Bottom = PipRoot->Find(TEXT("Menu_mc.BottomBar_mc.Info_mc")))
	{
		const TCHAR* Label = PipTab == EPipTab::Stat ? TEXT("StatsPage") : PipTab == EPipTab::Inv ? Categories[FMath::Clamp(PipSubTab[1], 0, 5)].BottomLabel : TEXT("DataPage");
		Bottom->GotoLabel(Label);
		auto Set = [Bottom](const TCHAR* Name, const FString& Text) { if (FSwfNode* F = Bottom->GetChild(Name)) F->SetText(Text); };
		// Health, level, AP and carry weight are the character's (as the HUD shows them).
		Set(TEXT("HP_tf"), Body ? FString::Printf(TEXT("HP %d/%d"), FMath::CeilToInt(Body->GetHealth()), FMath::RoundToInt(Body->GetHealthMax())) : FString(TEXT("HP 100/100")));
		Set(TEXT("LVL_tf"), FString::Printf(TEXT("LEVEL %d"), Body ? Body->GetProgression().Level : 1));
		Set(TEXT("AP_tf"), Body ? FString::Printf(TEXT("AP %d/%d"), FMath::FloorToInt(Body->GetActionPoints()), FMath::RoundToInt(Body->GetActionPointsMax())) : FString(TEXT("AP 70/70")));
		Set(TEXT("Weight_tf"), Body ? FString::Printf(TEXT("%.0f/%.0f"), Body->GetCarriedWeight(), Body->GetCarryCapacity()) : FString(TEXT("0/200")));
		Set(TEXT("Caps_tf"), FString::FromInt(Body ? CEWorld::InventoryCount(Body->GetInventory(), Caps) : 0));
		const ACEGameState* State = Owner.IsValid() && Owner->GetWorld() ? Owner->GetWorld()->GetGameState<ACEGameState>() : nullptr;
		const float Hour = State ? State->GetGameHour() : 10.f;
		const int32 H = FMath::FloorToInt(Hour) % 24, M = FMath::FloorToInt(FMath::Frac(Hour) * 60.f);
		Set(TEXT("Date_tf"), TEXT("10.23.2287"));
		Set(TEXT("Time_tf"), FString::Printf(TEXT("%d:%02d %s"), H % 12 == 0 ? 12 : H % 12, M, H < 12 ? TEXT("AM") : TEXT("PM")));
		Set(TEXT("Location_tf"), TEXT("Commonwealth"));
		if (FSwfNode* Xp = Bottom->Find(TEXT("XPMeter_mc.Fill_mc"))) Xp->SetScale(0.f, Xp->GetTimelineMatrix().ScaleY());
		for (const TCHAR* Ghost : { TEXT("XPMeter_mc.GhostFill_mc"), TEXT("HPMeter.GhostFill_mc") })
		{
			if (FSwfNode* G = Bottom->Find(Ghost)) G->SetVisible(false);
		}
		if (FSwfNode* DmgDr = Bottom->GetChild(TEXT("DMGDRWidget_mc"))) DmgDr->SetVisible(false);
	}

	PipRows.Reset();
	if (!PipPage)
	{
		PipSetHints({});
		return;
	}
	if (PipTab == EPipTab::Stat)
	{
		const int32 Sub = PipSubTab[0];
		const TCHAR* TabClips[] = { TEXT("StatusTab_mc"), TEXT("SPECIALTab_mc"), TEXT("PerksTab_mc") };
		for (int32 i = 0; i < 3; ++i) if (FSwfNode* Clip = PipPage->GetChild(TabClips[i])) Clip->SetVisible(i == Sub);
		if (FSwfNode* Extra = PipPage->GetChild(TEXT("PipboyTabs"))) Extra->SetVisible(PipExtraTab() != nullptr);
		if (const CEPipBoyTabs::FTab* Extra = PipExtraTab())
		{
			PipRefreshExtraTab(*Extra);
			PipSetHints({});
			return;
		}
		if (FSwfNode* Status = PipPage->GetChild(TEXT("StatusTab_mc")))
		{
			// The name the player chose; alone without one, not the machine's name Unreal gives.
			const APlayerState* PS = Owner.IsValid() ? Owner->GetPlayerState<APlayerState>() : nullptr;
			FString Shown = FCESettings::Get().PlayerName;
			if (Shown.IsEmpty() && PS && Owner->GetNetMode() != NM_Standalone) Shown = PS->GetPlayerName();
			if (FSwfNode* Name = Status->GetChild(TEXT("Name_tf"))) Name->SetText(Shown.IsEmpty() ? FString(TEXT("Vault Dweller")) : Shown);
			for (const TCHAR* Meter : { TEXT("Head_Meter"), TEXT("Torso_Meter"), TEXT("LArm_Meter"), TEXT("RArm_Meter"), TEXT("LLeg_Meter"), TEXT("RLeg_Meter") })
			{
				if (FSwfNode* Ghost = Status->Find(*FString::Printf(TEXT("%s.GhostFill_mc"), Meter))) Ghost->SetVisible(false);
			}
			for (const TCHAR* Clip : { TEXT("DMGWidget_mc"), TEXT("DRWidget_mc") })
			{
				if (FSwfNode* W = Status->GetChild(Clip)) W->SetVisible(false);
			}
		}
		if (FSwfNode* List = PipPage->Find(TEXT("SPECIALTab_mc.List_mc")))
		{
			List->RemoveAddedChildren();
			const TCHAR* Names[] = { TEXT("$STRENGTH"), TEXT("$PERCEPTION"), TEXT("$ENDURANCE"), TEXT("$CHARISMA"), TEXT("$INTELLIGENCE"), TEXT("$AGILITY"), TEXT("$LUCK") };
			const int32 Selected = FMath::Clamp(PipScroll, 0, 6);
			// What the player chose (the S.P.E.C.I.A.L. menu); the host's live in the scripts' actor values (kept in saves).
			int32 Values[7] = { 1, 1, 1, 1, 1, 1, 1 };
			const ACECharacter* Me = GetBody();
			if (Me && Me->GetSpecial().Num() == 7) for (int32 i = 0; i < 7; ++i) Values[i] = Me->GetSpecial()[i];
			else if (const UCEScriptSubsystem* Scripts = Owner->HasAuthority() && Owner->IsLocalController() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr)
			{
				for (int32 i = 0; i < 7; ++i)
				{
					const float V = Scripts->GetActorValue(UCEScriptSubsystem::PlayerReference(), FFormKey(TEXT("Fallout4.esm"), 0x2C2 + i));
					if (V >= 1.f) Values[i] = FMath::RoundToInt(V);
				}
			}
			for (int32 i = 0; i < 7; ++i)
			{
				FSwfNode* Row = List->AddChild(FSwfNode::CreateClass(PipPage->GetMovieRef(), TEXT("SPECIALListEntry")), FString::Printf(TEXT("Row%d"), i));
				if (!Row) break;
				Row->SetPosition(FVector2f(0.f, i * RowHeight));
				if (FSwfNode* T = Row->GetChild(TEXT("textField"))) { T->SetText(Names[i]); T->SetTextColor(Highlighted(i == Selected)); }
				if (FSwfNode* V = Row->GetChild(TEXT("Value_tf"))) { V->SetText(FString::FromInt(Values[i])); V->SetTextColor(Highlighted(i == Selected)); }
				if (FSwfNode* B = Row->GetChild(TEXT("border"))) { B->SetVisible(i == Selected); B->SetAlpha(1.f); }
			}
		}
		PipSetHints({});
		return;
	}
	if (PipTab == EPipTab::Map)
	{
		// What's on it comes from the server (found places, quest targets); drawn again when it answers.
		if (Owner.IsValid()) Owner->ServerRequestMapPins();
		PipRefreshMap();
		PipSetHints({});
		return;
	}
	if (PipTab == EPipTab::Radio)
	{
		PipRefreshRadio();
		PipSetHints({});
		return;
	}
	if (PipTab == EPipTab::Data)
	{
		const TCHAR* TabClips[] = { TEXT("QuestsTab_mc"), TEXT("WorkshopsTab_mc"), TEXT("StatsTab_mc") };
		for (int32 i = 0; i < 3; ++i) if (FSwfNode* Clip = PipPage->GetChild(TabClips[i])) Clip->SetVisible(i == PipSubTab[2]);
		if (FSwfNode* Extra = PipPage->GetChild(TEXT("PipboyTabs"))) Extra->SetVisible(PipExtraTab() != nullptr);
		if (const CEPipBoyTabs::FTab* Extra = PipExtraTab()) PipRefreshExtraTab(*Extra);
		if (PipSubTab[2] == 0) PipRefreshQuests();
		PipSetHints({});
		return;
	}
	if (PipTab != EPipTab::Inv)
	{
		PipSetHints({});
		return;
	}

	// INV: the category's items, the selected one's card, what can be done with it.
	const int32 Sub = FMath::Clamp(PipSubTab[1], 0, int32(UE_ARRAY_COUNT(Categories)) - 1);
	const EItemKind Kind = Categories[Sub].Kind;
	if (Body && Data)
	{
		for (const FCEInventoryItem& Entry : Body->GetInventory())
		{
			const FFormKey Key = Entry.Item.ToKey();
			const FItemRecordInfo* Record = ItemInfo(Key);
			if (!Record || CategoryOf(Record->Kind) != Kind || Record->bNonPlayable) continue;
			FString Name = Body->DisplayNameOf(Key);
			if (Name.IsEmpty()) Name = Data->GetDisplayName(Key);
			if (Name.IsEmpty()) Name = Key.ToString();
			PipRows.Add({ Key, Name, Entry.Count, Body->IsEquipped(Key) });
		}
	}
	PipRows.Sort([](const FPipRow& A, const FPipRow& B) { return A.Name < B.Name; });
	int32 Selected = PipRows.IndexOfByPredicate([this](const FPipRow& R) { return R.Item == PipSelected; });
	if (Selected == INDEX_NONE)
	{
		Selected = PipRows.Num() ? 0 : INDEX_NONE;
		PipSelected = PipRows.Num() ? PipRows[0].Item : FFormKey();
	}
	if (Selected != INDEX_NONE) PipScroll = FMath::Clamp(PipScroll, FMath::Max(0, Selected - RowsShown + 1), Selected);
	if (FSwfNode* List = PipPage->GetChild(TEXT("List_mc")))
	{
		List->RemoveAddedChildren();
		const FUnreadNotes Unread = UnreadNotesSettings();
		for (int32 i = PipScroll; i < PipRows.Num() && i < PipScroll + RowsShown; ++i)
		{
			const FPipRow& R = PipRows[i];
			FSwfNode* Row = List->AddChild(FSwfNode::CreateClass(PipPage->GetMovieRef(), TEXT("InvListEntry")), FString::Printf(TEXT("Row%d"), i));
			if (!Row) break;
			Row->SetPosition(FVector2f(0.f, (i - PipScroll) * RowHeight));
			const bool bSel = i == Selected;
			if (FSwfNode* T = Row->GetChild(TEXT("textField")))
			{
				// Unread Notes: read ones dimmed with its suffix, marked ones bright with theirs.
				const uint8 NoteNow = Unread.bOn ? NoteState(R.Item) : 0;
				const FString Shown = NoteNow == 1 ? R.Name + TEXT(" ") + Unread.Suffix : NoteNow == 2 ? R.Name + TEXT(" ") + Unread.MarkSuffix : R.Name;
				T->SetText(R.Count > 1 ? FString::Printf(TEXT("%s (%d)"), *Shown, R.Count) : Shown);
				T->SetTextColor(Highlighted(bSel));
				if (NoteNow == 1 && !bSel) Row->SetAlpha(Unread.Brightness);
			}
			// The highlight is placed see-through; selecting a row shows it (as the list's script does).
			if (FSwfNode* B = Row->GetChild(TEXT("border"))) { B->SetVisible(bSel); B->SetAlpha(1.f); }
			if (FSwfNode* Eq = Row->GetChild(TEXT("EquipIcon_mc")))
			{
				Eq->SetVisible(R.bEquipped);
				// The marker is drawn dark on the highlight.
				if (bSel)
				{
					FSwfColorTransform Dark;
					Dark.Mul = FLinearColor(0.f, 0.f, 0.f, 1.f);
					Eq->SetColorTransform(Dark);
				}
			}
			for (const TCHAR* Icon : { TEXT("FavIcon_mc"), TEXT("LegendaryIcon_mc"), TEXT("SearchIcon_mc") })
			{
				if (FSwfNode* N = Row->GetChild(Icon)) N->SetVisible(false);
			}
			// A legendary's star (the entry's isLegendary: a legendary mod on it), dark on the highlight.
			if (FSwfNode* Star = Row->GetChild(TEXT("LegendaryIcon_mc")); Star && Body && Data && CEInterface::IsLegendary(Data, R.Item, Body->ItemModsOf(R.Item)))
			{
				Star->SetVisible(true);
				if (bSel)
				{
					FSwfColorTransform Dark;
					Dark.Mul = FLinearColor(0.f, 0.f, 0.f, 1.f);
					Star->SetColorTransform(Dark);
				}
			}
			// A favourite's star (dark on the highlight, as the equipped marker).
			if (FSwfNode* Fav = Row->GetChild(TEXT("FavIcon_mc")); Fav && Body && Body->FavoriteSlotOf(R.Item) != INDEX_NONE)
			{
				Fav->SetVisible(true);
				if (bSel)
				{
					FSwfColorTransform Dark;
					Dark.Mul = FLinearColor(0.f, 0.f, 0.f, 1.f);
					Fav->SetColorTransform(Dark);
				}
			}
			// The markers follow the name (InvListEntry.SetEntryText: 15 past its line; legendary, favourite, search).
			if (const FSwfNode* T = Row->GetChild(TEXT("textField")); T && PipView)
			{
				FSwfNode* const Icons[] = { Row->GetChild(TEXT("LegendaryIcon_mc")), Row->GetChild(TEXT("FavIcon_mc")), Row->GetChild(TEXT("SearchIcon_mc")) };
				CEInterface::PlaceEntryIcons(*PipView, *T, 15.f, Icons);
			}
		}
		if (FSwfNode* Up = List->GetChild(TEXT("ScrollUp"))) Up->SetVisible(PipScroll > 0);
		if (FSwfNode* Down = List->GetChild(TEXT("ScrollDown"))) Down->SetVisible(PipScroll + RowsShown < PipRows.Num());
	}
	if (FSwfNode* Doll = PipPage->GetChild(TEXT("PaperDoll_mc"))) Doll->SetVisible(Kind == EItemKind::Apparel);
	// The item card: label / value rows stacked up from its corner.
	const FItemRecordInfo* Item = PipSelected.IsNull() ? nullptr : ItemInfo(PipSelected);
	if (FSwfNode* Card = PipPage->GetChild(TEXT("ItemCard_mc")))
	{
		Card->RemoveAddedChildren();
		TArray<TPair<FString, FString>> CardRows;
		if (Item && Data && Body)
		{
			if (Item->Kind == EItemKind::Weapon)
			{
				CardRows.Emplace(TEXT("$dmg"), FString::FromInt(Item->Damage));
				if (!Item->Ammo.IsNull()) CardRows.Emplace(CEInterface::WithoutTags(Data->GetDisplayName(Item->Ammo)), FString::FromInt(CEWorld::InventoryCount(Body->GetInventory(), Item->Ammo)));
				// Fire rate: shots in 10 seconds as the game shows it, or a minute's with Fire Rate Shows RPM.
				if (Item->Animation == EWeaponAnimation::Gun)
				{
					FItemRecordInfo Fitted = *Item;
					if (Body->IsEquipped(PipSelected)) Body->ApplyEquippedWeaponMods(*Data, Fitted);
					const double Per = Data->HasF4sePlugin(TEXT("GLXRM_FireRateShowsRPM.dll")) ? 60.0 : 10.0;
					CardRows.Emplace(TEXT("$ROF"), FString::FromInt(FMath::RoundToInt(Per / CEWorld::PlayerShotInterval(Fitted))));
				}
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
			FSwfNode* Entry = Card->AddChild(FSwfNode::CreateClass(PipPage->GetMovieRef(), TEXT("ItemCard_StandardEntry")), FString::Printf(TEXT("Entry%d"), i));
			if (!Entry) break;
			Entry->SetPosition(FVector2f(0.f, -(CardRows.Num() - i) * 36.f));
			if (FSwfNode* L = Entry->GetChild(TEXT("Label_tf"))) L->SetText(CardRows[i].Key);
			if (FSwfNode* V = Entry->GetChild(TEXT("Value_tf"))) V->SetText(CardRows[i].Value);
			if (FSwfNode* C = Entry->GetChild(TEXT("Comparison_mc"))) C->GotoLabel(TEXT("None"));
		}
	}
	TArray<TPair<FString, FString>> Hints;
	if (Item && Item->IsEquippable() && !Item->bNonPlayable) Hints.Emplace(TEXT("E"), Body && Body->IsEquipped(PipSelected) ? TEXT("$UNEQUIP") : TEXT("$EQUIP"));
	if (Item && Item->Kind == EItemKind::Aid && !Item->bNonPlayable) Hints.Emplace(TEXT("E"), TEXT("USE"));
	if (Item && Item->Kind == EItemKind::Book) Hints.Emplace(TEXT("E"), TEXT("$READ"));
	if (Item && Item->Kind == EItemKind::Note) Hints.Emplace(TEXT("E"), TEXT("$PLAY"));
	if (Item) Hints.Emplace(TEXT("R"), TEXT("$DROP"));
	if (Item && !Item->bNonPlayable && (Item->Kind == EItemKind::Weapon || Item->Kind == EItemKind::Apparel || Item->Kind == EItemKind::Aid))
	{
		Hints.Emplace(TEXT("F"), Body && Body->FavoriteSlotOf(PipSelected) != INDEX_NONE ? TEXT("UNFAVORITE") : TEXT("FAVORITE"));
	}
	// Rename Anything: T renames (as on its Inspect screen).
	if (Item && Owner.IsValid() && Owner->CanRenameAnything()) Hints.Emplace(TEXT("T"), TEXT("$RENAME"));
	PipSetHints(Hints);
}

int32 FCEFrontEnd::PipSubCount(int32 Tab) const
{
	if (Tab == 1) return UE_ARRAY_COUNT(Categories);
	const TSharedPtr<const FCEGameData> Data = GetData();
	return PageInfo(Tab).SubTabs.Num() + (Data && (Tab == 0 || Tab == 2) ? CEPipBoyTabs::TabsFor(*Data, Tab).Num() : 0);
}

const CEPipBoyTabs::FTab* FCEFrontEnd::PipExtraTab() const
{
	const int32 Tab = int32(PipTab);
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Data || (Tab != 0 && Tab != 2)) return nullptr;
	const TArray<const CEPipBoyTabs::FTab*> Extra = CEPipBoyTabs::TabsFor(*Data, Tab);
	const int32 At = PipSubTab[Tab] - PageInfo(Tab).SubTabs.Num();
	return Extra.IsValidIndex(At) ? Extra[At] : nullptr;
}

void FCEFrontEnd::PipRefreshExtraTab(const CEPipBoyTabs::FTab& Tab)
{
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!PipPage || !Data) return;
	// The Perks tab's layout: the STAT page's movie laid over the page (its own Perks tab left alone), only that tab showing.
	FSwfNode* Clip = nullptr;
	{
		FSwfNode* Holder = PipPage->GetChild(TEXT("PipboyTabs"));
		if (!Holder)
		{
			if (const TSharedPtr<const FSwfMovie> Stats = PipLibrary->Load(PageInfo(0).Movie)) Holder = PipPage->AddChild(FSwfNode::Create(Stats, 0), TEXT("PipboyTabs"));
			if (Holder)
			{
				for (const TSharedPtr<FSwfNode>& Child : Holder->GetChildren()) Child->SetVisible(Child->GetName() == TEXT("PerksTab_mc"));
				for (const TCHAR* Path : { TEXT("PerksTab_mc.List_mc.border"), TEXT("PerksTab_mc.List_mc.ScrollUp"), TEXT("PerksTab_mc.List_mc.ScrollDown") })
				{
					if (FSwfNode* Node = Holder->Find(Path)) Node->SetVisible(false);
				}
			}
		}
		if (Holder) Holder->SetVisible(true);
		Clip = Holder ? Holder->GetChild(TEXT("PerksTab_mc")) : nullptr;
	}
	if (!Clip) return;
	Clip->SetVisible(true);
	// Values: the host's scripts (actor values and globals live there).
	const UCEScriptSubsystem* Scripts = Owner.IsValid() && Owner->HasAuthority() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	// (A friend: the host sends theirs.)
	const ACEPlayerController* Friend = Owner.Get();
	const TArray<CEPipBoyTabs::FRow> ExtraRows = CEPipBoyTabs::RowsOf(*Data, Tab, [Scripts, Friend](const FFormKey& Form, bool bActorValue)
	{
		if (!Scripts) return Friend ? Friend->PipTabValue(Form, bActorValue) : 0.f;
		return bActorValue ? Scripts->GetActorValue(UCEScriptSubsystem::PlayerReference(), Form) : Scripts->GlobalValue(Form);
	});
	PipExtraRows = ExtraRows.Num();
	const int32 Selected = FMath::Clamp(PipScroll, 0, FMath::Max(0, ExtraRows.Num() - 1));
	if (FSwfNode* List = Clip->GetChild(TEXT("List_mc")))
	{
		List->RemoveAddedChildren();
		// A window of the list around the chosen row.
		const int32 Top = FMath::Clamp(Selected - RowsShown / 2, 0, FMath::Max(0, ExtraRows.Num() - RowsShown));
		for (int32 i = Top; i < FMath::Min(ExtraRows.Num(), Top + RowsShown); ++i)
		{
			FSwfNode* Row = List->AddChild(FSwfNode::CreateClass(Clip->GetMovieRef(), TEXT("SPECIALListEntry")), FString::Printf(TEXT("Row%d"), i));
			if (!Row) break;
			Row->SetPosition(FVector2f(0.f, (i - Top) * RowHeight));
			// (A marked entry - new, say - shows a dot before it, as the mod's own list does.)
			if (FSwfNode* T = Row->GetChild(TEXT("textField"))) { T->SetText(ExtraRows[i].bMarked ? TEXT("• ") + ExtraRows[i].Text : ExtraRows[i].Text); T->SetTextColor(Highlighted(i == Selected)); }
			if (FSwfNode* V = Row->GetChild(TEXT("Value_tf"))) { V->SetText(ExtraRows[i].Value); V->SetTextColor(Highlighted(i == Selected)); }
			if (FSwfNode* B = Row->GetChild(TEXT("border"))) { B->SetVisible(i == Selected); B->SetAlpha(1.f); }
		}
		if (FSwfNode* Up = List->GetChild(TEXT("ScrollUp"))) Up->SetVisible(Top > 0);
		if (FSwfNode* Down = List->GetChild(TEXT("ScrollDown"))) Down->SetVisible(Top + RowsShown < ExtraRows.Num());
	}
	const CEPipBoyTabs::FRow* Row = ExtraRows.IsValidIndex(Selected) ? &ExtraRows[Selected] : nullptr;
	if (FSwfNode* Description = Clip->GetChild(TEXT("Description_tf")))
	{
		Description->SetVisible(!Tab.bListOnly);
		Description->SetText(Row ? Row->Description : FString());
	}
	if (FSwfNode* Stars = Clip->GetChild(TEXT("StarHolder_mc"))) Stars->SetVisible(false);
	if (FSwfNode* Picture = Clip->GetChild(TEXT("VBHolder_mc")))
	{
		Picture->SetVisible(!Tab.bListOnly);
		// The same picture kept (its animation runs on), a new one loaded for another row.
		const FString Want = Row ? Row->Picture : FString();
		FSwfNode* Shown = Picture->GetChild(TEXT("Picture"));
		if (!Shown || PipExtraPicture != Want)
		{
			Picture->RemoveAddedChildren();
			PipExtraPicture = Want;
			if (const TSharedPtr<const FSwfMovie> Movie = Want.IsEmpty() ? nullptr : PipLibrary->Load(Want))
			{
				if (FSwfNode* Boy = Picture->AddChild(FSwfNode::Create(Movie, 0), TEXT("Picture"))) Boy->Play();
			}
		}
	}
}

void FCEFrontEnd::PipMoveSelection(int32 Delta)
{
	if (PipTab == EPipTab::Stat && PipSubTab[0] == 1)
	{
		PipScroll = FMath::Clamp(PipScroll + Delta, 0, 6);
		RefreshPipBoy();
		return;
	}
	if (PipExtraTab())
	{
		const int32 Was = PipScroll;
		PipScroll = FMath::Clamp(PipScroll + Delta, 0, FMath::Max(0, PipExtraRows - 1));
		if (PipScroll != Was)
		{
			if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(Delta < 0 ? TEXT("UIPipBoyRotaryVerticalUp") : TEXT("UIPipBoyRotaryVerticalDown"));
		}
		RefreshPipBoy();
		return;
	}
	const bool bQuests = (PipTab == EPipTab::Data && PipSubTab[2] == 0) || PipTab == EPipTab::Radio;
	if ((PipTab != EPipTab::Inv && !bQuests) || PipRows.Num() == 0) return;
	int32 At = PipRows.IndexOfByPredicate([this](const FPipRow& R) { return R.Item == PipSelected; });
	const int32 Was = At;
	At = FMath::Clamp(At + Delta, 0, PipRows.Num() - 1);
	if (At != Was)
	{
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(Delta < 0 ? TEXT("UIPipBoyRotaryVerticalUp") : TEXT("UIPipBoyRotaryVerticalDown"));
	}
	PipSelected = PipRows[At].Item;
	RefreshPipBoy();
}

void FCEFrontEnd::PipWheel(float Delta, const FVector2D& Absolute)
{
	if (Delta == 0.f) return;
	const int32 Step = Delta > 0.f ? -1 : 1;
	if (PipTab == EPipTab::Map)
	{
		PipMapZoom = FMath::Clamp(PipMapZoom * (Delta > 0.f ? 1.25f : 0.8f), 1.f, 16.f);
		PipRefreshMap();
		return;
	}
	const bool bQuests = PipTab == EPipTab::Data && PipSubTab[2] == 0;
	if (PipTab == EPipTab::Radio) { PipMoveSelection(Step); return; }
	// Over a quest's objectives (more of them than fit): those scroll.
	if (bQuests && PipView && PipPage)
	{
		FSwfNode* Objectives = PipPage->Find(TEXT("QuestsTab_mc.ObjectivesList_mc"));
		const FVector2f Stage = PipView->AbsoluteToStage(Absolute);
		if (Objectives && Objectives->IsVisible() && PipObjectiveCount > PipObjectivesShown)
		{
			FBox2f Box = PipView->GetStageBounds(*Objectives);
			if (FSwfNode* Description = PipPage->Find(TEXT("QuestsTab_mc.Description_tf"))) Box += PipView->GetStageBounds(*Description);
			if (Box.bIsValid && Box.ExpandBy(20.f).IsInside(Stage))
			{
				const int32 Was = PipObjectiveScroll;
				PipObjectiveScroll = FMath::Clamp(PipObjectiveScroll + Step, 0, PipObjectiveCount - PipObjectivesShown);
				if (PipObjectiveScroll != Was) RefreshPipBoy();
				return;
			}
		}
	}
	// A list (items, quests): the view scrolls a row, the selection kept on screen; a list that fits moves the selection.
	if ((PipTab == EPipTab::Inv || bQuests) && PipRows.Num() > RowsShown)
	{
		const int32 Was = PipScroll;
		PipScroll = FMath::Clamp(PipScroll + Step, 0, PipRows.Num() - RowsShown);
		if (PipScroll == Was) return;
		int32 At = PipRows.IndexOfByPredicate([this](const FPipRow& R) { return R.Item == PipSelected; });
		At = FMath::Clamp(At, PipScroll, PipScroll + RowsShown - 1);
		PipSelected = PipRows[At].Item;
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(Step < 0 ? TEXT("UIPipBoyRotaryVerticalUp") : TEXT("UIPipBoyRotaryVerticalDown"));
		RefreshPipBoy();
		return;
	}
	PipMoveSelection(Step);
}

void FCEFrontEnd::PipUse()
{
	ACECharacter* Body = GetBody();
	const FItemRecordInfo* Item = PipSelected.IsNull() ? nullptr : ItemInfo(PipSelected);
	if (!Body || !Item || PipTab != EPipTab::Inv)
	{
		UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: nothing to use (%s, item %d, tab %d)"), *PipSelected.ToString(), Item ? 1 : 0, int32(PipTab));
		return;
	}
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(TEXT("UIPipBoyOKPress"));
	if (Item->Kind == EItemKind::Book || Item->Kind == EItemKind::Note)
	{
		// Read or played: Unread Notes marks it read (not one marked to stay bright).
		if (UnreadNotesSettings().bOn && NoteState(PipSelected) == 0) Body->ServerSetNoteState(FCEFormRef(PipSelected), 1);
		if (Item->Kind == EItemKind::Book) PipRead(PipSelected); else PipPlayHolotape(PipSelected);
		return;
	}
	// Food, drink and chems are used up (the server's EquipItem takes one and casts its effects).
	if (Item->Kind == EItemKind::Aid && !Item->bNonPlayable) { Body->ServerEquipItem(FCEFormRef(PipSelected), true); return; }
	if (Item->IsEquippable() && !Item->bNonPlayable) Body->ServerEquipItem(FCEFormRef(PipSelected), !Body->IsEquipped(PipSelected));
}

bool FCEFrontEnd::PipKey(const FKeyEvent& Event)
{
	const FKey Key = Event.GetKey();
	// Baka's Quick-Boy key: the other way (full screen or the wrist) at once.
	if (const FKey Quick = QuickBoyKey(); Quick.IsValid() && Key == Quick)
	{
		ToggleQuickBoy();
		return true;
	}
	// Reading: the text scrolls; E, Tab or Esc puts it away.
	if (PipReadPanel.IsValid())
	{
		if (PipReadScroll.IsValid() && (Key == EKeys::W || Key == EKeys::Up || Key == EKeys::S || Key == EKeys::Down))
		{
			const float Step = (Key == EKeys::W || Key == EKeys::Up) ? -60.f : 60.f;
			PipReadScroll->SetScrollOffset(FMath::Max(0.f, PipReadScroll->GetScrollOffset() + Step));
		}
		else if (Key == EKeys::E || Key == EKeys::Enter || Key == EKeys::Tab || Key == EKeys::Escape || Key == EKeys::SpaceBar) PipEndRead();
		return true;
	}
	// Unread Notes' keys: read / unread, and marked (kept bright).
	if (PipTab == EPipTab::Inv && !PipSelected.IsNull())
	{
		const FUnreadNotes Unread = UnreadNotesSettings();
		ACECharacter* Body = GetBody();
		if (Unread.bOn && Body && ((Unread.Toggle.IsValid() && Key == Unread.Toggle) || (Unread.Mark.IsValid() && Key == Unread.Mark)))
		{
			const uint8 Now = NoteState(PipSelected);
			const uint8 Next = Key == Unread.Mark ? (Now == 2 ? 0 : 2) : (Now == 1 ? 0 : 1);
			Body->ServerSetNoteState(FCEFormRef(PipSelected), Next);
			return true;
		}
	}
	const int32 Tab = int32(PipTab);
	const int32 SubCount = PipSubCount(Tab);
	// Q / E (or Page Up / Down) for the pages, A / D (or the arrows) for the sub pages, W / S (or the arrows, the
	// wheel) along lists; E or Enter uses the item on INV, R drops it.
	if (Key == EKeys::Q || Key == EKeys::PageUp) { PipSetTab(Tab - 1, PipSubTab[(Tab + 4) % 5]); return true; }
	if (PipTab == EPipTab::Radio && (Key == EKeys::E || Key == EKeys::Enter || Key == EKeys::SpaceBar)) { PipToggleRadio(); return true; }
	if (Key == EKeys::PageDown || (Key == EKeys::E && PipTab != EPipTab::Inv)) { PipSetTab(Tab + 1, PipSubTab[(Tab + 1) % 5]); return true; }
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get());
	if ((Key == EKeys::A || Key == EKeys::Left) && SubCount > 0)
	{
		if (Audio) Audio->PlayEditorId(TEXT("UIPipBoyRotaryHorizontalLeft"));
		PipSubTab[Tab] = (PipSubTab[Tab] + SubCount - 1) % SubCount; PipScroll = 0; RefreshPipBoy(); return true;
	}
	if ((Key == EKeys::D || Key == EKeys::Right) && SubCount > 0)
	{
		if (Audio) Audio->PlayEditorId(TEXT("UIPipBoyRotaryHorizontalRight"));
		PipSubTab[Tab] = (PipSubTab[Tab] + 1) % SubCount; PipScroll = 0; RefreshPipBoy(); return true;
	}
	if (Key == EKeys::W || Key == EKeys::Up) { PipMoveSelection(-1); return true; }
	if (Key == EKeys::S || Key == EKeys::Down) { PipMoveSelection(1); return true; }
	if (Key == EKeys::E || Key == EKeys::Enter || Key == EKeys::SpaceBar) { PipUse(); return true; }
	if (Key == EKeys::T && PipTab == EPipTab::Inv && !PipSelected.IsNull() && Owner.IsValid() && Owner->CanRenameAnything())
	{
		PipStartRename();
		return true;
	}
	// Favourites: F marks the item (the first free slot) or unmarks it; a quick key (1-9, 0, -, =) puts it in that slot.
	if (PipTab == EPipTab::Inv && !PipSelected.IsNull())
	{
		static const FKey QuickKeys[ACECharacter::FavoriteSlots] = { EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five, EKeys::Six,
			EKeys::Seven, EKeys::Eight, EKeys::Nine, EKeys::Zero, EKeys::Hyphen, EKeys::Equals };
		int32 Slot = INDEX_NONE;
		for (int32 i = 0; i < ACECharacter::FavoriteSlots; ++i) if (Key == QuickKeys[i]) Slot = i;
		const FItemRecordInfo* Info = ItemInfo(PipSelected);
		ACECharacter* Body = GetBody();
		const bool bCan = Info && !Info->bNonPlayable && (Info->Kind == EItemKind::Weapon || Info->Kind == EItemKind::Apparel || Info->Kind == EItemKind::Aid);
		if (Body && bCan && (Key == EKeys::F || Slot != INDEX_NONE))
		{
			const int32 Now = Body->FavoriteSlotOf(PipSelected);
			if (Key == EKeys::F && Now != INDEX_NONE) Body->ServerSetFavorite(Now, FCEFormRef());
			else
			{
				if (Slot == INDEX_NONE) Slot = Body->FreeFavoriteSlot();
				if (Slot == INDEX_NONE) Slot = 0; // all full: the first one goes
				Body->ServerSetFavorite(Slot, FCEFormRef(PipSelected));
			}
			if (UCEAudioSubsystem* Sound = UCEAudioSubsystem::Get(Owner.Get())) Sound->PlayEditorId(TEXT("UIPipBoyFavoriteToggle"));
			return true;
		}
	}
	if (Key == EKeys::R && PipTab == EPipTab::Inv)
	{
		if (ACECharacter* Body = GetBody(); Body && !PipSelected.IsNull()) Body->ServerDropItem(FCEFormRef(PipSelected), 1);
		return true;
	}
	return false;
}

void FCEFrontEnd::PipPointer(const FVector2D& Absolute, bool bClick)
{
	if (!PipView || !PipRoot) return;
	const FVector2f Stage = PipView->AbsoluteToStage(Absolute);
	// The page names along the top.
	if (bClick)
	{
		FString Tried;
		if (FSwfNode* Header = PipRoot->Find(TEXT("Menu_mc.Header_mc.PageHeader_mc")))
		{
			for (int32 Tab = 0; Tab < 5; ++Tab)
			{
				FSwfNode* Field = Header->GetChild(PageInfo(Tab).Field);
				const FBox2f Box = Field ? PipView->GetStageBounds(*Field) : FBox2f(ForceInit);
				Tried += FString::Printf(TEXT(" %s%s"), PageInfo(Tab).Field, Field ? *FString::Printf(TEXT("(%.0f,%.0f-%.0f,%.0f)"), Box.Min.X, Box.Min.Y, Box.Max.X, Box.Max.Y) : TEXT("(missing)"));
				if (Field && Box.IsInside(Stage))
				{
					UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: click at %.0f,%.0f: page %d"), Stage.X, Stage.Y, Tab);
					PipSetTab(Tab, PipSubTab[Tab]);
					return;
				}
			}
		}
		else Tried = TEXT(" no page header");
		// The sub pages' names under it (STATUS / S.P.E.C.I.A.L. / PERKS, the inventory's kinds, ...): the shown ones go to theirs.
		if (FSwfNode* Tabs = PipRoot->Find(TEXT("Menu_mc.Header_mc.TabHeader_mc")); Tabs && Tabs->IsVisible())
		{
			const TPair<const TCHAR*, int32> Slots[] = { { TEXT("LeftTwo"), -2 }, { TEXT("LeftOne"), -1 }, { TEXT("RightOne"), 1 }, { TEXT("RightTwo"), 2 } };
			const int32 Tab = int32(PipTab);
			for (const TPair<const TCHAR*, int32>& Slot : Slots)
			{
				FSwfNode* Item = Tabs->Find(*FString::Printf(TEXT("AlphaHolder.%s"), Slot.Key));
				if (!Item || !Item->IsVisible() || !PipView->GetStageBounds(*Item).IsInside(Stage)) continue;
				UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: click at %.0f,%.0f: sub page %d"), Stage.X, Stage.Y, PipSubTab[Tab] + Slot.Value);
				PipSetTab(Tab, PipSubTab[Tab] + Slot.Value);
				return;
			}
		}
		UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: click at %.0f,%.0f (headers:%s)"), Stage.X, Stage.Y, *Tried);
	}
	if (!PipPage) return;
	// List rows: hovering picks, clicking uses (items) or opens (quests).
	FSwfNode* List = nullptr;
	if (PipTab == EPipTab::Inv) List = PipPage->GetChild(TEXT("List_mc"));
	else if (PipTab == EPipTab::Data && PipSubTab[2] == 0) List = PipPage->Find(TEXT("QuestsTab_mc.QuestsList_mc"));
	else if (PipTab == EPipTab::Stat && PipSubTab[0] == 1) List = PipPage->Find(TEXT("SPECIALTab_mc.List_mc"));
	else if (PipTab == EPipTab::Radio) List = PipPage->GetChild(TEXT("List_mc"));
	if (!List) return;
	for (const TSharedPtr<FSwfNode>& Row : List->GetChildren())
	{
		if (!Row->GetName().StartsWith(TEXT("Row")) || !PipView->GetStageBounds(*Row).IsInside(Stage)) continue;
		const int32 Index = FCString::Atoi(*Row->GetName().Mid(3));
		if (PipTab == EPipTab::Stat)
		{
			if (PipScroll != Index)
			{
				PipScroll = Index;
				RefreshPipBoy();
			}
			return;
		}
		if (PipRows.IsValidIndex(Index) && PipRows[Index].Item != PipSelected)
		{
			PipSelected = PipRows[Index].Item;
			RefreshPipBoy();
		}
		if (bClick && PipTab == EPipTab::Inv) PipUse();
		if (bClick && PipTab == EPipTab::Radio) PipToggleRadio();
		return;
	}
}

void FCEFrontEnd::PipClickAt(float FractionX, float FractionY)
{
	if (!PipView) return;
	const FGeometry& G = PipView->GetCachedGeometry();
	PipPointer(G.LocalToAbsolute(FVector2D(G.GetLocalSize().X * FractionX, G.GetLocalSize().Y * FractionY)), true);
}

void FCEFrontEnd::PipRefreshMap()
{
	FSwfNode* Holder = PipPage ? PipPage->Find(TEXT("WorldMapHolder_mc.TextureHolder_mc")) : nullptr;
	FSwfNode* Markers = PipPage ? PipPage->Find(TEXT("WorldMapHolder_mc.MarkerHolder_mc")) : nullptr;
	FSwfNode* Mask = PipPage ? PipPage->GetChild(TEXT("WorldMapMask_mc")) : nullptr;
	if (!Holder || !Markers || !Mask) return;
	for (const TCHAR* Unused : { TEXT("LocalMapHolder_mc"), TEXT("LocalMapMask_mc"), TEXT("SelectionInfo_mc") })
	{
		if (FSwfNode* Node = PipPage->GetChild(Unused)) Node->SetVisible(false);
	}
	// Placed hidden; the page's script shows the world map.
	if (FSwfNode* World = PipPage->GetChild(TEXT("WorldMapHolder_mc"))) World->SetVisible(true);
	Holder->RemoveAddedChildren();
	Markers->RemoveAddedChildren();

	// The worldspace's map: the cells its picture spans (WRLD MNAM: usable size, then the north-west and south-east cells).
	const UWorld* World = Owner.IsValid() ? Owner->GetWorld() : nullptr;
	const ACEExteriorActor* Exterior = nullptr;
	if (World)
	{
		for (TActorIterator<ACEExteriorActor> It(World); It && !Exterior; ++It) Exterior = *It;
	}
	const TSharedPtr<const FCEGameData> Data = GetData();
	ACECharacter* Body = GetBody();
	FRecordData Record;
	FString Error;
	int16 NW[2] = { 0, 0 }, SE[2] = { 0, 0 };
	if (!Exterior || !Data || !Data->GetDatabase().Read(Exterior->GetWorldSpace(), Record, Error)
		|| !Record.Read(CEData::MakeTag("MNAM"), 8, NW[0]) || !Record.Read(CEData::MakeTag("MNAM"), 10, NW[1])
		|| !Record.Read(CEData::MakeTag("MNAM"), 12, SE[0]) || !Record.Read(CEData::MakeTag("MNAM"), 14, SE[1]) || SE[0] <= NW[0] || NW[1] <= SE[1])
	{
		return;
	}
	// The game's own world map picture (only the Commonwealth has one in the base game).
	if (!PipMapTexture)
	{
		PipMapTexture.Reset(LoadMonochromeMap(*Data, TEXT("textures/interface/pip-boy/worldmap_d.dds")));
	}
	if (!PipMapTexture)
	{
		UCEWorldSubsystem* Subsystem = Owner->GetGameInstance() ? Owner->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		if (UCEAssetCache* Cache = Subsystem ? Subsystem->GetAssetCache() : nullptr)
		{
			const FString Path = TEXT("textures/interface/pip-boy/worldmap_d.dds");
			FCEAssetLoadStats Stats;
			Cache->LoadTextures({ Path }, {}, Stats);
			PipMapTexture.Reset(Cache->FindTexture(Path));
		}
	}
	if (!PipMapTexture) return;
	if (!PipMapBrush)
	{
		PipMapBrush = MakeShared<FSlateBrush>();
		PipMapBrush->SetResourceObject(PipMapTexture.Get());
		PipMapBrush->ImageSize = FVector2D(PipMapTexture->GetSizeX(), PipMapTexture->GetSizeY());
		PipMapBrush->DrawAs = ESlateBrushDrawType::Image;
	}
	// The view: the mask's box (in the holder's space), the picture fitting its width at zoom 1, the player in the middle.
	const FSwfMatrix ToHolder = (PipPage->Find(TEXT("WorldMapHolder_mc"))->GetMatrix() * Holder->GetMatrix()).Inverse();
	const FBox2f View = ToHolder.TransformBox(Mask->GetMatrix().TransformBox(Mask->GetLocalBounds(true)));
	const float Zoom = PipMapZoom * (PipSubTab[3] == 1 ? 6.f : 1.f);
	const float Size = View.GetSize().X * Zoom;
	FVector2f Player(0.5f, 0.5f);
	float Bearing = 0.f;
	if (Body)
	{
		const FVector Game = FVector(CEWorld::ToGamePosition(Body->GetActorLocation()));
		Player.X = float((Game.X / 4096.0 - NW[0]) / (SE[0] - NW[0] + 1));
		Player.Y = float((NW[1] + 1 - Game.Y / 4096.0) / (NW[1] - SE[1] + 1));
		Bearing = Owner->GetControlRotation().Yaw + 90.f;
	}
	FVector2f Origin = View.GetCenter() - Player * Size;
	// Keep the picture covering the view where it can.
	if (Size >= View.GetSize().X) Origin.X = FMath::Clamp(Origin.X, View.Max.X - Size, View.Min.X);
	else Origin.X = View.GetCenter().X - Size * 0.5f;
	Origin.Y = FMath::Clamp(Origin.Y, View.Max.Y - Size, View.Min.Y);
	if (FSwfNode* Picture = Holder->AddChild(FSwfNode::CreateImage(PipPage->GetMovieRef(), PipMapBrush, FVector2f(Size, Size)), TEXT("WorldMap")))
	{
		Picture->SetPosition(Origin);
	}
	if (Body)
	{
		if (FSwfNode* Marker = Markers->AddChild(FSwfNode::CreateClass(PipPage->GetMovieRef(), TEXT("PlayerLocMarker")), TEXT("Player")))
		{
			const float R = FMath::DegreesToRadians(Bearing);
			FSwfMatrix M;
			M.A = FMath::Cos(R); M.B = FMath::Sin(R); M.C = -FMath::Sin(R); M.D = FMath::Cos(R);
			const FVector2f At = Origin + Player * Size;
			M.TX = At.X;
			M.TY = At.Y;
			Marker->SetMatrix(M);
		}
	}
	// The server's pins: places seen and found (dimmed until found), then quest targets over them.
	if (Owner.IsValid())
	{
		const TSharedPtr<const FSwfMovie>& Movie = PipPage->GetMovieRef();
		int32 Drawn = 0;
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			for (const FCEMapPin& Pin : Owner->GetMapPins())
			{
				if ((Pin.State == 2) != (Pass == 1)) continue;
				const FVector2f Norm(float((Pin.X / 4096.0 - NW[0]) / (SE[0] - NW[0] + 1)), float((NW[1] + 1 - Pin.Y / 4096.0) / (NW[1] - SE[1] + 1)));
				const FVector2f At = Origin + Norm * Size;
				// Off the shown part: not drawn (nothing masks the holder).
				if (!View.ExpandBy(4.f).IsInside(At)) continue;
				FSwfNode* Marker = Markers->AddChild(FSwfNode::CreateClass(Movie, Pin.Class), FString::Printf(TEXT("Pin%d"), Drawn));
				if (!Marker) Marker = Markers->AddChild(FSwfNode::CreateClass(Movie, TEXT("POIMarker")), FString::Printf(TEXT("Pin%d"), Drawn));
				if (!Marker) continue;
				++Drawn;
				FSwfMatrix M;
				M.A = M.D = PipMapMarkerScale;
				M.TX = At.X;
				M.TY = At.Y;
				Marker->SetMatrix(M);
				if (Pin.State == 0 && !Marker->GotoLabel(TEXT("Undiscovered"))) Marker->SetAlpha(0.45f);
			}
		}
		static int32 LoggedPins = -1;
		if (Drawn != LoggedPins)
		{
			LoggedPins = Drawn;
			UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy map: %d of %d pins in view"), Drawn, Owner->GetMapPins().Num());
		}
	}
	static bool bLogged = false;
	if (!bLogged)
	{
		bLogged = true;
		UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy map: cells %d,%d to %d,%d, picture %dx%d, player at %.3f,%.3f"), NW[0], NW[1], SE[0], SE[1],
			PipMapTexture->GetSizeX(), PipMapTexture->GetSizeY(), Player.X, Player.Y);
	}
}

void FCEFrontEnd::OnJournalChanged()
{
	if (PipRoot && PipTab == EPipTab::Data) RefreshPipBoy();
}

void FCEFrontEnd::PipRefreshRadio()
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get());
	if (!PipPage || !Audio) return;
	// The stations heard (ones that have been on air), out of range dimmed; the one playing marked.
	const TArray<UCEAudioSubsystem::FStation> Stations = Audio->GetStations();
	PipRows.Reset();
	int32 Playing = INDEX_NONE;
	for (const UCEAudioSubsystem::FStation& S : Stations)
	{
		const bool bTuned = Audio->IsPlayerRadioOn() && FMath::Abs(Audio->GetPlayerRadioFrequency() - S.Frequency) < 0.05f;
		if (bTuned && S.bInRange) Playing = PipRows.Num();
		FPipRow& Row = PipRows.AddDefaulted_GetRef();
		Row.Item = S.Transmitter;
		Row.Name = S.Name;
		Row.Count = S.bInRange ? 1 : 0;
		Row.bEquipped = bTuned;
	}
	int32 Selected = PipRows.IndexOfByPredicate([this](const FPipRow& R) { return R.Item == PipSelected; });
	if (Selected == INDEX_NONE)
	{
		Selected = PipRows.Num() ? 0 : INDEX_NONE;
		PipSelected = PipRows.Num() ? PipRows[0].Item : FFormKey();
	}
	if (Selected != INDEX_NONE) PipScroll = FMath::Clamp(PipScroll, FMath::Max(0, Selected - RowsShown + 1), Selected);
	const TSharedPtr<const FSwfMovie>& Movie = PipPage->GetMovieRef();
	if (FSwfNode* List = PipPage->GetChild(TEXT("List_mc")))
	{
		List->RemoveAddedChildren();
		for (int32 i = PipScroll; i < PipRows.Num() && i < PipScroll + RowsShown; ++i)
		{
			FSwfNode* Row = List->AddChild(FSwfNode::CreateClass(Movie, TEXT("RadioListEntry")), FString::Printf(TEXT("Row%d"), i));
			if (!Row) break;
			const bool bSelected = i == Selected;
			Row->SetPosition(FVector2f(0.f, (i - PipScroll) * RowHeight));
			if (FSwfNode* T = Row->GetChild(TEXT("textField"))) { T->SetText(PipRows[i].Name); T->SetTextColor(Highlighted(bSelected)); }
			if (FSwfNode* B = Row->GetChild(TEXT("border"))) { B->SetVisible(bSelected); B->SetAlpha(1.f); }
			if (FSwfNode* Eq = Row->GetChild(TEXT("EquipIcon_mc")))
			{
				Eq->SetVisible(PipRows[i].bEquipped);
				if (bSelected)
				{
					FSwfColorTransform Dark;
					Dark.Mul = FLinearColor(0.f, 0.f, 0.f, 1.f);
					Eq->SetColorTransform(Dark);
				}
			}
			Row->SetAlpha(PipRows[i].Count == 0 && !bSelected ? 0.5f : 1.f);
		}
		if (FSwfNode* Up = List->GetChild(TEXT("ScrollUp"))) Up->SetVisible(PipScroll > 0);
		if (FSwfNode* Down = List->GetChild(TEXT("ScrollDown"))) Down->SetVisible(PipScroll + RowsShown < PipRows.Num());
	}
	// The wave while a station plays; the flat line otherwise.
	if (FSwfNode* Wave = PipPage->GetChild(TEXT("RadioWave_mc"))) Wave->SetVisible(Playing != INDEX_NONE);
	if (FSwfNode* Dead = PipPage->GetChild(TEXT("DeadWave_mc"))) Dead->SetVisible(Playing == INDEX_NONE);
}

void FCEFrontEnd::PipRadioWave(float DeltaSeconds)
{
	if ((PipWaveWait -= DeltaSeconds) > 0.f) return;
	PipWaveWait = 1.f / 12.f;
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get());
	FSwfNode* Wave = PipPage ? PipPage->GetChild(TEXT("RadioWave_mc")) : nullptr;
	FSwfNode* Dead = PipPage ? PipPage->GetChild(TEXT("DeadWave_mc")) : nullptr;
	if (!Audio || !Wave) return;
	TArray<float> Samples;
	const bool bPlaying = Audio->GetPlayerRadioWave(Samples, 48);
	Wave->SetVisible(bPlaying);
	if (Dead) Dead->SetVisible(!bPlaying);
	if (!bPlaying) return;
	// Over the graph (its flat line: 230 wide, 112 down from the wave clip), the sound's swing scaled up to be seen.
	static uint32 Generation = 0x80000000u;
	TSharedPtr<FSwfShape> Shape = MakeShared<FSwfShape>();
	Shape->Generation = ++Generation;
	FSwfLine Line;
	Line.Width = 2.f;
	Line.Color = FLinearColor::White;
	Shape->Lines.Add(Line);
	FSwfPath Path;
	Path.Line = 0;
	float Peak = 0.05f;
	for (float V : Samples) Peak = FMath::Max(Peak, FMath::Abs(V));
	const float Gain = FMath::Min(90.f / Peak, 400.f);
	FVector2f Last(0.f, 112.f - FMath::Clamp(Samples[0] * Gain, -100.f, 100.f));
	Shape->Bounds = FBox2f(FVector2f(-2.f, 10.f), FVector2f(232.f, 214.f));
	for (int32 i = 1; i < Samples.Num(); ++i)
	{
		const FVector2f Next(230.f * i / (Samples.Num() - 1), 112.f - FMath::Clamp(Samples[i] * Gain, -100.f, 100.f));
		Path.Edges.Add({ Last, Last, Next, false });
		Last = Next;
	}
	Shape->Paths.Add(MoveTemp(Path));
	Wave->Drawn = Shape;
}

void FCEFrontEnd::PipToggleRadio()
{
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get());
	const FPipRow* Row = PipRows.FindByPredicate([this](const FPipRow& R) { return R.Item == PipSelected; });
	if (!Audio || !Row) return;
	float Frequency = 0.f;
	for (const UCEAudioSubsystem::FStation& S : Audio->GetStations()) if (S.Transmitter == Row->Item) Frequency = S.Frequency;
	Audio->PlayEditorId(TEXT("UIPipBoyOKPress"));
	Audio->SetPlayerRadio(!Row->bEquipped, Frequency);
	RefreshPipBoy();
}

void FCEFrontEnd::PipRefreshQuests()
{
	FSwfNode* Tab = PipPage ? PipPage->GetChild(TEXT("QuestsTab_mc")) : nullptr;
	if (!Tab || !Owner.IsValid()) return;
	// In progress first (most recent first), then the finished ones.
	const TArray<FCEJournalQuest>& Journal = Owner->GetJournal().GetQuests();
	TArray<const FCEJournalQuest*> Order;
	for (const FCEJournalQuest& Q : Journal) if (!Q.bCompleted && !Q.bFailed) Order.Add(&Q);
	for (const FCEJournalQuest& Q : Journal) if (Q.bCompleted || Q.bFailed) Order.Add(&Q);
	PipRows.Reset();
	for (const FCEJournalQuest* Q : Order) PipRows.Add({ Q->Quest, Q->Name, 0, !Q->bCompleted && !Q->bFailed });

	int32 Selected = PipRows.IndexOfByPredicate([this](const FPipRow& R) { return R.Item == PipSelected; });
	if (Selected == INDEX_NONE)
	{
		Selected = PipRows.Num() ? 0 : INDEX_NONE;
		PipSelected = PipRows.Num() ? PipRows[0].Item : FFormKey();
	}
	if (Selected != INDEX_NONE) PipScroll = FMath::Clamp(PipScroll, FMath::Max(0, Selected - RowsShown + 1), Selected);
	const TSharedPtr<const FSwfMovie>& Movie = PipPage->GetMovieRef();
	auto Fill = [](FSwfNode* Row, const FString& Text, bool bSelected, bool bDone)
	{
		if (FSwfNode* T = Row->GetChild(TEXT("textField"))) { T->SetText(Text); T->SetTextColor(Highlighted(bSelected)); }
		if (FSwfNode* B = Row->GetChild(TEXT("border"))) { B->SetVisible(bSelected); B->SetAlpha(1.f); }
		// Finished entries are dimmed.
		Row->SetAlpha(bDone && !bSelected ? 0.5f : 1.f);
	};
	if (FSwfNode* List = Tab->GetChild(TEXT("QuestsList_mc")))
	{
		List->RemoveAddedChildren();
		for (int32 i = PipScroll; i < PipRows.Num() && i < PipScroll + RowsShown; ++i)
		{
			FSwfNode* Row = List->AddChild(FSwfNode::CreateClass(Movie, TEXT("QuestsListEntry")), FString::Printf(TEXT("Row%d"), i));
			if (!Row) break;
			Row->SetPosition(FVector2f(0.f, (i - PipScroll) * RowHeight));
			Fill(Row, PipRows[i].Name, i == Selected, !PipRows[i].bEquipped);
			// The marker on quests in progress (the game's active quest marker), dark on the highlight.
			if (FSwfNode* Eq = Row->GetChild(TEXT("EquipIcon_mc")))
			{
				Eq->SetVisible(PipRows[i].bEquipped);
				if (i == Selected)
				{
					FSwfColorTransform Dark;
					Dark.Mul = FLinearColor(0.f, 0.f, 0.f, 1.f);
					Eq->SetColorTransform(Dark);
				}
			}
		}
		if (FSwfNode* Up = List->GetChild(TEXT("ScrollUp"))) Up->SetVisible(PipScroll > 0);
		if (FSwfNode* Down = List->GetChild(TEXT("ScrollDown"))) Down->SetVisible(PipScroll + RowsShown < PipRows.Num());
	}

	const FCEJournalQuest* Quest = Selected != INDEX_NONE ? Order[Selected] : nullptr;
	// Another quest: its objectives from the top.
	if ((Quest ? Quest->Quest : FFormKey()) != PipObjectiveQuest)
	{
		PipObjectiveQuest = Quest ? Quest->Quest : FFormKey();
		PipObjectiveScroll = 0;
	}
	PipObjectiveCount = 0;
	if (FSwfNode* Description = Tab->GetChild(TEXT("Description_tf"))) Description->SetText(Quest ? Quest->Description : FString());
	if (FSwfNode* Objectives = Tab->GetChild(TEXT("ObjectivesList_mc")))
	{
		Objectives->RemoveAddedChildren();
		Objectives->SetVisible(Quest && Quest->Objectives.Num() > 0);
		if (Quest)
		{
			// Open objectives first, newest on top; then the finished ones.
			TArray<const FCEJournalQuest::FObjective*> Shown;
			for (int32 i = Quest->Objectives.Num() - 1; i >= 0; --i) if (!Quest->Objectives[i].bCompleted && !Quest->Objectives[i].bFailed) Shown.Add(&Quest->Objectives[i]);
			for (int32 i = Quest->Objectives.Num() - 1; i >= 0; --i) if (Quest->Objectives[i].bCompleted || Quest->Objectives[i].bFailed) Shown.Add(&Quest->Objectives[i]);
			const int32 ObjectivesShown = PipObjectivesShown;
			constexpr float ObjectiveHeight = 38.f;
			PipObjectiveCount = Shown.Num();
			PipObjectiveScroll = FMath::Clamp(PipObjectiveScroll, 0, FMath::Max(0, Shown.Num() - ObjectivesShown));
			for (int32 i = PipObjectiveScroll; i < Shown.Num() && i < PipObjectiveScroll + ObjectivesShown; ++i)
			{
				FSwfNode* Row = Objectives->AddChild(FSwfNode::CreateClass(Movie, TEXT("ObjectivesListEntry")), FString::Printf(TEXT("Objective%d"), i));
				if (!Row) break;
				Row->SetPosition(FVector2f(0.f, (i - PipObjectiveScroll) * ObjectiveHeight));
				const bool bDone = Shown[i]->bCompleted || Shown[i]->bFailed;
				Fill(Row, Shown[i]->Text, false, bDone);
				if (FSwfNode* Back = Row->GetChild(TEXT("Background_mc"))) Back->SetVisible(false);
				// The box: ticked when done.
				if (FSwfNode* Box = Row->GetChild(TEXT("EquipIcon_mc"))) { Box->GotoFrame(bDone ? 1 : 0); Box->Stop(); }
			}
			if (FSwfNode* Up = Objectives->GetChild(TEXT("ScrollUp"))) Up->SetVisible(PipObjectiveScroll > 0);
			if (FSwfNode* Down = Objectives->GetChild(TEXT("ScrollDown"))) Down->SetVisible(PipObjectiveScroll + ObjectivesShown < Shown.Num());
		}
	}
}

void FCEFrontEnd::OnMapPins()
{
	if (PipRoot && PipTab == EPipTab::Map) PipRefreshMap();
}

void FCEFrontEnd::PipStartRename()
{
	ACECharacter* Body = GetBody();
	UCEWorldSubsystem* World = Owner.IsValid() ? Owner->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Body || !Data || !PipOverlay.IsValid() || PipRenameBox.IsValid()) return;
	const FFormKey Item = PipSelected;
	FString Current = Body->ItemNameOf(Item);
	if (Current.IsEmpty()) Current = Data->GetDisplayName(Item);
	const FLinearColor Ink = CEInterface::GetPipBoyColor();
	TSharedPtr<SWidget> Panel;
	PipOverlay->AddSlot().HAlign(HAlign_Center).VAlign(VAlign_Center)
	[
		SAssignNew(Panel, SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.95f)).Padding(16.f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
			[
				SNew(STextBlock).Text(FText::FromString(TEXT("RENAME  (Enter: accept, Esc: cancel, empty: original name)"))).ColorAndOpacity(Ink)
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 14))
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SBox).WidthOverride(520.f)
				[
					SAssignNew(PipRenameBox, SEditableTextBox).Text(FText::FromString(Current)).Font(FCoreStyle::GetDefaultFontStyle("Regular", 16))
					.SelectAllTextWhenFocused(true).ClearKeyboardFocusOnCommit(false)
					.OnTextCommitted_Lambda([this, Item](const FText& Text, ETextCommit::Type How)
					{
						if (How == ETextCommit::OnEnter)
						{
							if (ACECharacter* Me = GetBody()) Me->ServerRenameItem(FCEFormRef(Item), Text.ToString());
							PipEndRename();
						}
						else if (How == ETextCommit::OnCleared) PipEndRename();
					})
				]
			]
		]
	];
	PipRenamePanel = Panel;
	FSlateApplication::Get().SetKeyboardFocus(PipRenameBox, EFocusCause::SetDirectly);
}

void FCEFrontEnd::PipEndRename()
{
	if (PipOverlay.IsValid() && PipRenamePanel.IsValid()) PipOverlay->RemoveSlot(PipRenamePanel.ToSharedRef());
	PipRenamePanel.Reset();
	PipRenameBox.Reset();
	if (const TSharedPtr<SWidget> Input = PipInput.Pin()) FSlateApplication::Get().SetKeyboardFocus(Input, EFocusCause::SetDirectly);
	PipRevision = -1;
	RefreshPipBoy();
}

FCEFrontEnd::FUnreadNotes FCEFrontEnd::UnreadNotesSettings() const
{
	FUnreadNotes Out;
	UCEWorldSubsystem* World = Owner.IsValid() ? Owner->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data || !Data->HasF4sePlugin(TEXT("UnreadNotes.dll"))) return Out;
	Out.bOn = true;
	// Its ini (made on its first run with these defaults): [Display] iReadBrightness, sSuffix, sMarkSuffix; [Input] keys.
	const TMap<FString, FString> Ini = Data->ReadF4sePluginIni(TEXT("UnreadNotes.ini"));
	auto Get = [&Ini](const TCHAR* Key, const TCHAR* Default) { const FString* V = Ini.Find(Key); return V ? *V : FString(Default); };
	Out.Brightness = FMath::Clamp(FCString::Atoi(*Get(TEXT("display.ireadbrightness"), TEXT("50"))), 0, 100) / 100.f;
	Out.Suffix = Get(TEXT("display.ssuffix"), TEXT("(Read)"));
	Out.MarkSuffix = Get(TEXT("display.smarksuffix"), TEXT("(*)"));
	const int32 Toggle = FCString::Atoi(*Get(TEXT("input.itogglekey"), TEXT("0"))), Mark = FCString::Atoi(*Get(TEXT("input.imarkkey"), TEXT("0")));
	if (Toggle > 0) Out.Toggle = CEWorld::KeyOfScanCode(Toggle);
	if (Mark > 0) Out.Mark = CEWorld::KeyOfScanCode(Mark);
	return Out;
}

uint8 FCEFrontEnd::NoteState(const FFormKey& Item) const
{
	const ACECharacter* Body = GetBody();
	if (!Body) return 0;
	return Body->MarkedNotes.Contains(FCEFormRef(Item)) ? 2 : Body->ReadNotes.Contains(FCEFormRef(Item)) ? 1 : 0;
}

void FCEFrontEnd::PipRead(const FFormKey& Item)
{
	UCEWorldSubsystem* World = Owner.IsValid() ? Owner->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData R;
	if (!Data || !PipOverlay.IsValid() || PipReadPanel.IsValid() || !Data->GetDatabase().Read(Item, R, Error)) return;
	// The book's text (DESC), its markup flattened: paragraphs and page breaks become blank lines.
	FString Text = Data->GetText(R, CEData::MakeTag("DESC"));
	Text.ReplaceInline(TEXT("[pagebreak]"), TEXT("\n\n"), ESearchCase::IgnoreCase);
	Text = CEInterface::PlainFromHtml(MoveTemp(Text));
	Text.TrimStartAndEndInline();
	if (Text.IsEmpty()) Text = TEXT("(Nothing written.)");
	const FLinearColor Ink = CEInterface::GetPipBoyColor();
	FString Title = GetBody() ? GetBody()->ItemNameOf(Item) : FString();
	if (Title.IsEmpty()) Title = CEInterface::WithoutTags(Data->GetDisplayName(Item));
	TSharedPtr<SWidget> Panel;
	PipOverlay->AddSlot().HAlign(HAlign_Center).VAlign(VAlign_Center)
	[
		SAssignNew(Panel, SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.96f)).Padding(20.f)
		[
			SNew(SBox).WidthOverride(760.f).HeightOverride(520.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 10.f)
				[
					SNew(STextBlock).Text(FText::FromString(Title)).ColorAndOpacity(Ink).Font(FCoreStyle::GetDefaultFontStyle("Bold", 20))
				]
				+ SVerticalBox::Slot().FillHeight(1.f)
				[
					SAssignNew(PipReadScroll, SScrollBox)
					+ SScrollBox::Slot()
					[
						SNew(STextBlock).Text(FText::FromString(Text)).ColorAndOpacity(Ink).Font(FCoreStyle::GetDefaultFontStyle("Regular", 15)).AutoWrapText(true)
					]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 10.f, 0.f, 0.f)
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("W/S scroll    E/Tab close"))).ColorAndOpacity(Ink * 0.7f).Font(FCoreStyle::GetDefaultFontStyle("Regular", 12))
				]
			]
		]
	];
	PipReadPanel = Panel;
	UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: reading %s (%d characters)"), *Item.ToString(), Text.Len());
}

void FCEFrontEnd::PipEndRead()
{
	if (PipOverlay.IsValid() && PipReadPanel.IsValid()) PipOverlay->RemoveSlot(PipReadPanel.ToSharedRef());
	PipReadPanel.Reset();
	PipReadScroll.Reset();
	PipRevision = -1;
	RefreshPipBoy();
}

void FCEFrontEnd::PipPlayHolotape(const FFormKey& Item)
{
	ACECharacter* Body = GetBody();
	UCEWorldSubsystem* World = Owner.IsValid() ? Owner->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	FRecordData R;
	if (!Body || !Data || !Data->GetDatabase().Read(Item, R, Error)) return;
	uint8 Type = 0;
	R.Read(CEData::MakeTag("DNAM"), 0, Type);
	const FFormKey Target = R.GetFormKey(CEData::MakeTag("SNAM"));
	UE_LOG(LogCommonwealth, Log, TEXT("Pip-Boy: holotape %s (type %d, %s)"), *Item.ToString(), Type, *Target.ToString());
	if (Type == 0)
	{
		// A recording: played here, through the Pip-Boy.
		if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get()); Audio && !Target.IsNull()) Audio->Play2D(Target);
	}
	else if (Type == 1 || Type == 3) Body->ServerPlayHolotape(FCEFormRef(Item));
	else if (Owner.IsValid()) Owner->ClientNotification(TEXT("This holotape's program can't run here."));
}
