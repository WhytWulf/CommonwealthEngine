// SPDX-License-Identifier: MIT
// Mod settings: the mods' MCM pages, built from their config.json as the MCM plugin describes them. Each control's
// value is read live from the scripts (ini settings, globals, script properties) and set through them, so mods hear
// about changes the way they do under MCM (their actions, OnMCMSettingChange).
#include "CEFrontEnd.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CEGameData.h"
#include "CEData/LooksMenuOverlays.h"
#include "CEData/McmPresets.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEInputCodes.h"
#include "Engine/World.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	const FLinearColor MenuInk(0.86f, 0.93f, 0.80f);
	const FLinearColor MenuDim(0.45f, 0.52f, 0.42f);
	const FLinearColor MenuSelected(0.98f, 0.78f, 0.35f);
	constexpr float LabelWidth = 300.f;

	FSlateFontInfo MenuFont(int32 Size, const char* Style = "Regular") { return FCoreStyle::GetDefaultFontStyle(Style, Size); }

	TSharedRef<SWidget> Text(const FString& S, int32 Size, const FLinearColor& Color, bool bWrap = false)
	{
		return SNew(STextBlock).Text(FText::FromString(S)).Font(MenuFont(Size)).ColorAndOpacity(Color).AutoWrapText(bWrap);
	}

	/** Text read each time it's drawn (a script's string property: MCM's textFromStringProperty). */
	TSharedRef<SWidget> LiveText(TFunction<FString()> S, int32 Size, const FLinearColor& Color, bool bWrap = false)
	{
		return SNew(STextBlock).Text_Lambda([S] { return FText::FromString(S()); }).Font(MenuFont(Size)).ColorAndOpacity(Color).AutoWrapText(bWrap);
	}

	TSharedRef<SWidget> LiveButton(TFunction<FString()> Label, TFunction<void()> OnClick, int32 Size = 13, TFunction<bool()> Enabled = nullptr, FLinearColor Color = MenuInk)
	{
		return SNew(SButton)
			.ContentPadding(FMargin(10.f, 3.f))
			.IsEnabled_Lambda([Enabled] { return !Enabled || Enabled(); })
			.OnClicked_Lambda([OnClick] { OnClick(); return FReply::Handled(); })
			[
				SNew(STextBlock).Text_Lambda([Label] { return FText::FromString(Label()); }).Font(MenuFont(Size)).ColorAndOpacity(Color)
			];
	}

	TSharedRef<SWidget> Button(const FString& Label, TFunction<void()> OnClick, int32 Size = 13, TFunction<bool()> Enabled = nullptr, FLinearColor Color = MenuInk)
	{
		return SNew(SButton)
			.ContentPadding(FMargin(10.f, 3.f))
			.IsEnabled_Lambda([Enabled] { return !Enabled || Enabled(); })
			.OnClicked_Lambda([OnClick] { OnClick(); return FReply::Handled(); })
			[
				SNew(STextBlock).Text(FText::FromString(Label)).Font(MenuFont(Size)).ColorAndOpacity(Color)
			];
	}

	/** "Shift+Ctrl+F2" for a key code and MCM modifiers (1 Shift, 2 Ctrl, 4 Alt); "(none)" for none. */
	FString HotkeyName(int32 Code, int32 Modifiers)
	{
		if (Code <= 0) return TEXT("(none)");
		const FKey Key = CEWorld::KeyOfScanCode(Code);
		FString Name = Key.IsValid() ? Key.GetDisplayName().ToString() : FString::Printf(TEXT("key %d"), Code);
		if (Modifiers & 4) Name = TEXT("Alt+") + Name;
		if (Modifiers & 2) Name = TEXT("Ctrl+") + Name;
		if (Modifiers & 1) Name = TEXT("Shift+") + Name;
		return Name;
	}

	/** An MCM hotkey's key: click, then press the key to bind (with Shift / Ctrl / Alt held); Escape leaves it. */
	class SHotkeyBox : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SHotkeyBox) {}
		SLATE_END_ARGS()
		void Construct(const FArguments&, TFunction<FString()> InCurrent, TFunction<void(int32, int32)> InBind, bool bEnabled)
		{
			Current = MoveTemp(InCurrent);
			Bind = MoveTemp(InBind);
			ChildSlot
			[
				SNew(SButton).ContentPadding(FMargin(10.f, 3.f)).IsEnabled(bEnabled)
				.OnClicked_Lambda([this]
				{
					bWaiting = true;
					return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::SetDirectly);
				})
				[
					SNew(STextBlock).Font(MenuFont(13))
					.ColorAndOpacity_Lambda([this] { return FSlateColor(bWaiting ? MenuSelected : MenuInk); })
					.Text_Lambda([this] { return FText::FromString(bWaiting ? FString(TEXT("Press a key...")) : Current()); })
				]
			];
		}
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual void OnFocusLost(const FFocusEvent&) override { bWaiting = false; }
		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override
		{
			if (!bWaiting) return FReply::Unhandled();
			const FKey Key = Event.GetKey();
			if (Key == EKeys::Escape) { bWaiting = false; return FReply::Handled(); }
			// Wait for the key itself while only modifiers are down.
			if (Key == EKeys::LeftShift || Key == EKeys::RightShift || Key == EKeys::LeftControl || Key == EKeys::RightControl
				|| Key == EKeys::LeftAlt || Key == EKeys::RightAlt) return FReply::Handled();
			const int32 Code = CEWorld::ScanCodeOf(Key);
			if (Code <= 0) return FReply::Handled();
			const int32 Mods = (Event.IsShiftDown() ? 1 : 0) | (Event.IsControlDown() ? 2 : 0) | (Event.IsAltDown() ? 4 : 0);
			bWaiting = false;
			Bind(Code, Mods);
			return FReply::Handled();
		}
	private:
		TFunction<FString()> Current;
		TFunction<void(int32, int32)> Bind;
		bool bWaiting = false;
	};

	/** One "$Key": the mod's own translations, else the interface's (MCM's usual Interface/Translations files among them). */
	FString TranslateKey(const FCEGameData* Data, const TMap<FString, FString>* Own, const FString& Key)
	{
		if (const FString* Found = Own ? Own->Find(Key) : nullptr) return *Found;
		return Data ? Data->Translate(Key) : Key.RightChop(1);
	}

	/** "$Key" and "...${Key}..." translated. */
	FString Translated(const FCEGameData* Data, const FString& In, const TMap<FString, FString>* Own = nullptr)
	{
		if (!In.Contains(TEXT("$"))) return In;
		if (In.StartsWith(TEXT("$")) && !In.StartsWith(TEXT("${"))) return TranslateKey(Data, Own, In);
		FString Out;
		int32 i = 0;
		while (i < In.Len())
		{
			const int32 Start = In.Find(TEXT("${"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i);
			const int32 End = Start == INDEX_NONE ? INDEX_NONE : In.Find(TEXT("}"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Start);
			if (End == INDEX_NONE) { Out += In.Mid(i); break; }
			Out += In.Mid(i, Start - i);
			Out += TranslateKey(Data, Own, TEXT("$") + In.Mid(Start + 2, End - Start - 2));
			i = End + 1;
		}
		return Out;
	}

	/** MCM Settings Manager's own settings: where the slots are. */
	const TCHAR* PresetMod = TEXT("_MCMSettingsManager");
	const TCHAR* PresetSection = TEXT("MCMSettingsManager");

	/** Values as the menu shows them and as presets keep them: numbers compared as numbers. */
	bool SameValue(const FString& A, const FString& B)
	{
		if (A.Equals(B, ESearchCase::IgnoreCase)) return true;
		return A.IsNumeric() && B.IsNumeric() && FMath::IsNearlyEqual(FCString::Atod(*A), FCString::Atod(*B), 1e-4);
	}

	bool SameForm(const FString& McmForm, const FString& Plugin, uint32 Id)
	{
		FString P;
		uint32 I = 0;
		return CEData::ParseMcmForm(McmForm, P, I) && I == Id && P.Equals(Plugin, ESearchCase::IgnoreCase);
	}

	bool IsOn(const FString& Value) { return FCString::Atof(*Value) != 0.f || Value.Equals(TEXT("true"), ESearchCase::IgnoreCase); }

	/** Whether a control shows: its group conditions against the page's group switchers. */
	bool GroupsAllow(const FMcmControl& C, const TMap<int32, TFunction<bool()>>& Groups)
	{
		if (C.GroupCondition.IsEmpty()) return true;
		int32 On = 0;
		for (const int32 G : C.GroupCondition)
		{
			const TFunction<bool()>* Group = Groups.Find(G);
			if (Group && (*Group)()) ++On;
		}
		return C.bGroupConditionAll ? On == C.GroupCondition.Num() : On > 0;
	}
}

void FCEFrontEnd::LoadModSettings()
{
	if (bMcmLoaded) return;
	const TSharedPtr<const FCEGameData> Data = GetData();
	if (!Data) return;
	bMcmLoaded = true;
	TSet<FName> Plugins;
	for (const FLoadOrder::FEntry& Entry : Data->GetLoadOrder().GetEntries()) Plugins.Add(Entry.Name);
	int32 Skipped = 0;
	for (const FString& Path : Data->GetVfs().FindPaths(TEXT("mcm/config/"), TEXT("/config.json")))
	{
		TArray64<uint8> Bytes;
		FString Error, Json;
		if (!Data->GetVfs().ReadFile(Path, Bytes, Error)) continue;
		FFileHelper::BufferToString(Json, Bytes.GetData(), int32(Bytes.Num()));
		FMcmMod Mod;
		if (!CEData::ReadMcmConfig(Json, Mod, Error))
		{
			UE_LOG(LogCommonwealth, Warning, TEXT("Mod settings: %s: %s"), *Path, *Error);
			continue;
		}
		// As MCM does: only mods whose plugins are loaded.
		if (Mod.PluginRequirements.ContainsByPredicate([&Plugins](const FString& P) { return !Plugins.Contains(FName(*P)); })) { ++Skipped; continue; }
		if (!Mod.LanguageFile.IsEmpty())
		{
			FString Language = TEXT("en");
			FParse::Value(FCommandLine::Get(), TEXT("CELanguage="), Language);
			FString File = Mod.LanguageFile.Replace(TEXT("${LANGUAGE_CODE}"), *Language).Replace(TEXT("\\"), TEXT("/")).ToLower();
			while (File.StartsWith(TEXT("../")) || File.StartsWith(TEXT("/"))) File.RightChopInline(File.StartsWith(TEXT("/")) ? 1 : 3);
			TArray64<uint8> Text;
			if (Data->GetVfs().ReadFile(File, Text, Error)) CEData::ParseTranslations(TConstArrayView<uint8>(Text.GetData(), int32(Text.Num())), McmTranslations.FindOrAdd(Mod.ModName));
		}
		Mod.DisplayName = CEData::McmPlainText(Translated(Data.Get(), Mod.DisplayName, McmTranslations.Find(Mod.ModName)));
		McmMods.Add(MoveTemp(Mod));
	}
	McmMods.Sort([](const FMcmMod& A, const FMcmMod& B) { return A.DisplayName.Compare(B.DisplayName, ESearchCase::IgnoreCase) < 0; });
	UE_LOG(LogCommonwealth, Log, TEXT("Mod settings: %d mods (%d skipped: plugins not loaded)"), McmMods.Num(), Skipped);
}

void FCEFrontEnd::OpenMod(int32 Mod, int32 Page)
{
	UCEScriptSubsystem* Scripts = Owner.IsValid() && Owner->GetNetMode() != NM_Client ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (Scripts && McmMod != Mod && McmMods.IsValidIndex(McmMod)) Scripts->McmMenuEvent(McmMods[McmMod].ModName, false);
	if (Scripts && McmMod != Mod && McmMods.IsValidIndex(Mod)) Scripts->McmMenuEvent(McmMods[Mod].ModName, true);
	McmMod = Mod;
	McmPage = McmMods.IsValidIndex(Mod) ? FMath::Clamp(Page, 0, FMath::Max(McmMods[Mod].Pages.Num() - 1, 0)) : 0;
	Show(EScreen::ModSettings);
}

void FCEFrontEnd::ModSettingsBack()
{
	if (McmMods.IsValidIndex(McmMod)) OpenMod(INDEX_NONE, 0);
	else Show(EScreen::Pause);
}

bool FCEFrontEnd::ShowModSettings(const FString& ModName, int32 Page)
{
	LoadModSettings();
	const int32 Index = McmMods.IndexOfByPredicate([&](const FMcmMod& M) { return M.ModName.Equals(ModName, ESearchCase::IgnoreCase); });
	if (Index == INDEX_NONE && !ModName.IsEmpty()) return false;
	OpenMod(Index, Page);
	return true;
}

bool FCEFrontEnd::SetModSetting(const FString& ModName, const FString& Name, const FString& Value)
{
	LoadModSettings();
	UCEScriptSubsystem* Scripts = Owner.IsValid() && Owner->GetNetMode() != NM_Client ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	const FMcmMod* Mod = McmMods.FindByPredicate([&](const FMcmMod& M) { return M.ModName.Equals(ModName, ESearchCase::IgnoreCase); });
	if (!Scripts || !Mod) return false;
	for (const FMcmPage& Page : Mod->Pages)
	{
		for (const FMcmControl& C : Page.Controls)
		{
			if (!C.HasValue() || !(C.Id.Equals(Name, ESearchCase::IgnoreCase) || C.PropertyName.Equals(Name, ESearchCase::IgnoreCase) || C.Text.Equals(Name, ESearchCase::IgnoreCase))) continue;
			const FString Before = Scripts->McmGetValue(Mod->ModName, C);
			Scripts->McmSetValue(Mod->ModName, C, Value);
			UE_LOG(LogCommonwealth, Log, TEXT("mcmset %s %s: %s -> %s"), *Mod->ModName, *Name, *Before, *Scripts->McmGetValue(Mod->ModName, C));
			return true;
		}
	}
	return false;
}

TArray<FMcmPreset> FCEFrontEnd::GetMcmPresets()
{
	UCEScriptSubsystem* Scripts = Owner.IsValid() && Owner->GetNetMode() != NM_Client ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	return Scripts ? CEData::ReadMcmPresets(Scripts->McmSettings(PresetMod)) : TArray<FMcmPreset>();
}

int32 FCEFrontEnd::ApplyMcmPreset(int32 Slot)
{
	LoadModSettings();
	UCEScriptSubsystem* Scripts = Owner.IsValid() && Owner->GetNetMode() != NM_Client ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return -1;
	const TArray<FMcmPreset> Presets = GetMcmPresets();
	const FMcmPreset* Preset = Presets.FindByPredicate([Slot](const FMcmPreset& P) { return P.Slot == Slot; });
	if (!Preset) return -1;
	int32 Changed = 0, Same = 0, NotInstalled = 0, Hotkeys = 0, Obsolete = 0;
	for (const FMcmPresetNode& ModNode : Preset->Mods.Children)
	{
		const FMcmMod* Mod = McmMods.FindByPredicate([&](const FMcmMod& M) { return M.ModName.Equals(ModNode.Key, ESearchCase::IgnoreCase); });
		if (!Mod) { ++NotInstalled; continue; }
		auto FindControl = [Mod](TFunctionRef<bool(const FMcmControl&)> Match) -> const FMcmControl*
		{
			for (const FMcmPage& Page : Mod->Pages)
			{
				for (const FMcmControl& C : Page.Controls) if (C.HasValue() && Match(C)) return &C;
			}
			return nullptr;
		};
		// A value through its control when the menu has one (its action and events with it), else straight to where it lives.
		TArray<TPair<FString, FString>> LooseIni;
		auto Apply = [&](const FMcmControl* Control, const FMcmControl& Loose, const FString& Value)
		{
			const FMcmControl& C = Control ? *Control : Loose;
			const FString Current = Scripts->McmGetValue(Mod->ModName, C);
			// A script property the mod's menu no longer has and its scripts don't either (a preset from an older version).
			if (!Control && Current.IsEmpty() && C.SourceType.StartsWith(TEXT("PropertyValue"))) { ++Obsolete; return; }
			if (SameValue(Current, Value)) { ++Same; return; }
			++Changed;
			if (!Control && C.SourceType.StartsWith(TEXT("ModSetting"))) LooseIni.Emplace(C.Id, Value);
			else Scripts->McmSetValue(Mod->ModName, C, Value);
		};
		if (const FMcmPresetNode* Ini = ModNode.Find(TEXT("ini")))
		{
			for (const FMcmPresetNode& Section : Ini->Children)
			{
				for (const FMcmPresetNode& Setting : Section.Children)
				{
					const FString Id = Setting.Key + TEXT(":") + Section.Key;
					FMcmControl Loose;
					Loose.SourceType = Setting.bString ? TEXT("ModSettingString") : TEXT("ModSettingFloat");
					Loose.Id = Id;
					Apply(FindControl([&Id](const FMcmControl& C) { return C.SourceType.StartsWith(TEXT("ModSetting")) && C.Id.Equals(Id, ESearchCase::IgnoreCase); }), Loose, Setting.Value);
				}
			}
		}
		if (const FMcmPresetNode* Globals = ModNode.Find(TEXT("glb")))
		{
			for (const FMcmPresetNode& Plugin : Globals->Children)
			{
				for (const FMcmPresetNode& Global : Plugin.Children)
				{
					const uint32 Id = FParse::HexNumber(*Global.Key) & 0xFFFFFF;
					FMcmControl Loose;
					Loose.SourceType = TEXT("GlobalValue");
					Loose.SourceForm = Plugin.Key + TEXT("|") + Global.Key;
					Apply(FindControl([&](const FMcmControl& C) { return C.SourceType == TEXT("GlobalValue") && SameForm(C.SourceForm, Plugin.Key, Id); }), Loose, Global.Value);
				}
			}
		}
		if (const FMcmPresetNode* Properties = ModNode.Find(TEXT("prp")))
		{
			for (const FMcmPresetNode& Plugin : Properties->Children)
			{
				for (const FMcmPresetNode& Form : Plugin.Children)
				{
					const uint32 Id = FParse::HexNumber(*Form.Key) & 0xFFFFFF;
					for (const FMcmPresetNode& Property : Form.Children)
					{
						FMcmControl Loose;
						Loose.SourceType = Property.Value.Contains(TEXT(".")) ? TEXT("PropertyValueFloat") : TEXT("PropertyValueInt");
						Loose.SourceForm = Plugin.Key + TEXT("|") + Form.Key;
						Loose.PropertyName = Property.Key;
						Apply(FindControl([&](const FMcmControl& C)
						{
							return C.SourceType.StartsWith(TEXT("PropertyValue")) && C.PropertyName.Equals(Property.Key, ESearchCase::IgnoreCase) && SameForm(C.SourceForm, Plugin.Key, Id);
						}), Loose, Property.Value);
					}
				}
			}
		}
		// Hotkeys: "code;modifiers" by id.
		if (const FMcmPresetNode* Keys = ModNode.Find(TEXT("hot")))
		{
			const TMap<FString, FString> Bound = Scripts->McmHotkeys(Mod->ModName);
			for (const FMcmPresetNode& Key : Keys->Children)
			{
				FString Code, Mods;
				if (!Key.Value.Split(TEXT(";"), &Code, &Mods)) Code = Key.Value;
				const FString* Was = Bound.Find(Key.Key);
				const FString Now = FString::Printf(TEXT("%d;%d"), FCString::Atoi(*Code), FCString::Atoi(*Mods));
				if (Was && *Was == Now) { ++Same; continue; }
				Scripts->McmSetHotkey(Mod->ModName, Key.Key, FCString::Atoi(*Code), FCString::Atoi(*Mods));
				++Hotkeys;
			}
		}
		if (!LooseIni.IsEmpty()) Scripts->McmStoreSettings(Mod->ModName, LooseIni);
	}
	McmPresetStatus = FString::Printf(TEXT("Applied \"%s\": %d settings changed, %d already set%s%s."), *Preset->Name, Changed, Same,
		*FString::Printf(TEXT("%s%s"), NotInstalled ? *FString::Printf(TEXT(", %d mods not installed"), NotInstalled) : TEXT(""),
			Obsolete ? *FString::Printf(TEXT(", %d settings the installed mods no longer have"), Obsolete) : TEXT("")),
		Hotkeys ? *FString::Printf(TEXT(", %d hotkeys bound"), Hotkeys) : TEXT(""));
	UE_LOG(LogCommonwealth, Log, TEXT("Mod settings: slot %d: %s"), Slot, *McmPresetStatus);
	return Changed;
}

int32 FCEFrontEnd::SaveMcmPreset(int32 Slot, const FString& Name)
{
	LoadModSettings();
	UCEScriptSubsystem* Scripts = Owner.IsValid() && Owner->GetNetMode() != NM_Client ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	if (!Scripts) return 0;
	const TArray<FMcmPreset> Existing = GetMcmPresets();
	FMcmPreset Preset;
	Preset.Slot = Slot > 0 ? Slot : 1;
	while (Slot <= 0 && Existing.ContainsByPredicate([&Preset](const FMcmPreset& P) { return P.Slot == Preset.Slot; })) ++Preset.Slot;
	Preset.Name = Name.IsEmpty() ? FDateTime::Now().ToString(TEXT("Saved %Y-%m-%d %H:%M")) : Name;
	Preset.Time = FDateTime::UtcNow().ToUnixTimestamp();
	int32 Values = 0;
	for (const FMcmMod& Mod : McmMods)
	{
		FMcmPresetNode ModNode;
		ModNode.Key = Mod.ModName;
		ModNode.bObject = true;
		for (const FMcmPage& Page : Mod.Pages)
		{
			for (const FMcmControl& C : Page.Controls)
			{
				if (!C.HasValue()) continue;
				const FString Value = Scripts->McmGetValue(Mod.ModName, C);
				if (Value.IsEmpty() && !C.SourceType.EndsWith(TEXT("String"))) continue;
				FString Plugin;
				uint32 Id = 0;
				FMcmPresetNode* Leaf = nullptr;
				if (C.SourceType.StartsWith(TEXT("ModSetting")))
				{
					FString Setting, Section;
					if (!C.Id.Split(TEXT(":"), &Setting, &Section)) continue;
					Leaf = &ModNode.FindOrAdd(TEXT("ini")).FindOrAdd(Section).FindOrAdd(Setting);
					Leaf->bString = C.SourceType.EndsWith(TEXT("String"));
				}
				else if (CEData::ParseMcmForm(C.SourceForm, Plugin, Id))
				{
					FMcmPresetNode& Form = ModNode.FindOrAdd(C.SourceType == TEXT("GlobalValue") ? TEXT("glb") : TEXT("prp")).FindOrAdd(Plugin).FindOrAdd(FString::Printf(TEXT("%X"), Id));
					Leaf = C.SourceType == TEXT("GlobalValue") ? &Form : &Form.FindOrAdd(C.PropertyName);
				}
				if (!Leaf) continue;
				Leaf->bObject = false;
				Leaf->Value = Value;
				++Values;
			}
		}
		// Its hotkeys, "code;modifiers" by id.
		for (const TPair<FString, FString>& Bound : Scripts->McmHotkeys(Mod.ModName))
		{
			FMcmPresetNode& Leaf = ModNode.FindOrAdd(TEXT("hot")).FindOrAdd(Bound.Key);
			Leaf.bObject = false;
			Leaf.bString = true;
			Leaf.Value = Bound.Value;
			++Values;
		}
		if (!ModNode.Children.IsEmpty()) Preset.Mods.Children.Add(MoveTemp(ModNode));
	}
	Preset.Mods.bObject = true;
	// Over the slot's old parts, if it was longer.
	int32 OldParts = 0;
	const TMap<FString, FString>& Settings = Scripts->McmSettings(PresetMod);
	while (Settings.Contains(FString::Printf(TEXT("ssettingsslot%d_%d:%s"), Preset.Slot, OldParts, PresetSection).ToLower())) ++OldParts;
	TArray<TPair<FString, FString>> Lines = CEData::WriteMcmPreset(Preset, OldParts);
	for (TPair<FString, FString>& Line : Lines) Line.Key += FString(TEXT(":")) + PresetSection;
	Scripts->McmStoreSettings(PresetMod, Lines);
	McmPresetStatus = FString::Printf(TEXT("Saved %d settings from %d mods to slot %d (\"%s\")."), Values, Preset.Mods.Children.Num(), Preset.Slot, *Preset.Name);
	UE_LOG(LogCommonwealth, Log, TEXT("Mod settings: %s"), *McmPresetStatus);
	return Preset.Slot;
}

TSharedRef<SWidget> FCEFrontEnd::BuildModSettings()
{
	LoadModSettings();
	const TSharedPtr<const FCEGameData> Data = GetData();
	const bool bHost = Owner.IsValid() && Owner->GetNetMode() != NM_Client;
	TWeakObjectPtr<UCEScriptSubsystem> Scripts = Owner.IsValid() && bHost ? Owner->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
	// (Built as scripts have it now: MCM.RefreshMenu asks for it again; see Tick.)
	if (Scripts.IsValid()) McmRefreshSeen = Scripts->GetMcmRefreshCount();
	TSharedRef<SVerticalBox> Body = SNew(SVerticalBox);
	auto Row = [&Body](TSharedRef<SWidget> W) -> SVerticalBox::FSlot::FSlotArguments& { return Body->AddSlot().AutoHeight().Padding(0.f, 2.f)[W]; };
	FString Title = TEXT("MOD SETTINGS");
	TSharedRef<SHorizontalBox> Tabs = SNew(SHorizontalBox);

	if (!McmMods.IsValidIndex(McmMod))
	{
		if (McmMods.IsEmpty()) Row(Text(TEXT("No installed mod offers settings (MCM/Config/<mod>/config.json)."), 14, MenuDim, true));
		if (!bHost) Row(Text(TEXT("Mod settings belong to the host's game: you can't change them here."), 13, MenuDim, true));
		if (bHost)
		{
			// Saved sets of every mod's settings (MCM Settings Manager's slots: the modlist's presets and the player's).
			Row(SNew(SBox).Padding(0.f, 0.f, 0.f, 2.f)[Text(TEXT("Saved settings"), 16, MenuInk)]);
			for (const FMcmPreset& Preset : GetMcmPresets())
			{
				const int32 Slot = Preset.Slot;
				const FString When = Preset.Time > 0 ? FDateTime::FromUnixTimestamp(Preset.Time).ToString(TEXT("  (%Y-%m-%d)")) : FString();
				Row(SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)[Text(FString::Printf(TEXT("%d. %s%s - %d mods"), Slot, *Preset.Name, *When, Preset.Mods.Children.Num()), 13, MenuDim)]
					+ SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f)[Button(TEXT("Apply"), [this, Slot] { ApplyMcmPreset(Slot); Show(EScreen::ModSettings); })]
					+ SHorizontalBox::Slot().AutoWidth()[Button(TEXT("Save over"), [this, Slot, Name = Preset.Name] { SaveMcmPreset(Slot, Name); Show(EScreen::ModSettings); })]);
			}
			Row(SNew(SHorizontalBox) + SHorizontalBox::Slot().AutoWidth()[Button(TEXT("Save current settings to a new slot"), [this] { SaveMcmPreset(0, FString()); Show(EScreen::ModSettings); })]);
			if (!McmPresetStatus.IsEmpty()) Row(Text(McmPresetStatus, 13, MenuSelected, true));
			Row(SNew(SBox).Padding(0.f, 10.f, 0.f, 2.f)[Text(TEXT("Mods"), 16, MenuInk)]);
		}
		for (int32 i = 0; i < McmMods.Num(); ++i)
		{
			Row(SNew(SBox).Padding(0.f, 1.f)[Button(McmMods[i].DisplayName, [this, i] { OpenMod(i, 0); }, 15, [bHost] { return bHost; })]);
		}
	}
	else
	{
		const FMcmMod& Mod = McmMods[McmMod];
		const TMap<FString, FString>* Own = McmTranslations.Find(Mod.ModName);
		Title = Mod.DisplayName.ToUpper();
		// Page tabs (the landing content, if the mod has one, is the unnamed first page).
		for (int32 i = 0; i < Mod.Pages.Num(); ++i)
		{
			const FString Name = Mod.Pages[i].Name.IsEmpty() ? FString(TEXT("About")) : CEData::McmPlainText(Translated(Data.Get(), Mod.Pages[i].Name, Own));
			Tabs->AddSlot().AutoWidth().Padding(0.f, 0.f, 4.f, 0.f)[Button(Name, [this, i] { OpenMod(McmMod, i); }, 13, nullptr, i == McmPage ? MenuSelected : MenuInk)];
		}
		const FMcmPage* Page = Mod.Pages.IsValidIndex(McmPage) ? &Mod.Pages[McmPage] : nullptr;
		const FString ModName = Mod.ModName;
		// The page's group switchers: whether each group is shown.
		TMap<int32, TFunction<bool()>> Groups;
		if (Page)
		{
			for (const FMcmControl& C : Page->Controls)
			{
				if (C.GroupControl > 0 && C.HasValue())
				{
					Groups.Add(C.GroupControl, [Scripts, ModName, C] { return Scripts.IsValid() && IsOn(Scripts->McmGetValue(ModName, C)); });
				}
			}
		}
		int32 Unsupported = 0;
		for (const FMcmControl& Control : Page ? Page->Controls : TArray<FMcmControl>())
		{
			const FMcmControl C = Control;
			const FString Label = CEData::McmPlainText(Translated(Data.Get(), C.Text, Own));
			// (textFromStringProperty: the script's text as it is when drawn.)
			auto LiveLabel = [Scripts, C, Label]() -> FString { return C.HasScriptText() && Scripts.IsValid() ? CEData::McmPlainText(Scripts->McmGetText(C)) : Label; };
			const FString Help = CEData::McmPlainText(Translated(Data.Get(), C.Help, Own));
			auto Get = [Scripts, ModName, C] { return Scripts.IsValid() ? Scripts->McmGetValue(ModName, C) : FString(); };
			auto Set = [this, Scripts, ModName, C](const FString& Value)
			{
				if (!Scripts.IsValid()) return;
				Scripts->McmSetValue(ModName, C, Value);
				if (C.bRefreshMenu) Show(EScreen::ModSettings);
			};
			// A label, then the control's own part.
			auto Line = [&](TSharedRef<SWidget> Value) -> TSharedRef<SWidget>
			{
				return SNew(SHorizontalBox).ToolTipText(FText::FromString(Help))
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(SBox).WidthOverride(LabelWidth)[C.HasScriptText() ? LiveText(LiveLabel, 13, MenuDim, true) : Text(Label, 13, MenuDim, true)]]
					+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(8.f, 0.f, 0.f, 0.f)[Value];
			};
			// Steps through Count values: < value > (and << >> by ten).
			auto Stepper = [&](int32 Count, TFunction<int32()> Current, TFunction<FString(int32)> NameOf, TFunction<void(int32)> Choose) -> TSharedRef<SWidget>
			{
				auto Step = [Count, Current, Choose](int32 By) { Choose(FMath::Clamp(FMath::Max(Current(), 0) + By, 0, Count - 1)); };
				TSharedRef<SHorizontalBox> Box = SNew(SHorizontalBox);
				if (Count > 12) Box->AddSlot().AutoWidth().Padding(1.f)[Button(TEXT("<<"), [Step] { Step(-10); }, 12, [bHost] { return bHost; })];
				Box->AddSlot().AutoWidth().Padding(1.f)[Button(TEXT("<"), [Step] { Step(-1); }, 12, [bHost] { return bHost; })];
				Box->AddSlot().FillWidth(1.f).VAlign(VAlign_Center).HAlign(HAlign_Center).Padding(6.f, 0.f)
				[
					SNew(STextBlock).Font(MenuFont(13)).ColorAndOpacity(MenuInk)
					.Text_Lambda([Current, NameOf, Count] { const int32 At = Current(); return FText::FromString(At >= 0 && At < Count ? NameOf(At) : FString(TEXT("?"))); })
				];
				Box->AddSlot().AutoWidth().Padding(1.f)[Button(TEXT(">"), [Step] { Step(1); }, 12, [bHost] { return bHost; })];
				if (Count > 12) Box->AddSlot().AutoWidth().Padding(1.f)[Button(TEXT(">>"), [Step] { Step(10); }, 12, [bHost] { return bHost; })];
				return SNew(SBox).WidthOverride(260.f)[Box];
			};
			TSharedPtr<SWidget> W;
			const FString Type = C.Type.ToLower();
			if (Type == TEXT("section")) W = SNew(SBox).Padding(0.f, 12.f, 0.f, 2.f)[C.HasScriptText() ? LiveText(LiveLabel, 16, MenuInk) : Text(Label, 16, MenuInk)];
			else if (Type == TEXT("text")) W = C.HasScriptText() ? LiveText(LiveLabel, 13, MenuInk, true) : Text(Label, 13, MenuInk, true);
			else if (Type == TEXT("spacer")) W = SNew(SBox).HeightOverride(10.f);
			else if (Type == TEXT("image") || Type == TEXT("hiddenswitcher")) continue;
			else if (Type == TEXT("switcher") || Type == TEXT("checkbox"))
			{
				W = Line(Stepper(2, [Get] { return IsOn(Get()) ? 1 : 0; }, [](int32 i) { return FString(i ? TEXT("ON") : TEXT("OFF")); },
					[Set](int32 i) { Set(i ? TEXT("1") : TEXT("0")); }));
			}
			else if (Type == TEXT("slider"))
			{
				const float Step = C.Step > 0.f ? C.Step : 1.f;
				const int32 Count = FMath::Clamp(FMath::FloorToInt((C.Max - C.Min) / Step + 0.5f) + 1, 1, 100000);
				const bool bInt = C.SourceType.EndsWith(TEXT("Int")) || (FMath::IsNearlyEqual(Step, FMath::RoundToFloat(Step)) && FMath::IsNearlyEqual(C.Min, FMath::RoundToFloat(C.Min)));
				auto ValueAt = [C, Step, bInt](int32 i)
				{
					const float V = C.Min + i * Step;
					return bInt ? FString::FromInt(FMath::RoundToInt(V)) : FString::SanitizeFloat(FMath::RoundToFloat(V * 1000.f) / 1000.f);
				};
				W = Line(Stepper(Count, [Get, C, Step] { const FString V = Get(); return V.IsEmpty() ? -1 : FMath::RoundToInt((FCString::Atof(*V) - C.Min) / Step); },
					ValueAt, [Set, ValueAt](int32 i) { Set(ValueAt(i)); }));
			}
			else if (Type == TEXT("dropdown") || Type == TEXT("stepper"))
			{
				TArray<FString> Choices;
				for (const FString& O : C.Options) Choices.Add(CEData::McmPlainText(Translated(Data.Get(), O, Own)));
				if (Choices.IsEmpty()) Choices.Add(TEXT("-"));
				W = Line(Stepper(Choices.Num(), [Get] { const FString V = Get(); return V.IsEmpty() ? -1 : FCString::Atoi(*V); },
					[Choices](int32 i) { return Choices[i]; }, [Set](int32 i) { Set(FString::FromInt(i)); }));
			}
			else if (Type == TEXT("textinput") || Type == TEXT("textinputint") || Type == TEXT("textinputfloat"))
			{
				W = Line(SNew(SBox).WidthOverride(260.f)
					[
						SNew(SEditableTextBox).Font(MenuFont(13)).IsEnabled(bHost)
						.Text_Lambda([Get] { return FText::FromString(Get()); })
						.OnTextCommitted_Lambda([Set](const FText& T, ETextCommit::Type How) { if (How != ETextCommit::OnCleared) Set(T.ToString()); })
					]);
			}
			else if (Type == TEXT("button"))
			{
				W = SNew(SHorizontalBox).ToolTipText(FText::FromString(Help))
					+ SHorizontalBox::Slot().AutoWidth()
					[
						LiveButton(LiveLabel, [this, Scripts, C] { if (Scripts.IsValid()) { Scripts->McmRunAction(C, FString()); if (C.bRefreshMenu) Show(EScreen::ModSettings); } }, 13, [bHost] { return bHost; })
					];
			}
			else if (Type == TEXT("hotkey"))
			{
				auto Current = [Scripts, ModName, C]
				{
					const FString* Bound = nullptr;
					TMap<FString, FString> All = Scripts.IsValid() ? Scripts->McmHotkeys(ModName) : TMap<FString, FString>();
					Bound = All.Find(C.Id);
					FString Code, Mods;
					return Bound && Bound->Split(TEXT(";"), &Code, &Mods) ? HotkeyName(FCString::Atoi(*Code), FCString::Atoi(*Mods)) : FString(TEXT("(none)"));
				};
				auto Bind = [Scripts, ModName, C](int32 Code, int32 Mods) { if (Scripts.IsValid()) Scripts->McmSetHotkey(ModName, C.Id, Code, Mods); };
				W = Line(SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().Padding(1.f)[SNew(SHotkeyBox, Current, Bind, bHost)]
					+ SHorizontalBox::Slot().AutoWidth().Padding(4.f, 1.f)[Button(TEXT("Clear"), [Bind] { Bind(0, 0); }, 12, [bHost] { return bHost; })]);
			}
			else
			{
				// Positioners and other controls need the game's own HUD plumbing.
				++Unsupported;
				W = Line(Text(FString::Printf(TEXT("(%s: not available here)"), *C.Type), 12, MenuDim));
			}
			if (!C.GroupCondition.IsEmpty())
			{
				W = SNew(SBox).Visibility_Lambda([C, Groups] { return GroupsAllow(C, Groups) ? EVisibility::Visible : EVisibility::Collapsed; })[W.ToSharedRef()];
			}
			Row(W.ToSharedRef());
		}
		if (!bHost) Body->InsertSlot(0).AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[Text(TEXT("These are the host's settings: only they can change them."), 13, MenuDim, true)];
	}

	return SNew(SBorder)
		.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.012f, 0.016f, 0.012f, 0.94f))
		.HAlign(HAlign_Fill).VAlign(VAlign_Fill)
		[
			SNew(SOverlay)
			+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Fill).Padding(60.f, 50.f, 60.f, 40.f)
			[
				SNew(SBox).WidthOverride(900.f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[SNew(STextBlock).Text(FText::FromString(Title)).Font(MenuFont(28, "Bold")).ColorAndOpacity(MenuInk)]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)[SNew(SScrollBox).Orientation(Orient_Horizontal) + SScrollBox::Slot()[Tabs]]
					+ SVerticalBox::Slot().FillHeight(1.f)[SNew(SScrollBox) + SScrollBox::Slot()[Body]]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 12.f, 0.f, 0.f).HAlign(HAlign_Left)
					[
						Button(McmMods.IsValidIndex(McmMod) ? TEXT("Back to mods") : TEXT("Back"), [this] { ModSettingsBack(); }, 16)
					]
				]
			]
		];
}
