// SPDX-License-Identifier: MIT
#include "CEWorld/CECharGen.h"
#include "Algo/StableSort.h"
#include "CEData/FaceBoneRegions.h"
#include "CEData/LooksMenuOverlays.h"
#include "CEData/LooksMenuBody.h"
#include "CEData/LooksMenuPresets.h"
#include "Misc/Paths.h"
#include "CEWorld/CEGameData.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"

namespace
{
	void SortByName(TArray<FCECharGenOption>& Options)
	{
		Options.Sort([](const FCECharGenOption& A, const FCECharGenOption& B) { return A.Name < B.Name; });
	}
}

FCECharGenOptions CEWorld::CharGenOptions(const FCEGameData& Data, const FFormKey& Race, bool bFemale)
{
	FCECharGenOptions Out;
	const FFormDatabase& Db = Data.GetDatabase();
	TArray<FFormKey> RaceForms, HeadPartForms;
	Db.ForEachForm([&](const FFormKey& Form, const FFormDatabase::FLocation& Loc)
	{
		if (Loc.bDeleted) return;
		if (Loc.Type == CEData::MakeTag("RACE")) RaceForms.Add(Form);
		else if (Loc.Type == CEData::MakeTag("HDPT")) HeadPartForms.Add(Form);
	});
	FRecordData Record;
	FString Error;
	for (const FFormKey& Form : RaceForms)
	{
		FRaceInfo Info;
		// Playable and with presets for this sex: races character creation was made for (many creature and
		// variant races are flagged playable for other reasons).
		if (Db.Read(Form, Record, Error) && CEData::DecodeRace(Record, Info) && Info.IsPlayable() && Info.Presets[bFemale ? 1 : 0].Num() > 0)
		{
			Out.Races.Add({ Form, Data.GetDisplayName(Form) });
		}
	}
	// Copies of one of the game's races under its name (the DLCs' and mods' "Human" races for their own NPCs: Nuka-World's
	// animatronics, Far Harbor's islanders) aren't for players, as in the game, whose character creation offers none of
	// them; they differ in skeleton, behaviour and skin. The race the character has now stays, whatever it is.
	TSet<FString> GameRaceNames;
	for (const FCECharGenOption& R : Out.Races) if (R.Form.Plugin == FName(TEXT("Fallout4.esm"))) GameRaceNames.Add(R.Name);
	Out.Races.RemoveAll([&](const FCECharGenOption& R) { return R.Form != Race && R.Form.Plugin != FName(TEXT("Fallout4.esm")) && GameRaceNames.Contains(R.Name); });
	// Races of the same name left (the character's own copy): say whose.
	for (FCECharGenOption& R : Out.Races)
	{
		if (Out.Races.FilterByPredicate([&](const FCECharGenOption& O) { return O.Name == R.Name; }).Num() > 1 && R.Form.Plugin != FName(TEXT("Fallout4.esm")))
		{
			R.Name += FString::Printf(TEXT(" (%s)"), *R.Form.Plugin.ToString());
		}
	}
	SortByName(Out.Races);

	FRaceInfo RaceInfo;
	if (!Db.Read(Race, Record, Error) || !CEData::DecodeRace(Record, RaceInfo)) return Out;
	const int32 Sex = bFemale ? 1 : 0;
	for (const FFormKey& Preset : RaceInfo.Presets[Sex]) Out.Presets.Add({ Preset, Data.GetDisplayName(Preset) });
	for (const FFormKey& Color : RaceInfo.HairColors[Sex]) Out.HairColors.Add({ Color, Data.GetDisplayName(Color) });
	for (const FRaceMorphGroup& Group : RaceInfo.MorphGroups[Sex])
	{
		FCECharGenFaceGroup& G = Out.FaceGroups.AddDefaulted_GetRef();
		G.Name = Group.Name;
		for (const FRaceMorphPreset& P : Group.Presets)
		{
			FString Name = !P.NameText.IsEmpty() ? P.NameText : Data.GetLocalizedString(RaceInfo.SourcePlugin, P.NameId);
			if (Name.IsEmpty()) Name = FString::Printf(TEXT("%s %d"), *Group.Name, G.Keys.Num() + 1);
			G.Keys.Add(P.Id);
			G.Names.Add(Name);
		}
		if (G.Keys.IsEmpty()) Out.FaceGroups.Pop();
	}
	// (In the file's order, as the game lists them; the tint groups they colour are found once those are read.)
	TArray<FString> RegionTintGroups;
	if (const TSharedPtr<const TArray<FFaceRegion>> Regions = Data.GetFaceRegions(RaceInfo.EditorId, bFemale))
	{
		for (const FFaceRegion& Region : *Regions)
		{
			FCECharGenSculptRegion& R = Out.SculptRegions.AddDefaulted_GetRef();
			R.Id = Region.Id;
			R.Name = Region.Name.Replace(TEXT("  "), TEXT(" "));
			R.FaceGroup = Region.MorphGroup.IsEmpty() ? INDEX_NONE : Out.FaceGroups.IndexOfByPredicate([&](const FCECharGenFaceGroup& G) { return G.Name.Equals(Region.MorphGroup, ESearchCase::IgnoreCase); });
			for (const uint32 Slider : Region.MorphSliders)
			{
				if (RaceInfo.MorphSliders.ContainsByPredicate([Slider](const FRaceMorphSlider& S) { return S.Id == Slider; })) R.Sliders.Add(Slider);
			}
			R.HeadPart = Region.HeadPartType.Equals(TEXT("Eyes"), ESearchCase::IgnoreCase) ? 2 : Region.HeadPartType.Equals(TEXT("Hair"), ESearchCase::IgnoreCase) ? 3
				: Region.HeadPartType.Equals(TEXT("FacialHair"), ESearchCase::IgnoreCase) ? 4 : -1;
			RegionTintGroups.Add(Region.TintGroup);
			for (const FFaceRegionBone& B : Region.Bones)
			{
				R.Bones.AddUnique(B.Bone);
				for (int32 a = 0; a < 3; ++a)
				{
					R.bAxis[a] |= B.MinPosition[a] != 0.f || B.MaxPosition[a] != 0.f;
					R.bAxis[3 + a] |= B.MinRotation[a] != 0.f || B.MaxRotation[a] != 0.f;
					R.bAxis[6] |= B.MinScale[a] != 0.f || B.MaxScale[a] != 0.f;
				}
			}
		}
	}
	// Tint groups, skin tone first; names from the race's plugin (localized) or the option's texture.
	for (const FRaceTintGroup& Group : RaceInfo.TintGroups[Sex])
	{
		FCECharGenTintGroup G;
		G.Name = !Group.NameText.IsEmpty() ? Group.NameText : Data.GetLocalizedString(RaceInfo.SourcePlugin, Group.NameId);
		bool bSkin = false;
		for (const FRaceTintOption& O : Group.Options)
		{
			if (O.Textures.IsEmpty() || O.Textures[0].IsEmpty()) continue;
			FCECharGenTintOption& Option = G.Options.AddDefaulted_GetRef();
			Option.Index = O.Index;
			Option.Name = !O.NameText.IsEmpty() ? O.NameText : Data.GetLocalizedString(RaceInfo.SourcePlugin, O.NameId);
			if (Option.Name.IsEmpty()) Option.Name = FPaths::GetBaseFilename(O.Textures[0]);
			Option.bOnOff = (O.Flags & 0x1) != 0;
			Option.Default = O.Default > 0.f ? O.Default : 1.f;
			bSkin |= O.Slot == 12;
			for (const FRaceTintTemplate& T : O.Templates)
			{
				FColorInfo Color;
				FCECharGenTintColor& C = Option.Colors.AddDefaulted_GetRef();
				C.Template = int16(T.Index);
				if (Db.Read(T.Color, Record, Error) && CEData::DecodeColor(Record, Color))
				{
					C.Color = FLinearColor(Color.Color.R / 255.f, Color.Color.G / 255.f, Color.Color.B / 255.f, 1.f);
					C.Name = Data.GetDisplayName(T.Color);
				}
				if (C.Name.IsEmpty()) C.Name = FString::Printf(TEXT("Colour %d"), Option.Colors.Num());
			}
		}
		if (G.Options.IsEmpty()) continue;
		if (G.Name.IsEmpty()) G.Name = bSkin ? TEXT("Skin tone") : G.Options[0].Name;
		if (bSkin) Out.TintGroups.Insert(MoveTemp(G), 0); else Out.TintGroups.Add(MoveTemp(G));
	}
	for (int32 i = 0; i < Out.SculptRegions.Num() && i < RegionTintGroups.Num(); ++i)
	{
		if (RegionTintGroups[i].IsEmpty()) continue;
		Out.SculptRegions[i].TintGroup = Out.TintGroups.IndexOfByPredicate([&](const FCECharGenTintGroup& G) { return G.Name.Equals(RegionTintGroups[i], ESearchCase::IgnoreCase); });
	}
	for (const FLooksOverlay& O : Data.GetLooksOverlays())
	{
		if (O.bPlayable && O.Fits(bFemale)) Out.Overlays.Add({ O.Key(), O.Name });
	}
	Out.Overlays.Sort([](const FCECharGenOverlay& A, const FCECharGenOverlay& B) { return A.Name < B.Name; });
	{
		TArray<const FLooksSkin*> Skins;
		for (const FLooksSkin& S : Data.GetLooksSkins()) if (S.Fits(bFemale)) Skins.Add(&S);
		Algo::StableSort(Skins, [](const FLooksSkin* A, const FLooksSkin* B) { return A->Sort != B->Sort ? A->Sort < B->Sort : A->Name < B->Name; });
		for (const FLooksSkin* S : Skins) Out.Skins.Emplace(S->Key(), S->Name);
	}
	const TArray<FLooksPreset>& Looks = Data.GetLooksPresets();
	for (int32 i = 0; i < Looks.Num(); ++i)
	{
		if (Looks[i].Gender == (bFemale ? 1 : 0)) Out.LooksPresets.Emplace(Looks[i].Name, i);
	}
	for (const FLooksSlider& S : Data.GetBodySliders())
	{
		if (!S.Fits(bFemale)) continue;
		// At most a couple of hundred steps across the range.
		Out.BodySliders.Add({ S.Morph, S.Name, S.Minimum, S.Maximum, FMath::Max(S.Interval, (S.Maximum - S.Minimum) / 200.f) });
	}
	Out.BodySliders.Sort([](const FCECharGenBodySlider& A, const FCECharGenBodySlider& B) { return A.Name < B.Name; });
	// Sliders by their morphs ("EyesHoodThin" / "EyesHoodFat" -> "Eyes Hood Thin / Fat"); repeats get a number.
	auto Words = [](const FString& In)
	{
		FString W;
		for (int32 i = 0; i < In.Len(); ++i)
		{
			if (i > 0 && FChar::IsUpper(In[i]) && !FChar::IsUpper(In[i - 1])) W.AppendChar(TEXT(' '));
			W.AppendChar(In[i]);
		}
		return W;
	};
	TMap<FString, int32> Seen;
	for (const FRaceMorphSlider& S : RaceInfo.MorphSliders)
	{
		const FString Minus = Words(S.Minus), Plus = Words(S.Plus);
		int32 Common = 0;
		while (Common < Minus.Len() && Common < Plus.Len() && Minus[Common] == Plus[Common]) ++Common;
		while (Common > 0 && Minus[Common - 1] != TEXT(' ')) --Common;
		FString Name = Common > 0 ? Minus + TEXT(" / ") + Plus.Mid(Common) : Minus + TEXT(" / ") + Plus;
		const int32 Count = ++Seen.FindOrAdd(Name);
		if (Count > 1) Name += FString::Printf(TEXT(" %d"), Count);
		Out.FaceSliders.Add({ S.Id, Name });
	}

	// Head parts: playable, a main part (extras come along with theirs), for this sex, and this race in their list.
	TMap<FFormKey, bool> ListHasRace;
	for (const FFormKey& Form : HeadPartForms)
	{
		FHeadPartInfo Part;
		if (!Db.Read(Form, Record, Error) || !CEData::DecodeHeadPart(Record, Part)) continue;
		if (!Part.IsPlayable() || Part.IsExtraPart() || !Part.ForSex(bFemale)) continue;
		if (!Part.ValidRaces.IsNull())
		{
			bool* Known = ListHasRace.Find(Part.ValidRaces);
			if (!Known)
			{
				TArray<FFormKey> Races;
				FRecordData ListRecord;
				const bool bHas = Db.Read(Part.ValidRaces, ListRecord, Error) && CEData::DecodeFormList(ListRecord, Races) && Races.Contains(Race);
				Known = &ListHasRace.Add(Part.ValidRaces, bHas);
			}
			if (!*Known) continue;
		}
		const FString Name = Data.GetText(Record, CEData::MakeTag("FULL"));
		Out.HeadParts[uint8(Part.Type)].Add({ Form, Name.IsEmpty() ? Part.EditorId : Name });
	}
	for (TArray<FCECharGenOption>& Parts : Out.HeadParts) SortByName(Parts);
	return Out;
}

void CEWorld::SetTint(const FCECharGenTintOption& Option, FCEAppearance& Appearance, float Value, int16 Template)
{
	FCETint Tint;
	Tint.Index = Option.Index;
	if (const FCETint* Current = Appearance.FindTint(Option.Index)) Tint = *Current;
	Tint.Value = FMath::Clamp(Value, 0.f, 1.f);
	if (Template >= 0) Tint.Template = Template;
	else if (Tint.Template < 0 && Option.Colors.Num()) Tint.Template = Option.Colors[0].Template;
	if (const FCECharGenTintColor* C = Option.Colors.FindByPredicate([&](const FCECharGenTintColor& X) { return X.Template == Tint.Template; }))
	{
		Tint.Color = C->Color.ToFColor(false);
	}
	Appearance.SetTint(Tint);
}

void CEWorld::SetOverlay(FCEAppearance& Appearance, const FString& Key, bool bOn)
{
	if (bOn && Appearance.FindOverlay(Key)) return;
	Appearance.Overlays.RemoveAll([&](const FCEOverlay& O) { return O.Key == Key; });
	if (bOn)
	{
		FCEOverlay Overlay;
		Overlay.Key = Key;
		Appearance.AddOverlay(MoveTemp(Overlay));
	}
}

uint8 CEWorld::HeadPartType(const FCEGameData& Data, const FFormKey& Part)
{
	FRecordData Record;
	FString Error;
	FHeadPartInfo Info;
	return Data.GetDatabase().Read(Part, Record, Error) && CEData::DecodeHeadPart(Record, Info) ? uint8(Info.Type) : 0xFF;
}

void CEWorld::SetHeadPart(const FCEGameData& Data, FCEAppearance& Appearance, uint8 Type, const FFormKey& Part)
{
	Appearance.HeadParts.RemoveAll([&](const FCEFormRef& Ref) { return HeadPartType(Data, Ref.ToKey()) == Type; });
	if (!Part.IsNull()) Appearance.HeadParts.Add(FCEFormRef(Part));
}

FCEAppearance CEWorld::ApplyPreset(const FCEGameData& Data, const FCEAppearance& Current, const FFormKey& Preset)
{
	FCEAppearance Out = AppearanceOf(Data, Preset);
	Out.Race = Current.Race;
	Out.bFemale = Current.bFemale;
	Out.Worn = Current.Worn;
	Out.Overlays = Current.Overlays; // tattoos and the body's shape aren't part of a face
	Out.BodyMorphs = Current.BodyMorphs;
	Out.Skin = Current.Skin;
	FRecordData Record;
	FString Error;
	if (Data.GetDatabase().Read(Preset, Record, Error))
	{
		// The preset's hair colour (HCLF).
		uint32 Id = 0;
		if (Record.Read(CEData::MakeTag("HCLF"), 0, Id) && Id) Out.HairColor = FCEFormRef(Record.ResolveFormId(Id));
	}
	return Out;
}

FCEAppearance CEWorld::ApplyLooksPreset(const FCEGameData& Data, const FCEAppearance& Current, const FLooksPreset& Preset)
{
	FCEAppearance Out = Current;
	auto Exists = [&Data](const FFormKey& Form)
	{
		FRecordData Record;
		FString Error;
		return !Form.IsNull() && Data.GetDatabase().Read(Form, Record, Error);
	};
	TArray<FCEFormRef> Parts;
	for (const FFormKey& Part : Preset.HeadParts) if (Exists(Part)) Parts.Add(FCEFormRef(Part));
	if (Parts.Num()) Out.HeadParts = MoveTemp(Parts);
	if (Exists(Preset.HairColor)) Out.HairColor = FCEFormRef(Preset.HairColor);
	Out.Morphs.Reset();
	for (const TPair<uint32, float>& M : Preset.Morphs) Out.SetMorph(M.Key, M.Value);
	Out.FaceRegions.Reset();
	for (const TPair<uint32, TArray<float>>& R : Preset.Regions)
	{
		FCEFaceRegion Region;
		Region.Id = R.Key;
		Region.Position = FVector3f(R.Value[0], R.Value[1], R.Value[2]);
		Region.Rotation = FVector3f(R.Value[3], R.Value[4], R.Value[5]);
		Region.Scale = R.Value[6];
		Out.SetFaceRegion(Region);
	}
	Out.Tints.Reset();
	for (const FLooksPresetTint& T : Preset.Tints)
	{
		FCETint Tint;
		Tint.Index = T.Index;
		Tint.Value = FMath::Clamp(T.Percent / 100.f, 0.f, 1.f);
		// The template colour where the race has it, else the colour the preset saved.
		Tint.Template = T.Type == 1 ? int16(T.ColorId) : int16(-1);
		Tint.Color = T.Type == 1 ? T.Color : FColor::White;
		Out.SetTint(Tint);
	}
	if (Preset.bHasWeight) Out.Weights = Preset.Weight;
	if (Preset.bHasBodyMorphs)
	{
		Out.BodyMorphs.Reset();
		for (const TPair<FString, float>& M : Preset.BodyMorphs) Out.SetBodyMorph(M.Key, M.Value);
	}
	// Its skin override, if this machine has it (else the race's skin).
	{
		const FLooksSkin* Skin = Preset.Skin.IsEmpty() ? nullptr : Data.FindLooksSkin(Preset.Skin);
		Out.Skin = Skin && Skin->Fits(Current.bFemale) ? Skin->Key() : FString();
	}
	if (Preset.bHasOverlays)
	{
		Out.Overlays.Reset();
		for (const FLooksPresetOverlay& O : Preset.Overlays)
		{
			const FLooksOverlay* Found = Data.GetLooksOverlays().FindByPredicate([&](const FLooksOverlay& L) { return L.Id == O.Template && L.Fits(Current.bFemale); });
			if (!Found) continue;
			FCEOverlay Overlay;
			Overlay.Key = Found->Key();
			Overlay.Priority = O.Priority;
			Overlay.Tint = O.Tint;
			Overlay.Offset = O.Offset;
			Overlay.Scale = O.Scale;
			Out.AddOverlay(MoveTemp(Overlay));
		}
	}
	return Out;
}

int32 CEWorld::PickFaceRegion(TConstArrayView<FCECharGenSculptRegion> Regions, const TMap<FName, float>& Distances, float MaxDistance)
{
	// (Only bones some listed region moves.)
	TSet<FName> Moved;
	for (const FCECharGenSculptRegion& R : Regions) if (!R.Name.TrimStartAndEnd().IsEmpty()) Moved.Append(R.Bones);
	FName Nearest;
	float Best = MaxDistance;
	for (const TPair<FName, float>& D : Distances)
	{
		if (D.Value <= Best && Moved.Contains(D.Key)) { Best = D.Value; Nearest = D.Key; }
	}
	if (Nearest.IsNone()) return INDEX_NONE;
	int32 Pick = INDEX_NONE;
	for (int32 i = 0; i < Regions.Num(); ++i)
	{
		const FCECharGenSculptRegion& R = Regions[i];
		if (R.Name.TrimStartAndEnd().IsEmpty() || !R.Bones.Contains(Nearest)) continue;
		if (Pick == INDEX_NONE || R.Bones.Num() < Regions[Pick].Bones.Num()) Pick = i;
	}
	return Pick;
}

FLooksPreset CEWorld::MakeLooksPreset(const FCEAppearance& A, const FString& Name)
{
	FLooksPreset P;
	P.Name = Name;
	P.Gender = A.bFemale ? 1 : 0;
	for (const FCEFormRef& Part : A.HeadParts) if (!Part.IsNull()) P.HeadParts.Add(Part.ToKey());
	if (!A.HairColor.IsNull()) P.HairColor = A.HairColor.ToKey();
	for (const FCEMorphValue& M : A.Morphs) P.Morphs.Emplace(M.Key, M.Value);
	for (const FCEFaceRegion& R : A.FaceRegions)
	{
		P.Regions.Emplace(R.Id, TArray<float>{ R.Position.X, R.Position.Y, R.Position.Z, R.Rotation.X, R.Rotation.Y, R.Rotation.Z, R.Scale });
	}
	for (const FCETint& T : A.Tints)
	{
		FLooksPresetTint Tint;
		Tint.Index = T.Index;
		Tint.Percent = T.Value * 100.f;
		// A texture layer (no template, no colour) is type 2; anything coloured type 1.
		Tint.Type = T.Template < 0 && T.Color == FColor::White ? 2 : 1;
		Tint.ColorId = T.Template;
		Tint.Color = T.Color;
		P.Tints.Add(Tint);
	}
	P.bHasWeight = true;
	P.Weight = A.Weights;
	P.bHasBodyMorphs = true;
	for (const FCEBodyMorph& M : A.BodyMorphs) if (M.Keyword.IsNull()) P.BodyMorphs.Emplace(M.Name, M.Value);
	P.bHasOverlays = true;
	for (const FCEOverlay& O : A.Overlays)
	{
		// Stored as "<plugin>|<id>"; presets name the id.
		FLooksPresetOverlay Overlay;
		FString Plugin;
		if (!O.Key.Split(TEXT("|"), &Plugin, &Overlay.Template)) Overlay.Template = O.Key;
		Overlay.Priority = O.Priority;
		Overlay.Tint = O.Tint;
		Overlay.Offset = O.Offset;
		Overlay.Scale = O.Scale;
		P.Overlays.Add(MoveTemp(Overlay));
	}
	P.Skin = A.Skin;
	return P;
}

void CEWorld::SetFacePreset(const FCECharGenFaceGroup& Group, FCEAppearance& Appearance, int32 Preset)
{
	for (const uint32 Key : Group.Keys) Appearance.SetMorph(Key, 0.f);
	if (Group.Keys.IsValidIndex(Preset)) Appearance.SetMorph(Group.Keys[Preset], 1.f);
}

int32 CEWorld::GetFacePreset(const FCECharGenFaceGroup& Group, const FCEAppearance& Appearance)
{
	int32 Best = INDEX_NONE;
	float BestValue = 0.f;
	for (int32 i = 0; i < Group.Keys.Num(); ++i)
	{
		const float V = Appearance.GetMorph(Group.Keys[i]);
		if (V > BestValue) { Best = i; BestValue = V; }
	}
	return Best;
}
