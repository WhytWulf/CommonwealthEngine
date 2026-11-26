// SPDX-License-Identifier: MIT
#include "CEData/McmPresets.h"

namespace
{
	constexpr int32 PartLength = 60000;

	struct FPresetReader
	{
		const FString& S;
		int32 At = 0;
		FString Error;

		bool Fail(const TCHAR* What) { if (Error.IsEmpty()) Error = FString::Printf(TEXT("%s at %d"), What, At); return false; }
		TCHAR Peek() const { return At < S.Len() ? S[At] : 0; }

		bool Object(FMcmPresetNode& Out)
		{
			if (Peek() != '{') return Fail(TEXT("expected {"));
			++At;
			Out.bObject = true;
			if (Peek() == '}') { ++At; return true; }
			for (;;)
			{
				FMcmPresetNode& Child = Out.Children.AddDefaulted_GetRef();
				// Keys run to the colon (plugin names have spaces and dots; ids are hex).
				const int32 Start = At;
				while (At < S.Len() && S[At] != ':' && S[At] != '{' && S[At] != '}' && S[At] != ',') ++At;
				if (Peek() != ':') return Fail(TEXT("expected :"));
				Child.Key = S.Mid(Start, At - Start);
				++At;
				if (!Value(Child)) return false;
				if (Peek() == ',') { ++At; continue; }
				if (Peek() == '}') { ++At; return true; }
				return Fail(TEXT("expected , or }"));
			}
		}

		bool Value(FMcmPresetNode& Out)
		{
			if (Peek() == '{') return Object(Out);
			if (Peek() == '"')
			{
				++At;
				Out.bString = true;
				while (At < S.Len() && S[At] != '"')
				{
					if (S[At] == '\\' && At + 1 < S.Len()) ++At;
					Out.Value.AppendChar(S[At++]);
				}
				if (Peek() != '"') return Fail(TEXT("unterminated string"));
				++At;
				return true;
			}
			const int32 Start = At;
			while (At < S.Len() && S[At] != ',' && S[At] != '}') ++At;
			Out.Value = S.Mid(Start, At - Start).TrimStartAndEnd();
			return true;
		}
	};

	void Write(const FMcmPresetNode& N, FString& Out)
	{
		if (N.bObject)
		{
			Out.AppendChar('{');
			for (int32 i = 0; i < N.Children.Num(); ++i)
			{
				if (i) Out.AppendChar(',');
				Out += N.Children[i].Key;
				Out.AppendChar(':');
				Write(N.Children[i], Out);
			}
			Out.AppendChar('}');
		}
		else if (N.bString)
		{
			Out.AppendChar('"');
			for (const TCHAR C : N.Value)
			{
				if (C == '"' || C == '\\') Out.AppendChar('\\');
				Out.AppendChar(C);
			}
			Out.AppendChar('"');
		}
		else Out += N.Value;
	}
}

FMcmPresetNode& FMcmPresetNode::FindOrAdd(const FString& Name)
{
	bObject = true;
	if (FMcmPresetNode* Found = Children.FindByPredicate([&Name](const FMcmPresetNode& N) { return N.Key.Equals(Name, ESearchCase::IgnoreCase); })) return *Found;
	FMcmPresetNode& Added = Children.AddDefaulted_GetRef();
	Added.Key = Name;
	return Added;
}

bool CEData::ParseMcmPresetData(const FString& Text, FMcmPresetNode& OutMods, FString& OutError)
{
	FString Body = Text.TrimStartAndEnd();
	if (Body.StartsWith(TEXT("<")))
	{
		Body.RightChopInline(1);
		if (Body.StartsWith(TEXT("[")))
		{
			int32 Close;
			if (!Body.FindChar(']', Close)) { OutError = TEXT("unterminated header"); return false; }
			Body.RightChopInline(Close + 1);
		}
		if (Body.EndsWith(TEXT(">"))) Body.LeftChopInline(1);
	}
	FPresetReader R{ Body };
	OutMods = FMcmPresetNode();
	if (!R.Object(OutMods)) { OutError = R.Error; return false; }
	return true;
}

FString CEData::WriteMcmPresetData(const FMcmPresetNode& Mods)
{
	FString Body;
	Write(Mods, Body);
	const FTCHARToUTF8 Utf8(*Body);
	return FString::Printf(TEXT("<[chars=%d;bytes=%d]%s>"), Body.Len(), Utf8.Length(), *Body);
}

TArray<FMcmPreset> CEData::ReadMcmPresets(const TMap<FString, FString>& Settings)
{
	// Lower-cased keys, sections dropped.
	TMap<FString, FString> Values;
	for (const TPair<FString, FString>& Pair : Settings)
	{
		FString Name = Pair.Key, Section;
		Pair.Key.Split(TEXT(":"), &Name, &Section);
		Values.Add(Name.ToLower(), Pair.Value);
	}
	TArray<FMcmPreset> Out;
	for (int32 Slot = 1; Slot <= 64; ++Slot)
	{
		FString Data;
		if (const FString* Whole = Values.Find(FString::Printf(TEXT("ssettingsslot%d"), Slot))) Data = *Whole;
		for (int32 Part = 0; const FString* P = Values.Find(FString::Printf(TEXT("ssettingsslot%d_%d"), Slot, Part)); ++Part) Data += *P;
		if (Data.TrimStartAndEnd().IsEmpty()) continue;
		FMcmPreset Preset;
		Preset.Slot = Slot;
		FString Error;
		if (!ParseMcmPresetData(Data, Preset.Mods, Error))
		{
			UE_LOG(LogTemp, Warning, TEXT("MCM settings slot %d unreadable: %s"), Slot, *Error);
			continue;
		}
		const FString* Name = Values.Find(FString::Printf(TEXT("ssettingsslotname%d"), Slot));
		Preset.Name = Name && !Name->IsEmpty() ? *Name : FString::Printf(TEXT("Slot %d"), Slot);
		if (const FString* Time = Values.Find(FString::Printf(TEXT("isettingsslottime%d"), Slot))) Preset.Time = FCString::Atoi64(**Time);
		Out.Add(MoveTemp(Preset));
	}
	return Out;
}

TArray<TPair<FString, FString>> CEData::WriteMcmPreset(const FMcmPreset& Preset, int32 OldParts)
{
	TArray<TPair<FString, FString>> Out;
	Out.Emplace(FString::Printf(TEXT("sSettingsSlotName%d"), Preset.Slot), Preset.Name);
	Out.Emplace(FString::Printf(TEXT("iSettingsSlotTime%d"), Preset.Slot), FString::Printf(TEXT("%lld"), Preset.Time));
	const FString Data = WriteMcmPresetData(Preset.Mods);
	int32 Part = 0;
	for (int32 At = 0; At < Data.Len(); At += PartLength) Out.Emplace(FString::Printf(TEXT("sSettingsSlot%d_%d"), Preset.Slot, Part++), Data.Mid(At, PartLength));
	for (; Part < OldParts; ++Part) Out.Emplace(FString::Printf(TEXT("sSettingsSlot%d_%d"), Preset.Slot, Part), FString());
	return Out;
}

bool CEData::ParseMcmForm(const FString& Text, FString& OutPlugin, uint32& OutId)
{
	FString Plugin, Id;
	if (!Text.Split(TEXT("|"), &Plugin, &Id)) return false;
	Id.TrimStartAndEndInline();
	if (Id.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase)) Id.RightChopInline(2);
	if (Id.IsEmpty()) return false;
	OutPlugin = Plugin.TrimStartAndEnd();
	OutId = FParse::HexNumber(*Id) & 0xFFFFFF;
	return !OutPlugin.IsEmpty();
}
