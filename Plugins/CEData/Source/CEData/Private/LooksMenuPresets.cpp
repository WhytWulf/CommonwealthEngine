// SPDX-License-Identifier: MIT
#include "CEData/LooksMenuPresets.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

FFormKey CEData::ParseLooksForm(const FString& Text)
{
	FString Plugin, Id;
	if (!Text.Split(TEXT("|"), &Plugin, &Id) || Plugin.IsEmpty() || Id.IsEmpty()) return FFormKey();
	return FFormKey(FName(*Plugin.TrimStartAndEnd()), FParse::HexNumber(*Id.TrimStartAndEnd()) & 0xFFFFFF);
}

namespace
{
	TArray<float> Floats(const TSharedPtr<FJsonValue>& Value)
	{
		TArray<float> Out;
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (Value && Value->TryGetArray(List))
		{
			for (const TSharedPtr<FJsonValue>& V : *List)
			{
				double N = 0;
				Out.Add(V && V->TryGetNumber(N) ? float(N) : 0.f);
			}
		}
		return Out;
	}
}

bool CEData::ParseLooksPreset(const FString& Json, const FString& Name, FLooksPreset& Out, FString& OutError)
{
	Out = FLooksPreset();
	Out.Name = Name;
	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root)
	{
		OutError = FString::Printf(TEXT("not a JSON object: %s"), *Reader->GetErrorMessage());
		return false;
	}
	double Number = 0;
	if (Root->TryGetNumberField(TEXT("Gender"), Number)) Out.Gender = int32(Number);
	FString Text;
	if (Root->TryGetStringField(TEXT("HairColor"), Text)) Out.HairColor = ParseLooksForm(Text);
	const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
	if (Root->TryGetArrayField(TEXT("HeadParts"), List))
	{
		for (const TSharedPtr<FJsonValue>& V : *List)
		{
			const FFormKey Part = V && V->TryGetString(Text) ? ParseLooksForm(Text) : FFormKey();
			if (!Part.IsNull()) Out.HeadParts.Add(Part);
		}
	}
	const TSharedPtr<FJsonObject>* Object = nullptr;
	if (Root->TryGetObjectField(TEXT("Morphs"), Object))
	{
		const TSharedPtr<FJsonObject>* Presets = nullptr;
		if ((*Object)->TryGetObjectField(TEXT("Presets"), Presets))
		{
			for (const TPair<FString, TSharedPtr<FJsonValue>>& P : (*Presets)->Values)
			{
				if (P.Value && P.Value->TryGetNumber(Number)) Out.Morphs.Emplace(FParse::HexNumber(*P.Key), float(Number));
			}
		}
		const TSharedPtr<FJsonObject>* Regions = nullptr;
		if ((*Object)->TryGetObjectField(TEXT("Regions"), Regions))
		{
			for (const TPair<FString, TSharedPtr<FJsonValue>>& P : (*Regions)->Values)
			{
				TArray<float> Values = Floats(P.Value);
				if (Values.Num() >= 7) Out.Regions.Emplace(FParse::HexNumber(*P.Key), MoveTemp(Values));
			}
		}
	}
	const TSharedPtr<FJsonObject>* Tints = nullptr;
	if (Root->TryGetObjectField(TEXT("Tints"), Tints))
	{
		for (const TPair<FString, TSharedPtr<FJsonValue>>& P : (*Tints)->Values)
		{
			const TSharedPtr<FJsonObject>* T = nullptr;
			if (!P.Value || !P.Value->TryGetObject(T)) continue;
			FLooksPresetTint Tint;
			Tint.Index = uint16(FParse::HexNumber(*P.Key));
			if ((*T)->TryGetNumberField(TEXT("Type"), Number)) Tint.Type = int32(Number);
			if ((*T)->TryGetNumberField(TEXT("Percent"), Number)) Tint.Percent = float(Number);
			if ((*T)->TryGetNumberField(TEXT("ColorID"), Number)) Tint.ColorId = int32(Number);
			if ((*T)->TryGetNumberField(TEXT("Color"), Number))
			{
				// Packed with red lowest.
				const uint32 C = uint32(int64(Number));
				Tint.Color = FColor(C & 0xFF, (C >> 8) & 0xFF, (C >> 16) & 0xFF);
			}
			Out.Tints.Add(Tint);
		}
	}
	const TArray<float> Weight = Floats(Root->TryGetField(TEXT("Weight")));
	if (Weight.Num() == 3)
	{
		Out.bHasWeight = true;
		Out.Weight = FVector3f(Weight[0], Weight[1], Weight[2]);
	}
	const TSharedPtr<FJsonObject>* Body = nullptr;
	if (Root->TryGetObjectField(TEXT("BodyMorphs"), Body))
	{
		Out.bHasBodyMorphs = true;
		for (const TPair<FString, TSharedPtr<FJsonValue>>& P : (*Body)->Values)
		{
			if (P.Value && P.Value->TryGetNumber(Number)) Out.BodyMorphs.Emplace(P.Key, float(Number));
		}
	}
	if (Root->TryGetArrayField(TEXT("Overlays"), List))
	{
		Out.bHasOverlays = true;
		for (const TSharedPtr<FJsonValue>& V : *List)
		{
			const TSharedPtr<FJsonObject>* O = nullptr;
			if (!V || !V->TryGetObject(O)) continue;
			FLooksPresetOverlay Overlay;
			if (!(*O)->TryGetStringField(TEXT("template"), Overlay.Template) || Overlay.Template.IsEmpty()) continue;
			if ((*O)->TryGetNumberField(TEXT("priority"), Number)) Overlay.Priority = int32(Number);
			const TArray<float> Tint = Floats((*O)->TryGetField(TEXT("tint")));
			if (Tint.Num() == 4) Overlay.Tint = FLinearColor(Tint[0], Tint[1], Tint[2], Tint[3]);
			const TArray<float> Offset = Floats((*O)->TryGetField(TEXT("offsetUV")));
			if (Offset.Num() == 2) Overlay.Offset = FVector2f(Offset[0], Offset[1]);
			// A zero scale is "unset".
			const TArray<float> Scale = Floats((*O)->TryGetField(TEXT("scaleUV")));
			if (Scale.Num() == 2 && Scale[0] != 0.f && Scale[1] != 0.f) Overlay.Scale = FVector2f(Scale[0], Scale[1]);
			Out.Overlays.Add(MoveTemp(Overlay));
		}
	}
	Root->TryGetStringField(TEXT("Skin"), Out.Skin);
	return true;
}

FString CEData::StripJsonComments(const FString& Json)
{
	FString Out;
	Out.Reserve(Json.Len());
	bool bString = false;
	for (int32 i = 0; i < Json.Len(); ++i)
	{
		const TCHAR C = Json[i];
		if (bString)
		{
			Out.AppendChar(C);
			if (C == TEXT('\\') && i + 1 < Json.Len()) Out.AppendChar(Json[++i]);
			else if (C == TEXT('"')) bString = false;
			continue;
		}
		if (C == TEXT('"')) { bString = true; Out.AppendChar(C); continue; }
		if (C == TEXT('/') && i + 1 < Json.Len() && Json[i + 1] == TEXT('/'))
		{
			while (i < Json.Len() && Json[i] != TEXT('\n')) ++i;
			Out.AppendChar(TEXT('\n'));
			continue;
		}
		if (C == TEXT('/') && i + 1 < Json.Len() && Json[i + 1] == TEXT('*'))
		{
			i += 2;
			while (i + 1 < Json.Len() && !(Json[i] == TEXT('*') && Json[i + 1] == TEXT('/'))) ++i;
			++i;
			continue;
		}
		if (C == TEXT('}') || C == TEXT(']'))
		{
			// A trailing comma before the close.
			int32 End = Out.Len();
			while (End > 0 && FChar::IsWhitespace(Out[End - 1])) --End;
			if (End > 0 && Out[End - 1] == TEXT(',')) Out.RemoveAt(End - 1, 1, EAllowShrinking::No);
		}
		Out.AppendChar(C);
	}
	return Out;
}

bool CEData::ParseLooksSkins(const FString& Json, const FString& Plugin, TArray<FLooksSkin>& Out, FString& OutError)
{
	TArray<TSharedPtr<FJsonValue>> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(StripJsonComments(Json));
	if (!FJsonSerializer::Deserialize(Reader, Root))
	{
		OutError = FString::Printf(TEXT("not a JSON list: %s"), *Reader->GetErrorMessage());
		return false;
	}
	for (const TSharedPtr<FJsonValue>& Value : Root)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!Value || !Value->TryGetObject(Object) || !Object) continue;
		const FJsonObject& O = **Object;
		FLooksSkin Skin;
		Skin.Plugin = Plugin;
		if (!O.TryGetStringField(TEXT("id"), Skin.Id) || Skin.Id.IsEmpty()) continue;
		O.TryGetStringField(TEXT("name"), Skin.Name);
		if (Skin.Name.IsEmpty()) Skin.Name = Skin.Id;
		// Null or a number (some files) where a form is expected: no change.
		O.TryGetStringField(TEXT("skin"), Skin.Skin);
		O.TryGetStringField(TEXT("maleFace"), Skin.Face[0]);
		O.TryGetStringField(TEXT("femaleFace"), Skin.Face[1]);
		O.TryGetStringField(TEXT("maleHeadRear"), Skin.HeadRear[0]);
		O.TryGetStringField(TEXT("femaleHeadRear"), Skin.HeadRear[1]);
		double Number = 0;
		if (O.TryGetNumberField(TEXT("gender"), Number)) Skin.Gender = int32(Number);
		if (O.TryGetNumberField(TEXT("sort"), Number)) Skin.Sort = int32(Number);
		Out.Add(MoveTemp(Skin));
	}
	return true;
}
