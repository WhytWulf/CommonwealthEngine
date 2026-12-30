// SPDX-License-Identifier: MIT
// The Screen Archer Menu's Looks pages, the data side: see CESamLooks.h.
#include "CEWorld/CESamLooks.h"

#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/DataVfs.h"
#include "CEData/LooksMenuBody.h"
#include "CEData/RenderRecords.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
	/** One XML tag: its name (lower case), whether it closes (</x>), and its attributes (names lower case). */
	struct FTag
	{
		FString Name;
		bool bClosing = false;
		TMap<FString, FString> Attributes;
		FString Get(const TCHAR* Key) const { const FString* V = Attributes.Find(Key); return V ? *V : FString(); }
	};

	FString Unescape(const FString& In)
	{
		if (!In.Contains(TEXT("&"))) return In;
		FString Out = In;
		Out.ReplaceInline(TEXT("&lt;"), TEXT("<"));
		Out.ReplaceInline(TEXT("&gt;"), TEXT(">"));
		Out.ReplaceInline(TEXT("&quot;"), TEXT("\""));
		Out.ReplaceInline(TEXT("&apos;"), TEXT("'"));
		Out.ReplaceInline(TEXT("&amp;"), TEXT("&"));
		return Out;
	}
	FString Escape(const FString& In)
	{
		FString Out = In;
		Out.ReplaceInline(TEXT("&"), TEXT("&amp;"));
		Out.ReplaceInline(TEXT("<"), TEXT("&lt;"));
		Out.ReplaceInline(TEXT(">"), TEXT("&gt;"));
		Out.ReplaceInline(TEXT("\""), TEXT("&quot;"));
		return Out;
	}

	/** The element tags in order (declarations, comments and text skipped). Enough for BodySlide's flat files. */
	TArray<FTag> ReadTags(const FString& Xml)
	{
		TArray<FTag> Tags;
		const int32 N = Xml.Len();
		int32 i = 0;
		while (i < N)
		{
			const int32 Open = Xml.Find(TEXT("<"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i);
			if (Open == INDEX_NONE) break;
			if (Xml.Mid(Open, 4) == TEXT("<!--"))
			{
				const int32 End = Xml.Find(TEXT("-->"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Open + 4);
				i = End == INDEX_NONE ? N : End + 3;
				continue;
			}
			// The tag's end: the first '>' outside quotes.
			int32 j = Open + 1;
			TCHAR Quote = 0;
			for (; j < N; ++j)
			{
				const TCHAR C = Xml[j];
				if (Quote) { if (C == Quote) Quote = 0; }
				else if (C == '"' || C == '\'') Quote = C;
				else if (C == '>') break;
			}
			if (j >= N) break;
			FString Body = Xml.Mid(Open + 1, j - Open - 1).TrimStartAndEnd();
			i = j + 1;
			if (Body.IsEmpty() || Body[0] == '?' || Body[0] == '!') continue;
			FTag Tag;
			if (Body[0] == '/') { Tag.bClosing = true; Body.RightChopInline(1); }
			if (Body.EndsWith(TEXT("/"))) Body.LeftChopInline(1);
			int32 k = 0;
			const int32 M = Body.Len();
			while (k < M && !FChar::IsWhitespace(Body[k])) ++k;
			Tag.Name = Body.Left(k).ToLower();
			// name = "value" pairs.
			while (k < M)
			{
				while (k < M && FChar::IsWhitespace(Body[k])) ++k;
				const int32 NameStart = k;
				while (k < M && Body[k] != '=' && !FChar::IsWhitespace(Body[k])) ++k;
				const FString Key = Body.Mid(NameStart, k - NameStart).ToLower();
				while (k < M && FChar::IsWhitespace(Body[k])) ++k;
				if (k >= M || Body[k] != '=') { if (Key.IsEmpty()) ++k; continue; }
				++k;
				while (k < M && FChar::IsWhitespace(Body[k])) ++k;
				if (k >= M) break;
				FString Value;
				if (Body[k] == '"' || Body[k] == '\'')
				{
					const TCHAR Q = Body[k++];
					const int32 ValueStart = k;
					while (k < M && Body[k] != Q) ++k;
					Value = Body.Mid(ValueStart, k - ValueStart);
					if (k < M) ++k;
				}
				else
				{
					const int32 ValueStart = k;
					while (k < M && !FChar::IsWhitespace(Body[k])) ++k;
					Value = Body.Mid(ValueStart, k - ValueStart);
				}
				if (!Key.IsEmpty()) Tag.Attributes.Add(Key, Unescape(Value));
			}
			Tags.Add(MoveTemp(Tag));
		}
		return Tags;
	}

	bool ReadText(const FDataVfs& Vfs, const FString& Path, FString& Out)
	{
		TArray64<uint8> Bytes;
		FString Error;
		if (!Vfs.ReadFile(Path, Bytes, Error) || Bytes.Num() <= 0 || Bytes.Num() > 8 * 1024 * 1024) return false;
		FFileHelper::BufferToString(Out, Bytes.GetData(), int32(Bytes.Num()));
		return true;
	}

	FString SavedSamDir() { return FPaths::ConvertRelativePathToFull(FPaths::Combine(FCEGameData::SavedDir(), TEXT("SAM"))); }
}

void CESam::ParseSliderCategories(const FString& Xml, TArray<FBodyMorphCategory>& InOut)
{
	FBodyMorphCategory* Current = nullptr;
	for (const FTag& Tag : ReadTags(Xml))
	{
		if (Tag.Name == TEXT("category"))
		{
			if (Tag.bClosing) { Current = nullptr; continue; }
			const FString Name = Tag.Get(TEXT("name")).TrimStartAndEnd();
			if (Name.IsEmpty()) { Current = nullptr; continue; }
			Current = InOut.FindByPredicate([&](const FBodyMorphCategory& C) { return C.Name.Equals(Name, ESearchCase::IgnoreCase); });
			if (!Current) { Current = &InOut.AddDefaulted_GetRef(); Current->Name = Name; }
		}
		else if (Tag.Name == TEXT("slider") && !Tag.bClosing && Current)
		{
			const FString Morph = Tag.Get(TEXT("name")).TrimStartAndEnd();
			if (Morph.IsEmpty() || Current->Morphs.ContainsByPredicate([&](const FString& M) { return M.Equals(Morph, ESearchCase::IgnoreCase); })) continue;
			Current->Morphs.Add(Morph);
			Current->Labels.Add(Tag.Get(TEXT("displayname")).TrimStartAndEnd());
		}
	}
}

TArray<CESam::FBodyMorphCategory> CESam::BodyMorphCategories(TConstArrayView<FBodyMorphCategory> Categories, TConstArrayView<FLooksSlider> Sliders, bool bFemale)
{
	// The sex's sliders by morph (lower case): the slider's name.
	TMap<FString, const FLooksSlider*> Offered;
	TArray<const FLooksSlider*> Order;
	for (const FLooksSlider& S : Sliders)
	{
		if (!S.Fits(bFemale) || S.Morph.IsEmpty()) continue;
		const FString Key = S.Morph.ToLower();
		if (Offered.Contains(Key)) continue;
		Offered.Add(Key, &S);
		Order.Add(&S);
	}
	TArray<FBodyMorphCategory> Out;
	TSet<FString> Placed;
	for (const FBodyMorphCategory& C : Categories)
	{
		FBodyMorphCategory Page;
		Page.Name = C.Name;
		for (int32 i = 0; i < C.Morphs.Num(); ++i)
		{
			const FString Key = C.Morphs[i].ToLower();
			const FLooksSlider* const* S = Offered.Find(Key);
			if (!S || Placed.Contains(Key)) continue;
			Placed.Add(Key);
			Page.Morphs.Add((*S)->Morph);
			const FString& Label = C.Labels.IsValidIndex(i) ? C.Labels[i] : FString();
			Page.Labels.Add(!Label.IsEmpty() ? Label : !(*S)->Name.IsEmpty() ? (*S)->Name : (*S)->Morph);
		}
		if (Page.Morphs.Num()) Out.Add(MoveTemp(Page));
	}
	FBodyMorphCategory Rest;
	Rest.Name = Categories.IsEmpty() ? TEXT("All") : TEXT("Other");
	for (const FLooksSlider* S : Order)
	{
		if (Placed.Contains(S->Morph.ToLower())) continue;
		Rest.Morphs.Add(S->Morph);
		Rest.Labels.Add(S->Name.IsEmpty() ? S->Morph : S->Name);
	}
	if (Rest.Morphs.Num()) Out.Add(MoveTemp(Rest));
	return Out;
}

TArray<CESam::FBodyMorphCategory> CESam::BodyMorphCategories(const FCEGameData& Data, bool bFemale)
{
	TArray<FBodyMorphCategory> Categories;
	const FDataVfs& Vfs = Data.GetVfs();
	for (const FString& Path : Vfs.FindPaths(TEXT("tools/bodyslide/slidercategories/"), TEXT(".xml")))
	{
		FString Xml;
		if (ReadText(Vfs, Path, Xml)) ParseSliderCategories(Xml, Categories);
	}
	return BodyMorphCategories(Categories, Data.GetBodySliders(), bFemale);
}

bool CESam::ParseBodySlidePreset(const FString& Xml, FBodySlidePreset& Out)
{
	Out = FBodySlidePreset();
	bool bIn = false, bFound = false;
	for (const FTag& Tag : ReadTags(Xml))
	{
		if (Tag.Name == TEXT("preset"))
		{
			if (Tag.bClosing) { if (bIn) return true; continue; }
			if (bFound) return true; // (the first preset only)
			bIn = bFound = true;
			Out.Name = Tag.Get(TEXT("name"));
		}
		else if (Tag.Name == TEXT("setslider") && bIn && !Tag.bClosing)
		{
			const FString Name = Tag.Get(TEXT("name")).TrimStartAndEnd();
			const FString Size = Tag.Get(TEXT("size")).ToLower();
			if (Name.IsEmpty() || Size == TEXT("small")) continue; // (the morphs are the big end's)
			const float Value = FCString::Atof(*Tag.Get(TEXT("value")));
			if (TPair<FString, float>* Had = Out.Sliders.FindByPredicate([&](const TPair<FString, float>& S) { return S.Key.Equals(Name, ESearchCase::IgnoreCase); })) Had->Value = Value;
			else Out.Sliders.Add({ Name, Value });
		}
	}
	return bFound;
}

FString CESam::WriteBodySlidePreset(const FBodySlidePreset& Preset)
{
	FString Out = TEXT("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<SliderPresets>\n");
	Out += FString::Printf(TEXT("\t<Preset name=\"%s\" set=\"\">\n"), *Escape(Preset.Name));
	for (const TPair<FString, float>& S : Preset.Sliders)
	{
		Out += FString::Printf(TEXT("\t\t<SetSlider name=\"%s\" size=\"big\" value=\"%d\"/>\n"), *Escape(S.Key), FMath::RoundToInt(S.Value));
	}
	Out += TEXT("\t</Preset>\n</SliderPresets>\n");
	return Out;
}

FString CESam::SavedBodySlidePresetDir()
{
	return FPaths::ConvertRelativePathToFull(FPaths::Combine(FCEGameData::SavedDir(), TEXT("BodySlide"), TEXT("SliderPresets")));
}

TArray<FString> CESam::SavedBodySlidePresets()
{
	TArray<FString> Files;
	const FString Dir = SavedBodySlidePresetDir();
	IFileManager::Get().FindFiles(Files, *FPaths::Combine(Dir, TEXT("*.xml")), true, false);
	Files.Sort();
	for (FString& F : Files) F = FPaths::Combine(Dir, F);
	return Files;
}

bool CESam::ReadMenuFile(const FCEGameData& Data, const FString& Path, FString& Out)
{
	FString P = Path.TrimStartAndEnd();
	P.ReplaceInline(TEXT("\\"), TEXT("/"));
	if (P.StartsWith(TEXT("data/"), ESearchCase::IgnoreCase)) return ReadText(Data.GetVfs(), P.RightChop(5).ToLower(), Out);
	// Only files under Saved/Setups are read from disk.
	const FString Full = FPaths::ConvertRelativePathToFull(P);
	const FString Root = FPaths::ConvertRelativePathToFull(FCEGameData::SavedDir());
	if (!FPaths::IsUnderDirectory(Full, Root)) return false;
	return FFileHelper::LoadFileToString(Out, *Full);
}

TArray<CESam::FHairFavorite> CESam::ParseHairFavorites(const FString& Json)
{
	TArray<FHairFavorite> Out;
	TSharedPtr<FJsonValue> Root;
	const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid() || Root->Type != EJson::Array) return Out;
	for (const TSharedPtr<FJsonValue>& V : Root->AsArray())
	{
		const TSharedPtr<FJsonObject> O = V.IsValid() && V->Type == EJson::Object ? V->AsObject() : nullptr;
		FString Hair, Color;
		if (!O || !O->TryGetStringField(TEXT("hair"), Hair)) continue;
		O->TryGetStringField(TEXT("color"), Color);
		FHairFavorite F{ CEData::ParseFormKey(Hair), Color.IsEmpty() ? FFormKey() : CEData::ParseFormKey(Color) };
		if (!F.Hair.IsNull() && !Out.Contains(F)) Out.Add(F);
	}
	return Out;
}

FString CESam::WriteHairFavorites(TConstArrayView<FHairFavorite> Favorites)
{
	TArray<TSharedPtr<FJsonValue>> List;
	for (const FHairFavorite& F : Favorites)
	{
		if (F.Hair.IsNull()) continue;
		const TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("hair"), F.Hair.ToString());
		if (!F.Color.IsNull()) O->SetStringField(TEXT("color"), F.Color.ToString());
		List.Add(MakeShared<FJsonValueObject>(O));
	}
	FString Out;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
	FJsonSerializer::Serialize(List, Writer);
	return Out;
}

TArray<CESam::FHairFavorite> CESam::LoadHairFavorites()
{
	FString Json;
	if (!FFileHelper::LoadFileToString(Json, *FPaths::Combine(SavedSamDir(), TEXT("HairFavorites.json")))) return {};
	return ParseHairFavorites(Json);
}

bool CESam::SaveHairFavorites(TConstArrayView<FHairFavorite> Favorites)
{
	const FString Path = FPaths::Combine(SavedSamDir(), TEXT("HairFavorites.json"));
	if (!FFileHelper::SaveStringToFile(WriteHairFavorites(Favorites), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("SAM: couldn't write %s"), *Path);
		return false;
	}
	return true;
}
