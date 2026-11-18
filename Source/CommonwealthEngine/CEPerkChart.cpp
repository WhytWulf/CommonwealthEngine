// SPDX-License-Identifier: MIT
// The perk chart: the game's Interface/LevelUpMenu.swf (whichever the load order's winner is; laid out for one with a
// perk list, as LevelUpMenuEx's), driven from here. Perks come from the load order's PERK records: the playable first
// ranks, ordered by the S.P.E.C.I.A.L. they ask for. Taking a rank or raising S.P.E.C.I.A.L. is the server's to allow
// (ACECharacter::TakePerk, RaiseSpecial); the chart shows the replicated result.
#include "CEFrontEnd.h"
#include "CECharacter.h"
#include "CEInterface.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEData/FormDatabase.h"
#include "CEData/PerkRecords.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEUI/SwfLibrary.h"
#include "CEUI/SwfView.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SOverlay.h"

using namespace CEUI;

namespace
{
	constexpr float PerkRowHeight = 30.f;
	constexpr int32 PerkRowsShown = 13;
	const TCHAR* const SpecialNames[] = { TEXT("STRENGTH"), TEXT("PERCEPTION"), TEXT("ENDURANCE"), TEXT("CHARISMA"), TEXT("INTELLIGENCE"), TEXT("AGILITY"), TEXT("LUCK") };
	/** specials_mc's label and value fields, Strength .. Luck. */
	const TCHAR* const SpecialLetters[] = { TEXT("s"), TEXT("p"), TEXT("e"), TEXT("c"), TEXT("i"), TEXT("a"), TEXT("l") };

	/** Keys, mouse and wheel for the chart (the movie view takes no input). */
	class SPerkChartInput : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SPerkChartInput) {}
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

	TOptional<FLinearColor> PerkHighlighted(bool bSelected)
	{
		return bSelected ? TOptional<FLinearColor>(FLinearColor::Black) : TOptional<FLinearColor>();
	}

	/** S.P.E.C.I.A.L. a perk's conditions ask for (GetValue / GetBaseValue Strength .. Luck >= N): its index and N. */
	bool SpecialRequirement(const FPerkRecord& Perk, int32& OutSpecial, int32& OutValue)
	{
		for (const FCondition& C : Perk.Conditions)
		{
			if ((C.Function == 14 || C.Function == 277) && C.Param1Form.Plugin == FName(TEXT("Fallout4.esm"))
				&& C.Param1Form.LocalId >= 0x2C2 && C.Param1Form.LocalId <= 0x2C8 && !C.UsesGlobal())
			{
				OutSpecial = int32(C.Param1Form.LocalId - 0x2C2);
				OutValue = FMath::RoundToInt(C.Value);
				return true;
			}
		}
		return false;
	}
}

const FPerkRecord* FCEFrontEnd::PerkRecord(const FFormKey& Perk)
{
	if (const TSharedPtr<FPerkRecord>* Known = PerkRecords.Find(Perk)) return Known->Get();
	TSharedPtr<FPerkRecord> Decoded;
	const TSharedPtr<const FCEGameData> Data = GetData();
	FRecordData R;
	FString Error;
	if (Data && Data->GetDatabase().Read(Perk, R, Error))
	{
		Decoded = MakeShared<FPerkRecord>();
		if (!CEData::DecodePerk(R, *Decoded)) Decoded.Reset();
	}
	PerkRecords.Add(Perk, Decoded);
	return Decoded.Get();
}

void FCEFrontEnd::BuildPerkChartList()
{
	if (bPerkChartBuilt) return;
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Data) return;
	bPerkChartBuilt = true;
	const double Started = FPlatformTime::Seconds();
	const TArray<FFormKey> All = Data->GetDatabase().GetFormsOfType(CEData::MakeTag("PERK"));
	// Ranks chain by NNAM, and the game's chains are rings (the last rank's next is the first). A chain's first rank:
	// the one no other rank leads to; on a ring, the one asking for the lowest level.
	auto Listed = [](const FPerkRecord* R) { return R && R->bPlayable && !R->bHidden && !R->bTrait; };
	TSet<FFormKey> Later;
	for (const FFormKey& Perk : All)
	{
		if (const FPerkRecord* R = PerkRecord(Perk); Listed(R) && !R->Next.IsNull() && R->Next != Perk) Later.Add(R->Next);
	}
	auto Chain = [this](const FFormKey& Head)
	{
		TArray<FFormKey> Ranks;
		for (FFormKey Rank = Head; !Rank.IsNull() && Ranks.Num() < 32 && !Ranks.Contains(Rank);)
		{
			Ranks.Add(Rank);
			const FPerkRecord* Next = PerkRecord(Rank);
			Rank = Next ? Next->Next : FFormKey();
		}
		return Ranks;
	};
	TArray<FFormKey> Heads;
	TSet<FFormKey> Placed;
	for (const FFormKey& Perk : All)
	{
		if (!Listed(PerkRecord(Perk)) || Later.Contains(Perk)) continue;
		Heads.Add(Perk);
		Placed.Append(Chain(Perk));
	}
	for (const FFormKey& Perk : All)
	{
		if (Placed.Contains(Perk) || !Listed(PerkRecord(Perk))) continue;
		// On a ring (or led to only from one): its lowest-level rank first.
		TArray<FFormKey> Ring = Chain(Perk);
		FFormKey Head = Perk;
		for (const FFormKey& Rank : Ring)
		{
			const FPerkRecord* A = PerkRecord(Rank);
			const FPerkRecord* B = PerkRecord(Head);
			if (A && B && (A->Level < B->Level || (A->Level == B->Level && Rank.LocalId < Head.LocalId && Rank.Plugin == Head.Plugin))) Head = Rank;
		}
		Heads.Add(Head);
		Placed.Append(Chain(Head));
		Placed.Append(Ring);
	}
	for (const FFormKey& Head : Heads)
	{
		const FPerkRecord* R = PerkRecord(Head);
		FPerkChartEntry Entry;
		Entry.Head = Head;
		Entry.Name = Data->GetDisplayName(Head).TrimStartAndEnd();
		if (Entry.Name.IsEmpty()) continue;
		Entry.Ranks = Chain(Head);
		if (!SpecialRequirement(*R, Entry.Special, Entry.Required)) { Entry.Special = 7; Entry.Required = 0; }
		Entry.Swf = R->Swf;
		PerkChart.Add(MoveTemp(Entry));
	}
	PerkChartAll = PerkChart;
	PerkChart.RemoveAll([](const FPerkChartEntry& E) { return E.Special >= 7; });
	PerkChartSpecial = PerkChart;
	auto ByChart = [](const FPerkChartEntry& A, const FPerkChartEntry& B)
	{
		if (A.Special != B.Special) return A.Special < B.Special;
		if (A.Required != B.Required) return A.Required < B.Required;
		return A.Name < B.Name;
	};
	PerkChartAll.Sort(ByChart);
	PerkChartSpecial.Sort(ByChart);
	PerkChart.Sort([](const FPerkChartEntry& A, const FPerkChartEntry& B)
	{
		if (A.Special != B.Special) return A.Special < B.Special;
		if (A.Required != B.Required) return A.Required < B.Required;
		return A.Name < B.Name;
	});
	UE_LOG(LogCommonwealth, Log, TEXT("Perk chart: %d perks (of %d records) in %.0f ms"), PerkChart.Num(), All.Num(), (FPlatformTime::Seconds() - Started) * 1000.0);
}

TSharedRef<SWidget> FCEFrontEnd::BuildPerkChart()
{
	BuildPerkChartList();
	PerkRevision = -1;
	PerkBoyShown = FFormKey();
	PerkLibrary = CEInterface::GetLibrary(Owner.IsValid() ? Owner->GetGameInstance() : nullptr);
	const TSharedPtr<const FSwfMovie> Menu = PerkLibrary ? PerkLibrary->Load(TEXT("Interface/LevelUpMenu.swf")) : nullptr;
	PerkRoot = Menu ? FSwfNode::Create(Menu, 0) : nullptr;
	FSwfNode* MenuClip = PerkRoot ? PerkRoot->GetChild(TEXT("Menu_mc")) : nullptr;
	if (!MenuClip || !MenuClip->GetChild(TEXT("PerkList_mc")))
	{
		UE_LOG(LogCommonwealth, Warning, TEXT("Perk chart: Interface/LevelUpMenu.swf has no perk list (Menu_mc.PerkList_mc) to drive"));
		PerkRoot.Reset();
		PerkView.Reset();
		return SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.5f));
	}
	// The parts its script would use for the grid, filters, training and confirmations aren't used here.
	for (const TCHAR* Unused : { TEXT("GridView_mc"), TEXT("Options_mc"), TEXT("gear_mc"), TEXT("Intense_training_menu_mc"), TEXT("LearnSkillsConfirmMenu_mc"),
		TEXT("InfoWindow_mc"), TEXT("PerkInfo_mc"), TEXT("atf"), TEXT("textField1"), TEXT("countField1"), TEXT("info_textField") })
	{
		if (FSwfNode* Node = MenuClip->GetChild(Unused)) Node->SetVisible(false);
	}
	PerkView = SNew(SSwfView).Library(PerkLibrary).Root(PerkRoot);
	PerkView->SetTint(CEInterface::GetHudColor());
	TSharedRef<SPerkChartInput> Input = SNew(SPerkChartInput)
		[
			SNew(SOverlay)
			+ SOverlay::Slot()[ SNew(SBorder).BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush")).BorderBackgroundColor(FLinearColor(0.f, 0.f, 0.f, 0.85f)) ]
			+ SOverlay::Slot()[ PerkView.ToSharedRef() ]
		];
	Input->OnKey = [this](const FKeyEvent& Event) { return PerkChartKey(Event.GetKey()); };
	Input->OnPointer = [this](const FVector2D& At, bool bClick) { PerkChartPointer(At, bClick); };
	Input->OnWheel = [this](float Delta) { PerkChartMove(Delta > 0.f ? -1 : 1); };
	RefreshPerkChart();
	return Input;
}

int32 FCEFrontEnd::PerkRanksHeld(const FPerkChartEntry& Entry) const
{
	const ACECharacter* Body = GetBody();
	if (!Body) return 0;
	const TSet<FFormKey> Held = Body->GetPerkSet();
	int32 N = 0;
	for (const FFormKey& Rank : Entry.Ranks) if (Held.Contains(Rank)) ++N;
	return N;
}

bool FCEFrontEnd::PerkRankAvailable(const FFormKey& Rank)
{
	// As the server will judge it (it has the last word): the rank's level and S.P.E.C.I.A.L. (others are its to say).
	const ACECharacter* Body = GetBody();
	const FPerkRecord* R = PerkRecord(Rank);
	if (!Body || !R || Body->GetProgression().Level < R->Level) return false;
	for (const FCondition& C : R->Conditions)
	{
		const TOptional<float> V = Body->OwnConditionValue(C);
		if (V.IsSet() && !C.IsOr() && !C.Test(*V, C.UsesGlobal() ? 0.f : C.Value)) return false;
	}
	return true;
}

void FCEFrontEnd::RefreshPerkChart()
{
	if (!PerkRoot || !PerkView) return;
	FSwfNode* MenuClip = PerkRoot->GetChild(TEXT("Menu_mc"));
	const ACECharacter* Body = GetBody();
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!MenuClip || !Body || !Data) return;
	PerkRevision = Body->GetProgressionRevision();
	const FCEProgression& P = Body->GetProgression();
	int32 Special[7] = { 1, 1, 1, 1, 1, 1, 1 };
	if (Body->GetSpecial().Num() == 7) for (int32 i = 0; i < 7; ++i) Special[i] = Body->GetSpecial()[i];

	// Along the top: level and S.P.E.C.I.A.L.
	if (FSwfNode* Top = MenuClip->GetChild(TEXT("specials_mc")))
	{
		for (int32 i = 0; i < 7; ++i)
		{
			if (FSwfNode* L = Top->GetChild(FString::Printf(TEXT("%s_tf"), SpecialLetters[i]))) L->SetText(SpecialNames[i]);
			if (FSwfNode* V = Top->GetChild(FString::Printf(TEXT("%sc_tf"), SpecialLetters[i]))) V->SetText(FString::FromInt(Special[i]));
		}
		if (FSwfNode* L = Top->GetChild(TEXT("lvl_tf"))) L->SetText(TEXT("LEVEL"));
		if (FSwfNode* V = Top->GetChild(TEXT("lvlc_tf"))) V->SetText(FString::FromInt(P.Level));
	}
	// Perk points, and experience towards the next level.
	if (FSwfNode* Count = MenuClip->GetChild(TEXT("countField"))) Count->SetText(FString::FromInt(P.PerkPoints));
	if (FSwfNode* Label = MenuClip->GetChild(TEXT("textField"))) Label->SetText(TEXT("PERK POINTS"));
	const UCEScriptSubsystem* Scripts = Owner.IsValid() ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const int32 From = ACECharacter::XPForLevel(P.Level, Scripts), To = ACECharacter::XPForLevel(P.Level + 1, Scripts);
	const float Fraction = To > From ? FMath::Clamp((P.XP - From) / float(To - From), 0.f, 1.f) : 0.f;
	if (FSwfNode* Xp = MenuClip->GetChild(TEXT("XPMeterHolder_mc")))
	{
		if (FSwfNode* T = Xp->GetChild(TEXT("textField"))) T->SetText(FString::Printf(TEXT("LEVEL %d"), P.Level));
		if (FSwfNode* Fill = Xp->Find(TEXT("Meter_mc.Fill_mc")))
		{
			if (PerkFillScale <= 0.f) PerkFillScale = Fill->GetTimelineMatrix().ScaleX();
			Fill->SetScale(PerkFillScale * Fraction, Fill->GetTimelineMatrix().ScaleY());
		}
	}

	// The perks.
	PerkSelected = PerkChart.Num() ? FMath::Clamp(PerkSelected, 0, PerkChart.Num() - 1) : 0;
	PerkScroll = FMath::Clamp(PerkScroll, FMath::Max(0, PerkSelected - PerkRowsShown + 1), PerkSelected);
	if (FSwfNode* List = MenuClip->GetChild(TEXT("PerkList_mc")))
	{
		List->RemoveAddedChildren();
		for (int32 i = PerkScroll; i < PerkChart.Num() && i < PerkScroll + PerkRowsShown; ++i)
		{
			const FPerkChartEntry& E = PerkChart[i];
			FSwfNode* Row = List->AddChild(FSwfNode::CreateClass(PerkRoot->GetMovieRef(), TEXT("Perks_ListEntry")), FString::Printf(TEXT("Row%d"), i));
			if (!Row) break;
			Row->SetPosition(FVector2f(0.f, (i - PerkScroll) * PerkRowHeight));
			const bool bSel = PerkSide == 0 && i == PerkSelected;
			const int32 Held = PerkRanksHeld(E);
			const bool bOpen = Held < E.Ranks.Num() && PerkRankAvailable(E.Ranks[Held]);
			if (FSwfNode* T = Row->GetChild(TEXT("textField")))
			{
				T->SetText(Held > 0 ? FString::Printf(TEXT("%s (%d)"), *E.Name, Held) : E.Name);
				T->SetTextColor(PerkHighlighted(bSel));
			}
			if (FSwfNode* B = Row->GetChild(TEXT("border"))) { B->SetVisible(bSel); B->SetAlpha(1.f); }
			// Out of reach for now: dimmed (held ranks and takeable ones full).
			Row->SetAlpha(bOpen || Held > 0 ? 1.f : 0.45f);
		}
	}
	// S.P.E.C.I.A.L. to raise with a point (the list on the right).
	if (FSwfNode* List = MenuClip->GetChild(TEXT("List_mc")))
	{
		List->RemoveAddedChildren();
		for (int32 i = 0; i < 7; ++i)
		{
			FSwfNode* Row = List->AddChild(FSwfNode::CreateClass(PerkRoot->GetMovieRef(), TEXT("Skills_ListEntry")), FString::Printf(TEXT("Row%d"), i));
			if (!Row) break;
			Row->SetPosition(FVector2f(0.f, i * PerkRowHeight));
			const bool bSel = PerkSide == 1 && i == PerkSpecial;
			if (FSwfNode* T = Row->GetChild(TEXT("textField"))) { T->SetText(SpecialNames[i]); T->SetTextColor(PerkHighlighted(bSel)); }
			if (FSwfNode* V = Row->GetChild(TEXT("Value_tf"))) { V->SetText(FString::FromInt(Special[i])); V->SetTextColor(PerkHighlighted(bSel)); }
			if (FSwfNode* B = Row->GetChild(TEXT("border"))) { B->SetVisible(bSel); B->SetAlpha(1.f); }
			if (FSwfNode* Up = Row->GetChild(TEXT("IncrementArrow"))) Up->SetVisible(P.PerkPoints > 0 && Special[i] < 10);
			if (FSwfNode* Down = Row->GetChild(TEXT("DecrementArrow"))) Down->SetVisible(false);
			if (FSwfNode* Tag = Row->GetChild(TEXT("tag_mc"))) Tag->SetVisible(false);
		}
	}

	// The picked perk: its Vault Boy, what the next rank asks for and does.
	FString Reqs, Description;
	FFormKey Boy;
	FString BoySwf;
	if (PerkSide == 0 && PerkChart.IsValidIndex(PerkSelected))
	{
		const FPerkChartEntry& E = PerkChart[PerkSelected];
		const int32 Held = PerkRanksHeld(E);
		const FFormKey Shown = E.Ranks[FMath::Min(Held, E.Ranks.Num() - 1)];
		const FPerkRecord* R = PerkRecord(Shown);
		FRecordData Record;
		FString Error;
		if (R && R->DescriptionField != INDEX_NONE && Data->GetDatabase().Read(Shown, Record, Error)) Description = Data->GetFieldText(Record, R->DescriptionField);
		TArray<FString> Parts;
		Parts.Add(FString::Printf(TEXT("RANK %d/%d"), FMath::Min(Held + 1, E.Ranks.Num()), E.Ranks.Num()));
		if (Held >= E.Ranks.Num()) Parts[0] = FString::Printf(TEXT("RANK %d/%d (ALL TAKEN)"), Held, E.Ranks.Num());
		else
		{
			int32 S = 0, V = 0;
			const FPerkRecord* Head = PerkRecord(E.Head);
			if (R && SpecialRequirement(*R, S, V)) Parts.Add(FString::Printf(TEXT("%s %d"), SpecialNames[S], V));
			else if (Head && SpecialRequirement(*Head, S, V)) Parts.Add(FString::Printf(TEXT("%s %d"), SpecialNames[S], V));
			if (R && R->Level > 0) Parts.Add(FString::Printf(TEXT("LEVEL %d"), int32(R->Level)));
		}
		Reqs = FString::Join(Parts, TEXT("   "));
		Reqs += FString::Printf(TEXT("\n%d / %d XP"), FMath::RoundToInt(P.XP), To);
		Boy = E.Head;
		BoySwf = E.Swf;
	}
	else if (PerkSide == 1)
	{
		Reqs = FString::Printf(TEXT("%s %d"), SpecialNames[PerkSpecial], Special[PerkSpecial]);
		Description = Special[PerkSpecial] >= 10 ? FString(TEXT("At its highest.")) : FString(TEXT("Spend a perk point to raise it by one."));
	}
	if (FSwfNode* T = MenuClip->GetChild(TEXT("Reqs_tf"))) T->SetText(Reqs);
	if (FSwfNode* T = MenuClip->GetChild(TEXT("Description_tf"))) T->SetText(Description);
	if (Boy != PerkBoyShown)
	{
		PerkBoyShown = Boy;
		if (FSwfNode* Holder = MenuClip->GetChild(TEXT("VBHolder_mc")))
		{
			Holder->RemoveAddedChildren();
			// The perk's own movie (FNAM), else the game's by its first rank's id, else the default.
			TArray<FString> Tries;
			if (!BoySwf.IsEmpty()) Tries.Add(BoySwf.StartsWith(TEXT("Interface"), ESearchCase::IgnoreCase) ? BoySwf : TEXT("Interface/") + BoySwf);
			if (!Boy.IsNull()) Tries.Add(FString::Printf(TEXT("Interface/Components/VaultBoys/Perks/PerkClip_%x.swf"), Boy.LocalId));
			Tries.Add(TEXT("Interface/Components/VaultBoys/Perks/PerkClip_Default.swf"));
			for (const FString& Path : Tries)
			{
				const TSharedPtr<const FSwfMovie> Movie = Boy.IsNull() ? nullptr : PerkLibrary->Load(Path.Replace(TEXT("\\"), TEXT("/")));
				if (!Movie) continue;
				if (FSwfNode* Clip = Holder->AddChild(FSwfNode::Create(Movie, 0), TEXT("VaultBoy"))) Clip->Play();
				break;
			}
		}
	}

	TArray<TPair<FString, FString>> Hints;
	Hints.Emplace(TEXT("E"), PerkSide == 0 ? TEXT("TAKE PERK") : TEXT("RAISE"));
	Hints.Emplace(TEXT("A/D"), PerkSide == 0 ? TEXT("S.P.E.C.I.A.L.") : TEXT("PERKS"));
	Hints.Emplace(TEXT("X"), bPerkChartOthers ? TEXT("CHART ONLY") : TEXT("ALL PERKS"));
	Hints.Emplace(TEXT("TAB"), TEXT("$EXIT"));
	if (FSwfNode* Bar = MenuClip->GetChild(TEXT("ButtonHintBar_mc"))) LayoutHints(*Bar, PerkRoot->GetMovieRef(), *PerkView, Hints);
}

void FCEFrontEnd::PerkChartMove(int32 Delta)
{
	const int32 Count = PerkSide == 0 ? PerkChart.Num() : 7;
	int32& At = PerkSide == 0 ? PerkSelected : PerkSpecial;
	const int32 Next = Count ? FMath::Clamp(At + Delta, 0, Count - 1) : 0;
	if (Next == At) return;
	At = Next;
	if (UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get())) Audio->PlayEditorId(TEXT("UIMenuFocus"));
	RefreshPerkChart();
}

void FCEFrontEnd::PerkChartUse()
{
	const ACECharacter* Body = GetBody();
	if (!Owner.IsValid() || !Body) return;
	UCEAudioSubsystem* Audio = UCEAudioSubsystem::Get(Owner.Get());
	if (Body->GetProgression().PerkPoints <= 0)
	{
		if (Audio) Audio->PlayEditorId(TEXT("UIMenuCancel"));
		return;
	}
	if (PerkSide == 1)
	{
		Owner->ServerRaiseSpecial(PerkSpecial);
		if (Audio) Audio->PlayEditorId(TEXT("UILevelUpTextPerkIcon"));
		return;
	}
	if (!PerkChart.IsValidIndex(PerkSelected)) return;
	const FPerkChartEntry& E = PerkChart[PerkSelected];
	const int32 Held = PerkRanksHeld(E);
	if (Held >= E.Ranks.Num() || !PerkRankAvailable(E.Ranks[Held]))
	{
		if (Audio) Audio->PlayEditorId(TEXT("UIMenuCancel"));
		return;
	}
	Owner->ServerTakePerk(FCEFormRef(E.Head));
	// The perk's own sound (SNAM: UIPerkMenu...), else the level-up one.
	const FPerkRecord* R = PerkRecord(E.Ranks[Held]);
	if (Audio && !(R && !R->Sound.IsNull() && Audio->Play2D(R->Sound))) Audio->PlayEditorId(TEXT("UILevelUpTextPerkIcon"));
}

bool FCEFrontEnd::PerkChartKey(const FKey& Key)
{
	if (Key == EKeys::Tab || Key == EKeys::Escape) { Show(PerkChartFrom); return true; }
	if (Key == EKeys::W || Key == EKeys::Up) { PerkChartMove(-1); return true; }
	if (Key == EKeys::S || Key == EKeys::Down) { PerkChartMove(1); return true; }
	if (Key == EKeys::PageUp) { PerkChartMove(-PerkRowsShown); return true; }
	if (Key == EKeys::PageDown) { PerkChartMove(PerkRowsShown); return true; }
	if (Key == EKeys::A || Key == EKeys::Left || Key == EKeys::D || Key == EKeys::Right)
	{
		PerkSide = (Key == EKeys::A || Key == EKeys::Left) ? 0 : 1;
		RefreshPerkChart();
		return true;
	}
	if (Key == EKeys::E || Key == EKeys::Enter || Key == EKeys::SpaceBar) { PerkChartUse(); return true; }
	if (Key == EKeys::X)
	{
		// Perks that ask for no S.P.E.C.I.A.L. (mods'), shown or not (the game's chart has only the others).
		bPerkChartOthers = !bPerkChartOthers;
		const FFormKey Was = PerkChart.IsValidIndex(PerkSelected) ? PerkChart[PerkSelected].Head : FFormKey();
		PerkChart = bPerkChartOthers ? PerkChartAll : PerkChartSpecial;
		PerkSelected = FMath::Max(0, PerkChart.IndexOfByPredicate([&Was](const FPerkChartEntry& E) { return E.Head == Was; }));
		PerkScroll = 0;
		RefreshPerkChart();
		return true;
	}
	return true; // the chart has the keyboard while it's open
}

void FCEFrontEnd::PerkChartPointer(const FVector2D& Absolute, bool bClick)
{
	if (!PerkView || !PerkRoot) return;
	FSwfNode* MenuClip = PerkRoot->GetChild(TEXT("Menu_mc"));
	if (!MenuClip) return;
	// Where the pointer rested when the chart opened isn't a choice: only moving it (or clicking) picks.
	if (!bClick)
	{
		if (!bPerkMouseSeen) { bPerkMouseSeen = true; PerkMouseAt = Absolute; return; }
		if (FVector2D::Distance(Absolute, PerkMouseAt) < 2.0) return;
		PerkMouseAt = FVector2D(-1e6, -1e6);
	}
	const FVector2f Stage = PerkView->AbsoluteToStage(Absolute);
	for (int32 Side = 0; Side < 2; ++Side)
	{
		FSwfNode* List = MenuClip->GetChild(Side == 0 ? TEXT("PerkList_mc") : TEXT("List_mc"));
		if (!List) continue;
		for (const TSharedPtr<FSwfNode>& Row : List->GetChildren())
		{
			if (!Row->GetName().StartsWith(TEXT("Row")) || !PerkView->GetStageBounds(*Row).IsInside(Stage)) continue;
			const int32 Index = FCString::Atoi(*Row->GetName().Mid(3));
			int32& At = Side == 0 ? PerkSelected : PerkSpecial;
			if (PerkSide != Side || At != Index)
			{
				PerkSide = Side;
				At = Index;
				RefreshPerkChart();
			}
			if (bClick) PerkChartUse();
			return;
		}
	}
}

void FCEFrontEnd::OpenPerkChart(const FString& Select)
{
	PerkChartFrom = Screen == EScreen::PipBoy ? EScreen::PipBoy : EScreen::None;
	bPerkMouseSeen = false;
	BuildPerkChartList();
	if (!Select.IsEmpty())
	{
		const int32 Found = PerkChart.IndexOfByPredicate([&Select](const FPerkChartEntry& E) { return E.Name.StartsWith(Select); });
		if (Found != INDEX_NONE) { PerkSelected = Found; PerkSide = 0; }
	}
	Show(EScreen::Perks);
}
