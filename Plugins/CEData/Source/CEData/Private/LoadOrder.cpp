// SPDX-License-Identifier: MIT
#include "CEData/LoadOrder.h"

#include "Algo/StableSort.h"

namespace
{
	constexpr int32 MaxFullPlugins = 0xFE;   // 00-FD; FE is the light slot, FF is runtime-created forms
	constexpr int32 MaxLightPlugins = 0x1000;
	constexpr uint32 LightSlot = 0xFE;

	TArray<FString> SplitLines(const FString& Content)
	{
		TArray<FString> Lines;
		Content.ParseIntoArrayLines(Lines, true);
		for (FString& Line : Lines)
		{
			Line.TrimStartAndEndInline();
		}
		return Lines;
	}
}

const TArray<FString>& FLoadOrder::BaseGamePlugins()
{
	static const TArray<FString> Plugins = {
		TEXT("Fallout4.esm"),
		TEXT("DLCRobot.esm"),
		TEXT("DLCworkshop01.esm"),
		TEXT("DLCCoast.esm"),
		TEXT("DLCworkshop02.esm"),
		TEXT("DLCworkshop03.esm"),
		TEXT("DLCNukaWorld.esm"),
		TEXT("DLCUltraHighResolution.esm"),
	};
	return Plugins;
}

TArray<FString> FLoadOrder::ParsePluginsTxt(const FString& Content)
{
	TArray<FString> Active;
	for (const FString& Line : SplitLines(Content))
	{
		if (Line.StartsWith(TEXT("*")))
		{
			FString Name = Line.RightChop(1).TrimStart();
			if (!Name.IsEmpty())
			{
				Active.Add(MoveTemp(Name));
			}
		}
		// Lines without '*' are installed but inactive; '#' lines are comments.
	}
	return Active;
}

TArray<FString> FLoadOrder::ParseCccFile(const FString& Content)
{
	TArray<FString> Plugins;
	for (const FString& Line : SplitLines(Content))
	{
		if (!Line.IsEmpty() && !Line.StartsWith(TEXT("#")))
		{
			Plugins.Add(Line);
		}
	}
	return Plugins;
}

FLoadOrder FLoadOrder::Build(const TArray<FString>& Implicit, const TArray<FString>& Active, FHeaderReader ReadHeader)
{
	FLoadOrder Result;

	// 1. Gather candidates: implicit first, then active; first mention wins.
	TArray<FEntry> Candidates;
	TSet<FName> Seen;
	auto AddCandidate = [&](const FString& FileName, bool bImplicit)
	{
		const FName Name(*FileName);
		if (Seen.Contains(Name))
		{
			return;
		}
		Seen.Add(Name);

		FEntry Entry;
		FString Error;
		if (!ReadHeader(FileName, Entry.Header, Error))
		{
			// A missing implicit plugin is normal (e.g. DLC not owned); a missing active one isn't.
			if (!bImplicit)
			{
				Result.Issues.Add({ FLoadOrderIssue::ESeverity::Disabled, FileName, Error.IsEmpty() ? TEXT("Plugin file not found") : Error });
			}
			return;
		}
		Entry.Header.FileName = FileName;
		Entry.Name = Name;
		Entry.bImplicit = bImplicit;
		Candidates.Add(MoveTemp(Entry));
	};

	for (const FString& FileName : Implicit)
	{
		AddCandidate(FileName, true);
	}
	for (const FString& FileName : Active)
	{
		AddCandidate(FileName, false);
	}

	// 2. Masters before non-masters, keeping relative order.
	Algo::StableSortBy(Candidates, [](const FEntry& E) { return E.Header.IsMaster() ? 0 : 1; });

	// 3. Check masters and assign slots, in order.
	TMap<FName, int32> Position;
	for (int32 i = 0; i < Candidates.Num(); ++i)
	{
		Position.Add(Candidates[i].Name, i);
	}

	for (int32 i = 0; i < Candidates.Num(); ++i)
	{
		FEntry& Entry = Candidates[i];
		bool bOk = true;
		for (const FString& Master : Entry.Header.Masters)
		{
			const FName MasterName(*Master);
			if (Result.ByName.Contains(MasterName))
			{
				continue;
			}
			const int32* MasterPos = Position.Find(MasterName);
			FString Reason;
			if (!MasterPos)
			{
				Reason = FString::Printf(TEXT("Missing master '%s'"), *Master);
			}
			else if (*MasterPos > i)
			{
				Reason = FString::Printf(TEXT("Master '%s' loads after this plugin"), *Master);
			}
			else
			{
				Reason = FString::Printf(TEXT("Master '%s' was not loaded"), *Master);
			}
			Result.Issues.Add({ FLoadOrderIssue::ESeverity::Disabled, Entry.Header.FileName, Reason });
			bOk = false;
			break;
		}
		if (!bOk)
		{
			continue;
		}

		if (Entry.Header.IsLight())
		{
			if (Result.LightCount >= MaxLightPlugins)
			{
				Result.Issues.Add({ FLoadOrderIssue::ESeverity::Disabled, Entry.Header.FileName, TEXT("Too many light plugins (limit 4096)") });
				continue;
			}
			Entry.LightIndex = Result.LightCount++;
			Result.ByLightIndex.Add(Entry.LightIndex, Result.Entries.Num());
		}
		else
		{
			if (Result.FullCount >= MaxFullPlugins)
			{
				Result.Issues.Add({ FLoadOrderIssue::ESeverity::Disabled, Entry.Header.FileName, TEXT("Too many full plugins (limit 254)") });
				continue;
			}
			Entry.FullIndex = Result.FullCount++;
			Result.ByFullIndex.Add(Entry.FullIndex, Result.Entries.Num());
		}

		Result.ByName.Add(Entry.Name, Result.Entries.Num());
		Result.Entries.Add(MoveTemp(Entry));
	}

	return Result;
}

const FLoadOrder::FEntry* FLoadOrder::Find(FName Plugin) const
{
	const int32* Index = ByName.Find(Plugin);
	return Index ? &Entries[*Index] : nullptr;
}

uint32 FLoadOrder::ToRuntimeId(const FFormKey& Key) const
{
	const FEntry* Entry = Key.IsNull() ? nullptr : Find(Key.Plugin);
	if (!Entry)
	{
		return 0;
	}
	if (Entry->IsLight())
	{
		return (LightSlot << 24) | (uint32(Entry->LightIndex) << 12) | (Key.LocalId & 0xFFF);
	}
	return (uint32(Entry->FullIndex) << 24) | Key.LocalId;
}

FFormKey FLoadOrder::FromRuntimeId(uint32 RuntimeId) const
{
	const uint32 Slot = RuntimeId >> 24;
	const int32* Index = nullptr;
	uint32 Local = RuntimeId & 0x00FFFFFF;
	if (Slot == LightSlot)
	{
		Index = ByLightIndex.Find(int32((RuntimeId >> 12) & 0xFFF));
		Local = RuntimeId & 0xFFF;
	}
	else
	{
		Index = ByFullIndex.Find(int32(Slot));
	}
	return Index ? FFormKey(Entries[*Index].Name, Local) : FFormKey();
}
