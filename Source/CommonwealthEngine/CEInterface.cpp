// SPDX-License-Identifier: MIT
#include "CEInterface.h"

#include "CEData/ItemRecords.h"
#include "CEData/Mo2Instance.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEUI/SwfInstance.h"
#include "CEUI/SwfView.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEItemEdit.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CESettings.h"
#include "CommonwealthEngine.h"
#include "Engine/GameInstance.h"
#include "HAL/PlatformProcess.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace CEInterface
{
	namespace
	{
		TWeakPtr<const FCEGameData> LibraryData;
		TSharedPtr<CEUI::FSwfLibrary> Library;

		/** [Section] Key=Value lines of the user's Fallout4Prefs.ini (the MO2 profile's, else My Games'). */
		const TMap<FString, FString>& Prefs()
		{
			static TMap<FString, FString> Values;
			static bool bRead = false;
			if (bRead) return Values;
			bRead = true;
			TArray<FString> Candidates;
			const FCEGameData::FSource Source = FCEGameData::FSource::FromCommandLineOrTestData();
			FMo2Instance Instance;
			FString Error;
			if (Source.IsSet() && Source.Open(Instance, Error))
			{
				Candidates.Add(FPaths::Combine(Instance.ProfileDir, TEXT("Fallout4Prefs.ini")));
			}
			Candidates.Add(FPaths::Combine(FPlatformProcess::UserDir(), TEXT("My Games/Fallout4/Fallout4Prefs.ini")));
			for (const FString& Path : Candidates)
			{
				TArray<FString> Lines;
				if (!FFileHelper::LoadFileToStringArray(Lines, *Path)) continue;
				FString Section;
				for (const FString& Raw : Lines)
				{
					const FString Line = Raw.TrimStartAndEnd();
					if (Line.StartsWith(TEXT("[")))
					{
						Section = Line.Mid(1, Line.Len() - 2).ToLower();
						continue;
					}
					FString Key, Value;
					if (Line.Split(TEXT("="), &Key, &Value)) Values.Add(Section + TEXT(":") + Key.TrimEnd().ToLower(), Value.TrimStart());
				}
				UE_LOG(LogCommonwealth, Log, TEXT("Interface colours from %s"), *Path);
				break;
			}
			return Values;
		}

		float Pref(const TCHAR* Key, float Default)
		{
			const FString* V = Prefs().Find(Key);
			return V ? FCString::Atof(**V) : Default;
		}
	}

	TSharedPtr<CEUI::FSwfLibrary> GetLibrary(UGameInstance* Instance)
	{
		UCEWorldSubsystem* World = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
		if (!Data)
		{
			return nullptr;
		}
		if (Library && LibraryData.Pin() == Data)
		{
			return Library;
		}
		TWeakPtr<const FCEGameData> Weak = Data;
		Library = MakeShared<CEUI::FSwfLibrary>([Weak](const FString& Path, TArray<uint8>& Out)
		{
			const TSharedPtr<const FCEGameData> Pinned = Weak.Pin();
			TArray64<uint8> Bytes;
			FString ReadError;
			if (!Pinned || !Pinned->GetVfs().ReadFile(Path, Bytes, ReadError) || Bytes.Num() > MAX_int32) return false;
			Out = TArray<uint8>(Bytes.GetData(), int32(Bytes.Num()));
			return true;
		});
		LibraryData = Data;
		FString Language = TEXT("en");
		FParse::Value(FCommandLine::Get(), TEXT("CELanguage="), Language);
		Library->LoadInterfaceConfig(Language);
		Library->AddTranslations(Data->GetTranslations());
		return Library;
	}

	namespace
	{
		/** A colour choice's HUD and Pip-Boy colours (sRGB 0..1); null for the game's settings (FCESettings::InterfaceColour). */
		const FLinearColor* PresetColour(bool bPipBoy)
		{
			// Fallout green: the game's shipped Fallout4Prefs.ini (iHUDColor 18,255,21; fPipboyEffectColor 0.08,1,0.09).
			static const FLinearColor Green[2] = { FLinearColor(18.f / 255.f, 1.f, 21.f / 255.f, 1.f), FLinearColor(0.08f, 1.f, 0.09f, 1.f) };
			static const FLinearColor Amber(1.f, 0.71f, 0.2f, 1.f), Blue(0.18f, 0.8f, 1.f, 1.f), White(0.97f, 0.97f, 0.97f, 1.f);
			switch (FCESettings::Get().InterfaceColour)
			{
			case 1: return nullptr;
			case 2: return &Amber;
			case 3: return &Blue;
			case 4: return &White;
			default: return &Green[bPipBoy ? 1 : 0];
			}
		}
	}

	FLinearColor GetHudColor()
	{
		if (const FLinearColor* Preset = PresetColour(false)) return *Preset;
		return FLinearColor(Pref(TEXT("interface:ihudcolorr"), 18.f) / 255.f, Pref(TEXT("interface:ihudcolorg"), 255.f) / 255.f,
			Pref(TEXT("interface:ihudcolorb"), 21.f) / 255.f, 1.f);
	}

	FLinearColor GetPipBoyColor()
	{
		if (const FLinearColor* Preset = PresetColour(true)) return *Preset;
		return FLinearColor(Pref(TEXT("pipboy:fpipboyeffectcolorr"), 0.08f), Pref(TEXT("pipboy:fpipboyeffectcolorg"), 1.f),
			Pref(TEXT("pipboy:fpipboyeffectcolorb"), 0.09f), 1.f);
	}

	float GetHudShadow()
	{
		const uint8 Shadow = FCESettings::Get().HudShadow;
		return Shadow == 0 ? 0.f : Shadow == 1 ? 0.45f : 0.8f;
	}
}

FString CEInterface::WithoutTags(FString Name)
{
	Name.TrimStartAndEndInline();
	while (Name.StartsWith(TEXT("[")) || Name.StartsWith(TEXT("(")) || Name.StartsWith(TEXT("{")))
	{
		const TCHAR Close = Name[0] == '[' ? ']' : Name[0] == '(' ? ')' : '}';
		int32 End;
		if (!Name.FindChar(Close, End) || End + 1 >= Name.Len()) break;
		Name = Name.Mid(End + 1).TrimStart();
	}
	// "{{{...}}}" anywhere (FIS puts the components at the end).
	for (int32 Open = Name.Find(TEXT("{{{")); Open != INDEX_NONE; Open = Name.Find(TEXT("{{{")))
	{
		const int32 Close = Name.Find(TEXT("}}}"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Open);
		if (Close == INDEX_NONE) break;
		Name = (Name.Left(Open) + Name.Mid(Close + 3)).TrimStartAndEnd();
	}
	return Name;
}

FString CEInterface::PlainFromHtml(FString Text)
{
	Text.ReplaceInline(TEXT("<br>"), TEXT("\n"), ESearchCase::IgnoreCase);
	Text.ReplaceInline(TEXT("<br/>"), TEXT("\n"), ESearchCase::IgnoreCase);
	Text.ReplaceInline(TEXT("</p>"), TEXT("\n"), ESearchCase::IgnoreCase);
	// (Every tag out, quoted attributes and all: <font face='$HandwrittenFont'>.)
	FString Plain;
	Plain.Reserve(Text.Len());
	for (int32 i = 0, Depth = 0; i < Text.Len(); ++i)
	{
		if (Text[i] == TEXT('<')) ++Depth;
		else if (Text[i] == TEXT('>') && Depth > 0) --Depth;
		else if (Depth == 0) Plain.AppendChar(Text[i]);
	}
	Plain.ReplaceInline(TEXT("&lt;"), TEXT("<"));
	Plain.ReplaceInline(TEXT("&gt;"), TEXT(">"));
	Plain.ReplaceInline(TEXT("&quot;"), TEXT("\""));
	Plain.ReplaceInline(TEXT("&nbsp;"), TEXT(" "));
	Plain.ReplaceInline(TEXT("&amp;"), TEXT("&"));
	Plain.ReplaceInline(TEXT("\r"), TEXT(""));
	return Plain;
}

bool CEInterface::IsLegendary(const TSharedPtr<const FCEGameData>& DataPtr, const FFormKey& Item, TConstArrayView<FFormKey> Attached)
{
	if (!DataPtr || Item.IsNull()) return false;
	const FCEGameData& Data = *DataPtr;
	// (Menus ask for every row they show: what each mod and each item's defaults say is kept, for the game data they
	// were read from and while scripts' edits to items and records stay as they were.)
	static TWeakPtr<const FCEGameData> FilledFor;
	static int32 FilledItemEdits = -1, FilledRecordEdits = -1;
	static TMap<FFormKey, bool> ModAnswers;
	static TMap<FFormKey, bool> ItemAnswers;
	const int32 ItemEdits = CEWorld::GetBaseItemEditRevision();
	const int32 RecordEdits = CEWorld::GetRecordEditRevision();
	if (FilledFor.Pin() != DataPtr || FilledItemEdits != ItemEdits || FilledRecordEdits != RecordEdits)
	{
		ModAnswers.Reset();
		ItemAnswers.Reset();
		FilledFor = DataPtr;
		FilledItemEdits = ItemEdits;
		FilledRecordEdits = RecordEdits;
	}
	auto IsLegendaryMod = [&Data](const FFormKey& Mod)
	{
		if (Mod.IsNull()) return false;
		if (const bool* Known = ModAnswers.Find(Mod)) return *Known;
		bool bLegendary = false;
		FRecordData R;
		FRecordData Point;
		FString Error;
		FObjectModInfo Info;
		if (Data.GetDatabase().Read(Mod, R, Error) && CEData::DecodeObjectMod(R, Info) && !Info.AttachPoint.IsNull()
			&& Data.GetDatabase().Read(Info.AttachPoint, Point, Error))
		{
			bLegendary = Point.GetString(CEData::MakeTag("EDID")).Contains(TEXT("Legendary"));
		}
		if (ModAnswers.Num() > 8192) ModAnswers.Reset();
		ModAnswers.Add(Mod, bLegendary);
		return bLegendary;
	};
	for (const FFormKey& Mod : Attached)
	{
		if (IsLegendaryMod(Mod)) return true;
	}
	// Its own defaults (a named unique's legendary comes with it).
	if (const bool* Known = ItemAnswers.Find(Item)) return *Known;
	bool bDefault = false;
	FItemRecordInfo Info;
	if (CEWorld::ReadItem(Data, Item, Info) && Info.IsEquippable())
	{
		for (const FFormKey& Mod : Info.DefaultMods)
		{
			if (IsLegendaryMod(Mod)) { bDefault = true; break; }
		}
	}
	if (ItemAnswers.Num() > 8192) ItemAnswers.Reset();
	ItemAnswers.Add(Item, bDefault);
	return bDefault;
}

void CEInterface::PlaceEntryIcons(const CEUI::SSwfView& View, const CEUI::FSwfNode& Text, float Gap, TConstArrayView<CEUI::FSwfNode*> Icons)
{
	const CEUI::FSwfMatrix& M = Text.GetMatrix();
	const FBox2f Field = Text.GetLocalBounds(true);
	float Line = View.MeasureText(Text);
	if (Field.bIsValid) Line = FMath::Min(Line, Field.GetSize().X);
	float X = M.TX + Line * M.ScaleX() + Gap;
	for (CEUI::FSwfNode* Icon : Icons)
	{
		if (!Icon || !Icon->IsVisible()) continue;
		Icon->SetPosition(FVector2f(X, Icon->GetMatrix().TY));
		const FBox2f Bounds = Icon->GetLocalBounds(true);
		X += (Bounds.bIsValid ? Bounds.GetSize().X * Icon->GetScale().X : 0.f) * 0.5f + 10.f;
	}
}
