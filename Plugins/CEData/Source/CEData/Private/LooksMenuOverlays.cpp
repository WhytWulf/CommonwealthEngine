// SPDX-License-Identifier: MIT
#include "CEData/LooksMenuOverlays.h"
#include "CEData/NifFile.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

bool CEData::ParseLooksOverlays(const FString& Json, const FString& Plugin, TArray<FLooksOverlay>& Out, FString& OutError)
{
	TArray<TSharedPtr<FJsonValue>> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Root))
	{
		OutError = FString::Printf(TEXT("not a JSON list: %s"), *Reader->GetErrorMessage());
		return false;
	}
	for (const TSharedPtr<FJsonValue>& Value : Root)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!Value || !Value->TryGetObject(Object) || !Object) continue;
		FLooksOverlay O;
		O.Plugin = Plugin;
		if (!(*Object)->TryGetStringField(TEXT("id"), O.Id) || O.Id.IsEmpty()) continue;
		(*Object)->TryGetStringField(TEXT("name"), O.Name);
		if (O.Name.IsEmpty()) O.Name = O.Id;
		double Number = 0;
		if ((*Object)->TryGetNumberField(TEXT("gender"), Number)) O.Gender = int32(Number);
		(*Object)->TryGetBoolField(TEXT("playable"), O.bPlayable);
		const TArray<TSharedPtr<FJsonValue>>* Slots = nullptr;
		if ((*Object)->TryGetArrayField(TEXT("slots"), Slots))
		{
			for (const TSharedPtr<FJsonValue>& SlotValue : *Slots)
			{
				const TSharedPtr<FJsonObject>* Slot = nullptr;
				if (!SlotValue || !SlotValue->TryGetObject(Slot) || !Slot) continue;
				FLooksOverlaySlot S;
				FString Material;
				if (!(*Slot)->TryGetStringField(TEXT("material"), Material) || Material.IsEmpty()) continue;
				if ((*Slot)->TryGetNumberField(TEXT("slot"), Number)) S.Slot = int32(Number);
				S.Material = MaterialDataPath(Material);
				if (!S.Material.StartsWith(TEXT("materials/"))) S.Material = TEXT("materials/") + S.Material;
				O.Slots.Add(MoveTemp(S));
			}
		}
		if (O.Slots.Num()) Out.Add(MoveTemp(O));
	}
	return true;
}

void CEData::ParseTranslations(TConstArrayView<uint8> Bytes, TMap<FString, FString>& Out)
{
	FString Text;
	if (Bytes.Num() >= 2 && Bytes[0] == 0xFF && Bytes[1] == 0xFE)
	{
		for (int32 i = 2; i + 1 < Bytes.Num(); i += 2) Text.AppendChar(TCHAR(Bytes[i] | (Bytes[i + 1] << 8)));
	}
	else
	{
		const int32 Skip = Bytes.Num() >= 3 && Bytes[0] == 0xEF && Bytes[1] == 0xBB && Bytes[2] == 0xBF ? 3 : 0;
		const FUTF8ToTCHAR Convert(reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + Skip), Bytes.Num() - Skip);
		Text = FString(Convert.Length(), Convert.Get());
	}
	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines);
	for (const FString& Line : Lines)
	{
		FString Key, Value;
		if (Line.Split(TEXT("\t"), &Key, &Value) && Key.StartsWith(TEXT("$"))) Out.Add(Key.TrimStartAndEnd(), Value.TrimStartAndEnd());
	}
}
