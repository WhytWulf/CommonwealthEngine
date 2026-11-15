// SPDX-License-Identifier: MIT
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEGameData.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
#include "CEData/RenderRecords.h"
#include "Misc/Paths.h"
#include "CEData/DataVfs.h"
#include "CEWorld/CECoordinates.h"

namespace
{
	template <typename T, typename F>
	bool ReadAs(const FCEGameData& Data, const FFormKey& Key, T& Out, F&& Decode)
	{
		FRecordData Record;
		FString Error;
		return !Key.IsNull() && Data.GetDatabase().Read(Key, Record, Error) && Decode(Record, Out);
	}
}

FFormKey CEWorld::ResolveNpc(const FCEGameData& Data, const FFormKey& Base, uint16 Part, uint32 Seed)
{
	FFormKey At = Base;
	for (int32 Depth = 0; Depth < 16 && !At.IsNull(); ++Depth)
	{
		FRecordData Record;
		FString Error;
		if (!Data.GetDatabase().Read(At, Record, Error)) return FFormKey();
		if (Record.Type == CEData::MakeTag("LVLN"))
		{
			// The game picks by the player's level: entries up to it (the highest such, or any of them for "all levels").
			FLeveledList List;
			if (!CEData::DecodeLeveledList(Record, List) || List.Entries.IsEmpty()) return FFormKey();
			constexpr uint16 Level = 1;
			uint16 Lowest = MAX_uint16, Highest = 0;
			for (const FLeveledList::FEntry& E : List.Entries) Lowest = FMath::Min(Lowest, E.Level);
			const uint16 Cap = FMath::Max(Level, Lowest);
			for (const FLeveledList::FEntry& E : List.Entries) if (E.Level <= Cap) Highest = FMath::Max(Highest, E.Level);
			TArray<FFormKey> Choices;
			for (const FLeveledList::FEntry& E : List.Entries)
			{
				if (E.Level <= Cap && ((List.Flags & 0x1) || E.Level == Highest)) Choices.Add(E.Form);
			}
			At = Choices[int32(Seed % uint32(Choices.Num()))];
			Seed = Seed * 1103515245u + 12345u;
			continue;
		}
		FNpcInfo Npc;
		if (!CEData::DecodeNpc(Record, Npc)) return FFormKey();
		const FFormKey Template = Part ? Npc.TemplateFor(Part) : FFormKey();
		if (Template.IsNull()) return At;
		At = Template;
	}
	return FFormKey();
}

FCEAppearance CEWorld::AppearanceOf(const FCEGameData& Data, const FFormKey& Base, uint32 Seed)
{
	FCEAppearance Out;
	FNpcInfo Info;
	const FFormKey Npc = ResolveNpc(Data, Base, FNpcInfo::UseTraits, Seed);
	if (ReadAs(Data, Npc, Info, &CEData::DecodeNpc))
	{
		Out.Race = Info.Race;
		Out.bFemale = Info.bFemale;
		for (const FFormKey& Part : Info.HeadParts) Out.HeadParts.Add(Part);
		Out.Weights = Info.Weights;
		if (!Info.HairColor.IsNull()) Out.HairColor = FCEFormRef(Info.HairColor);
		for (const TPair<uint32, float>& M : Info.Morphs) Out.SetMorph(M.Key, M.Value * Info.MorphIntensity);
		for (const FFaceRegionValue& V : Info.FaceRegions)
		{
			FCEFaceRegion R;
			R.Id = V.Id;
			R.Position = V.Position;
			R.Rotation = V.Rotation;
			R.Scale = V.Scale;
			Out.SetFaceRegion(R);
		}
	}
	// The default outfit: the inventory template's (leveled items pick one entry, by the same seed).
	FNpcInfo Dresser;
	if (ReadAs(Data, ResolveNpc(Data, Base, FNpcInfo::UseInventory, Seed), Dresser, &CEData::DecodeNpc) && !Dresser.DefaultOutfit.IsNull())
	{
		FRecordData Record;
		FString Error;
		TArray<FFormKey> Items;
		if (Data.GetDatabase().Read(Dresser.DefaultOutfit, Record, Error) && CEData::DecodeOutfit(Record, Items))
		{
			uint32 Pick = Seed ^ 0x9E3779B9u;
			for (FFormKey Item : Items)
			{
				for (int32 Depth = 0; Depth < 8 && !Item.IsNull(); ++Depth)
				{
					FRecordData ItemRecord;
					if (!Data.GetDatabase().Read(Item, ItemRecord, Error)) { Item = FFormKey(); break; }
					if (ItemRecord.Type == CEData::MakeTag("ARMO")) break;
					FLeveledList List;
					if (!CEData::DecodeLeveledList(ItemRecord, List) || List.Entries.IsEmpty()) { Item = FFormKey(); break; }
					Item = List.Entries[int32(Pick % uint32(List.Entries.Num()))].Form;
					Pick = Pick * 1103515245u + 12345u;
				}
				if (!Item.IsNull()) Out.Worn.Add(Item);
			}
		}
	}
	return Out;
}

bool CEWorld::ResolveLook(const FCEGameData& Data, const FCEAppearance& Appearance, FCEActorLook& Out, FString& OutError)
{
	Out = FCEActorLook();
	const FFormKey Race = Appearance.Race.ToKey();
	FRaceInfo RaceInfo;
	if (!ReadAs(Data, Race, RaceInfo, &CEData::DecodeRace))
	{
		OutError = FString::Printf(TEXT("race %s can't be read"), *Race.ToString());
		return false;
	}
	Out.Skeleton = Appearance.bFemale && !RaceInfo.FemaleSkeleton.IsEmpty() ? RaceInfo.FemaleSkeleton : RaceInfo.MaleSkeleton;
	Out.AnimationSkeleton = Out.Skeleton;
	// Face sculpt: the race's regions move face bones, which the "_faceBones" skeleton and head parts have.
	bool bFaceBones = false;
	if (Appearance.FaceRegions.Num())
	{
		const TSharedPtr<const TArray<FFaceRegion>> Regions = Data.GetFaceRegions(RaceInfo.EditorId, Appearance.bFemale);
		const FString Base = FPaths::GetPath(Out.Skeleton) / FPaths::GetBaseFilename(Out.Skeleton);
		FString FaceSkeleton = Base + (Appearance.bFemale ? TEXT("_female_facebones.nif") : TEXT("_facebones.nif"));
		if (!Data.GetVfs().Exists(FaceSkeleton)) FaceSkeleton = Base + TEXT("_facebones.nif");
		if (Regions && Data.GetVfs().Exists(FaceSkeleton))
		{
			bFaceBones = true;
			Out.Skeleton = FaceSkeleton;
			TArray<FFaceRegionValue> Values;
			for (const FCEFaceRegion& R : Appearance.FaceRegions)
			{
				FFaceRegionValue& V = Values.AddDefaulted_GetRef();
				V.Id = R.Id;
				V.Position = R.Position;
				V.Rotation = R.Rotation;
				V.Scale = R.Scale;
			}
			for (const FFaceBoneOffset& O : CEData::FaceBoneOffsets(*Regions, Values))
			{
				const FQuat4f Rotation(CEWorld::ToUnrealRotation(FMath::DegreesToRadians(O.RotationDegrees)));
				const FVector3f Translation = CEWorld::ToUnrealDirection(O.Translation) * float(CEWorld::UnitsToCm);
				Out.FaceBones.Emplace(O.Bone, FTransform3f(Rotation, Translation, FVector3f(1.f) + O.Scale));
			}
		}
	}
	// A head part's face-bones variant, when sculpting and it has one.
	auto FaceBonesModel = [&](const FString& Model)
	{
		if (!bFaceBones || Model.IsEmpty()) return Model;
		const FString Variant = FPaths::GetPath(Model) / FPaths::GetBaseFilename(Model) + TEXT("_facebones.nif");
		return Data.GetVfs().Exists(Variant) ? Variant : Model;
	};
	// Body shape: the race's bone scales for the weights (normalised: they're a point in the thin-muscular-large triangle).
	{
		FVector3f W = Appearance.Weights.ComponentMax(FVector3f::ZeroVector);
		const float Sum = W.X + W.Y + W.Z;
		W = Sum > 1e-4f ? W / Sum : FVector3f(1.f / 3.f);
		for (const FRaceBoneScale& Scale : RaceInfo.BoneScales[Appearance.bFemale ? 1 : 0])
		{
			Out.BoneScales.Emplace(Scale.Bone, Scale.For(W));
		}
	}

	// Worn armour first: each piece's first addon fitting the race, and the slots it takes.
	uint32 Covered = 0;
	for (const FCEFormRef& WornRef : Appearance.Worn)
	{
		FArmorInfo Armor;
		if (!ReadAs(Data, WornRef.ToKey(), Armor, &CEData::DecodeArmor) || (Armor.Slots & Covered)) continue;
		for (const FFormKey& AddonKey : Armor.Addons)
		{
			FArmorAddonInfo Addon;
			if (!ReadAs(Data, AddonKey, Addon, &CEData::DecodeArmorAddon) || !Addon.FitsRace(Race)) continue;
			const FString& Model = Addon.Models.For(Appearance.bFemale);
			if (!Model.IsEmpty()) Out.Body.AddUnique(Model);
		}
		Covered |= Armor.Slots;
	}
	// Then the naked body where nothing covers it: the race's skin armour, each addon that fits the race.
	FArmorInfo Skin;
	if (ReadAs(Data, RaceInfo.Skin, Skin, &CEData::DecodeArmor))
	{
		for (const FFormKey& AddonKey : Skin.Addons)
		{
			FArmorAddonInfo Addon;
			if (ReadAs(Data, AddonKey, Addon, &CEData::DecodeArmorAddon) && Addon.FitsRace(Race) && !(Addon.Slots & Covered))
			{
				const FString& Model = Addon.Models.For(Appearance.bFemale);
				if (!Model.IsEmpty()) Out.Body.AddUnique(Model);
			}
		}
	}
	// Hats hide hair (slot 30 hair top, 46 headband).
	const bool bHairHidden = (Covered & ((1u << 0) | (1u << 16))) != 0;

	// Head parts and the parts they bring, skipping those made for the other sex.
	// Hair, beards and brows (and what they bring along: hairlines) take the hair colour.
	TFunction<void(const FFormKey&, int32, bool)> AddPart = [&](const FFormKey& Key, int32 Depth, bool bParentHair)
	{
		FHeadPartInfo Part;
		if (Depth > 4 || !ReadAs(Data, Key, Part, &CEData::DecodeHeadPart)) return;
		const uint8 SexFlags = Part.Flags & 0x6;
		if (SexFlags != 0 && !(SexFlags & (Appearance.bFemale ? 0x4 : 0x2))) return;
		if (bHairHidden && Part.Type == EHeadPartType::Hair) return;
		const bool bHair = bParentHair || Part.Type == EHeadPartType::Hair || Part.Type == EHeadPartType::FacialHair || Part.Type == EHeadPartType::Eyebrows;
		const FString Model = FaceBonesModel(Part.Model);
		if (!Model.IsEmpty() && !Out.Head.Contains(Model))
		{
			Out.Head.Add(Model);
			Out.HeadIsHair.Add(bHair);
			Out.HeadMorphFiles.Add(Part.ChargenMorphs.IsEmpty() ? FString() : CEData::MeshDataPath(Part.ChargenMorphs));
		}
		for (const FFormKey& Extra : Part.ExtraParts) AddPart(Extra, Depth + 1, bHair);
	};
	for (const FCEFormRef& Part : Appearance.HeadParts) AddPart(Part.ToKey(), 0, false);
	// Face shape: each set preset applies its morph; a slider applies its minus or plus morph by how far it's set.
	for (const FCEMorphValue& M : Appearance.Morphs)
	{
		bool bFound = false;
		for (const FRaceMorphGroup& Group : RaceInfo.MorphGroups[Appearance.bFemale ? 1 : 0])
		{
			for (const FRaceMorphPreset& Preset : Group.Presets)
			{
				if (Preset.Id != M.Key) continue;
				if (!Preset.Morph.IsEmpty()) Out.FaceMorphs.Emplace(Preset.Morph, M.Value);
				bFound = true;
				break;
			}
			if (bFound) break;
		}
		if (bFound) continue;
		for (const FRaceMorphSlider& Slider : RaceInfo.MorphSliders)
		{
			if (Slider.Id != M.Key) continue;
			const FString& Morph = M.Value < 0.f ? Slider.Minus : Slider.Plus;
			if (!Morph.IsEmpty()) Out.FaceMorphs.Emplace(Morph, FMath::Abs(M.Value));
			break;
		}
	}
	// The hair colour: a row of the hair gradient (the extended one for colours that say so).
	FColorInfo Color;
	if (!Appearance.HairColor.IsNull() && ReadAs(Data, Appearance.HairColor.ToKey(), Color, &CEData::DecodeColor) && Color.IsRemap())
	{
		Out.HairRow = Color.RemapIndex;
		Out.HairLut = (Color.Flags & 0x4) && Data.GetVfs().Exists(TEXT("textures/actors/character/hair/luts/extrahaircolors.dds"))
			? TEXT("textures/actors/character/hair/luts/extrahaircolors.dds") : TEXT("textures/actors/character/hair/haircolor_lgrad_d.dds");
	}
	return true;
}
