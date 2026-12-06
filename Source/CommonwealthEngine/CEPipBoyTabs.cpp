// SPDX-License-Identifier: MIT
#include "CEPipBoyTabs.h"
#include "CommonwealthEngine.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEGameData.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<bool> CVarPipTabsShowAll(TEXT("ce.PipBoy.TabsShowAll"), false, TEXT("Debug: Pipboy Tabs lists show every entry, their filters ignored."));

	FString Language()
	{
		FString L = TEXT("en");
		FParse::Value(FCommandLine::Get(), TEXT("CELanguage="), L);
		return L.ToLower();
	}

	/** "Plugin.esp|FormID" (the ID within that plugin). */
	FFormKey ParseForm(const FString& Text)
	{
		FString Plugin, Id;
		if (!Text.Split(TEXT("|"), &Plugin, &Id)) return FFormKey();
		Plugin.TrimStartAndEndInline();
		Id.TrimStartAndEndInline();
		if (Plugin.IsEmpty() || Id.IsEmpty()) return FFormKey();
		return FFormKey(FName(*Plugin), uint32(FCString::Strtoui64(*Id, nullptr, 16)) & 0xFFFFFFu);
	}

	struct FCache
	{
		TWeakPtr<const FCEGameData> For;
		const FCEGameData* Raw = nullptr;
		TArray<CEPipBoyTabs::FTab> Tabs;
	};
	FCache& Cache()
	{
		static FCache C;
		return C;
	}

	const TArray<CEPipBoyTabs::FTab>& LoadTabs(const FCEGameData& Data)
	{
		FCache& C = Cache();
		if (C.Raw == &Data) return C.Tabs;
		C.Raw = &Data;
		C.Tabs.Reset();
		if (!Data.HasF4sePlugin(TEXT("PipboyTabs.dll"))) return C.Tabs;
		const FString Lang = Language();
		TArray<FString> Files = Data.GetVfs().FindPaths(TEXT("pbt/"), TEXT(".ini"));
		Files.Sort();
		for (const FString& File : Files)
		{
			TArray64<uint8> Bytes;
			FString Error, Text;
			if (!Data.GetVfs().ReadFile(File, Bytes, Error) || Bytes.IsEmpty()) continue;
			FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
			TMap<FString, FString> Ini;
			FCEGameData::ParseIni(Text, Ini);
			auto Get = [&Ini](const TCHAR* Key) { const FString* V = Ini.Find(FString(TEXT("main.")) + FString(Key).ToLower()); return V ? *V : FString(); };
			auto Localized = [&Get, &Lang](const TCHAR* Key)
			{
				const FString Own = Get(*FString::Printf(TEXT("%s_%s"), Key, *Lang));
				return Own.IsEmpty() ? Get(Key) : Own;
			};
			CEPipBoyTabs::FTab Tab;
			Tab.Id = Get(TEXT("UniqueID"));
			Tab.Name = Data.Translate(Localized(TEXT("TabName")));
			const FString Type = Get(TEXT("TabType")), Page = Get(TEXT("PageNumberToInsert"));
			Tab.Type = Type.IsEmpty() ? 1 : FCString::Atoi(*Type);
			Tab.Page = Page.IsEmpty() ? -1 : FCString::Atoi(*Page);
			Tab.bListOnly = FCString::Atoi(*Get(TEXT("ShowListOnly"))) != 0;
			Tab.First = ParseForm(Get(TEXT("FirstList")));
			Tab.Second = ParseForm(Get(TEXT("SecondList")));
			Tab.Filter = ParseForm(Get(TEXT("FilterList")));
			Tab.MaxValues = ParseForm(Get(TEXT("MaxValueList")));
			if (const FString P = Get(TEXT("Precision")); !P.IsEmpty()) Tab.Precision = FCString::Atoi(*P);
			Localized(TEXT("StringArray")).ParseIntoArray(Tab.Strings, TEXT("|"), false);
			for (FString& S : Tab.Strings) S = Data.Translate(S.TrimStartAndEnd());
			// (Type 0 is LevelUpMenuEx's skills page, which the DLL builds itself from perks: not one described here.)
			if (Tab.Id.IsEmpty() && Tab.Name.IsEmpty()) continue; // (the mod's own SampleIni.ini, every field blank)
			if (Tab.Id.IsEmpty() || Tab.Name.IsEmpty() || Tab.First.IsNull() || (Tab.Page != 0 && Tab.Page != 2) || Tab.Type < 1 || Tab.Type > 3)
			{
				UE_LOG(LogCommonwealth, Warning, TEXT("Pipboy Tabs: %s left out (needs UniqueID, TabName, FirstList, a page of 0 or 2, a type of 1-3)"), *File);
				continue;
			}
			UE_LOG(LogCommonwealth, Log, TEXT("Pipboy Tabs: %s \"%s\" (type %d) on the %s page"), *Tab.Id, *Tab.Name, Tab.Type, Tab.Page == 0 ? TEXT("STAT") : TEXT("DATA"));
			C.Tabs.Add(MoveTemp(Tab));
		}
		// LevelUpMenuEx's skills, where a mod gives it some: the page Pipboy Tabs keeps type 0 for, first on STAT.
		if (Data.HasF4sePlugin(TEXT("PRKF.dll")))
		{
			CEPipBoyTabs::FTab Skills;
			Skills.Id = TEXT("PBT_SKILLS");
			Skills.Type = 0;
			Skills.Page = 0;
			TArray<FString> Prkf = Data.GetVfs().FindPaths(TEXT("prkf/"), TEXT(".ini"));
			Prkf.Sort();
			for (const FString& File : Prkf)
			{
				TArray64<uint8> Bytes;
				FString Error, Text;
				if (!Data.GetVfs().ReadFile(File, Bytes, Error) || Bytes.IsEmpty()) continue;
				FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
				TMap<FString, FString> Ini;
				FCEGameData::ParseIni(Text, Ini);
				const FString* List = Ini.Find(TEXT("main.skillslist"));
				const FFormKey Key = List ? ParseForm(*List) : FFormKey();
				if (Key.IsNull()) continue;
				if (Skills.First.IsNull()) Skills.First = Key; else Skills.MoreFirst.AddUnique(Key);
				if (const FString* Max = Ini.Find(TEXT("main.overridemaxskillsvalue"))) Skills.FixedMax = FMath::Max(Skills.FixedMax, FCString::Atoi(**Max));
			}
			if (!Skills.First.IsNull())
			{
				const FString Name = Data.Translate(TEXT("$PBT_SKILLS"));
				Skills.Name = Name.StartsWith(TEXT("$")) ? FString(TEXT("SKILLS")) : Name;
				UE_LOG(LogCommonwealth, Log, TEXT("Pipboy Tabs: LevelUpMenuEx skills tab (%d lists) on the STAT page"), 1 + Skills.MoreFirst.Num());
				C.Tabs.Insert(MoveTemp(Skills), 0);
			}
		}
		return C.Tabs;
	}

	TArray<FFormKey> ListOf(const FFormDatabase& Db, const FFormKey& List)
	{
		TArray<FFormKey> Out;
		FRecordData R;
		FString Error;
		if (List.IsNull() || !Db.Read(List, R, Error)) return Out;
		for (int32 i = 0; i < R.Count(CEData::MakeTag("LNAM")); ++i)
		{
			const TConstArrayView<uint8> Bytes = R.Get(CEData::MakeTag("LNAM"), i);
			uint32 Id = 0;
			if (Bytes.Num() >= 4) FMemory::Memcpy(&Id, Bytes.GetData(), 4);
			Out.Add(Id ? R.ResolveFormId(Id) : FFormKey());
		}
		return Out;
	}

	FString EditorIdOf(const FRecordData& R)
	{
		const TConstArrayView<uint8> E = R.Get(CEData::MakeTag("EDID"));
		FString Out;
		for (const uint8 C : E) { if (!C) break; Out.AppendChar(TCHAR(C)); }
		return Out;
	}
}

TArray<const CEPipBoyTabs::FTab*> CEPipBoyTabs::TabsFor(const FCEGameData& Data, int32 Page)
{
	TArray<const FTab*> Out;
	for (const FTab& T : LoadTabs(Data)) if (T.Page == Page) Out.Add(&T);
	return Out;
}

TArray<CEPipBoyTabs::FRow> CEPipBoyTabs::RowsOf(const FCEGameData& Data, const FTab& Tab, TFunctionRef<float(const FFormKey&, bool)> ValueOf)
{
	TArray<FRow> Rows;
	const FFormDatabase& Db = Data.GetDatabase();
	TArray<FFormKey> First = ListOf(Db, Tab.First);
	for (const FFormKey& More : Tab.MoreFirst) First.Append(ListOf(Db, More));
	const TArray<FFormKey> Second = ListOf(Db, Tab.Second), Filter = ListOf(Db, Tab.Filter), Max = ListOf(Db, Tab.MaxValues);
	const uint32 Avif = CEData::MakeTag("AVIF"), Glob = CEData::MakeTag("GLOB");
	auto Value = [&Db, &ValueOf, Avif, Glob](const FFormKey& Form, bool& bHas)
	{
		FRecordData R;
		FString Error;
		bHas = !Form.IsNull() && Db.Read(Form, R, Error) && (R.Type == Avif || R.Type == Glob);
		return bHas ? ValueOf(Form, R.Type == Avif) : 0.f;
	};
	auto Number = [&Tab](float V) { return Tab.Precision > 0 ? FString::Printf(TEXT("%.*f"), Tab.Precision, V) : FString::FromInt(FMath::RoundToInt(V)); };
	for (int32 i = 0; i < First.Num(); ++i)
	{
		FRecordData R;
		FString Error;
		if (First[i].IsNull() || !Db.Read(First[i], R, Error)) continue;
		// Hidden until its flag says otherwise (undiscovered factions, mutations not had).
		bool bHasFilter = false;
		const float Flag = Filter.IsValidIndex(i) ? Value(Filter[i], bHasFilter) : 1.f;
		if (bHasFilter && FMath::RoundToInt(Flag) == 0 && !CVarPipTabsShowAll.GetValueOnGameThread()) continue;
		FRow Row;
		Row.bMarked = bHasFilter && FMath::RoundToInt(Flag) == 2;
		const FString EditorId = EditorIdOf(R);
		Row.Text = Data.GetText(R, CEData::MakeTag("FULL"));
		Row.Description = Data.GetText(R, CEData::MakeTag("DESC"));
		if (R.Type == Glob)
		{
			// A global's words are the second list's entry at its place (a message, usually).
			FRecordData S;
			if (Second.IsValidIndex(i) && !Second[i].IsNull() && Db.Read(Second[i], S, Error))
			{
				Row.Text = Data.GetText(S, CEData::MakeTag("FULL"));
				Row.Description = Data.GetText(S, CEData::MakeTag("DESC"));
			}
			if (Row.Text.IsEmpty()) Row.Text = EditorId;
		}
		if (Row.Text.IsEmpty()) Row.Text = EditorId;
		bool bHasValue = false;
		const float V = Tab.Type == 3 ? 0.f : Value(First[i], bHasValue);
		if (bHasValue)
		{
			if (Tab.Type == 2) Row.Value = Tab.Strings.IsValidIndex(FMath::RoundToInt(V)) ? Tab.Strings[FMath::RoundToInt(V)] : Number(V);
			else if (R.Type == Avif || Max.IsValidIndex(i))
			{
				bool bHasMax = false;
				const float M = Max.IsValidIndex(i) ? Value(Max[i], bHasMax) : 0.f;
				Row.Value = bHasMax ? FString::Printf(TEXT("%s/%s"), *Number(V), *Number(M))
					: Tab.FixedMax > 0 ? FString::Printf(TEXT("%s/%d"), *Number(V), Tab.FixedMax) : Number(V);
			}
		}
		// Its Vault Boy, by the entry's editor ID, where the mod put one.
		for (const TCHAR* Folder : { TEXT("AVIFs"), TEXT("Perks") })
		{
			const FString Path = FString::Printf(TEXT("Interface/Components/VaultBoys/%s/%s.swf"), Folder, *EditorId);
			if (!EditorId.IsEmpty() && Data.GetVfs().Exists(Path)) { Row.Picture = Path; break; }
		}
		Rows.Add(MoveTemp(Row));
	}
	return Rows;
}
