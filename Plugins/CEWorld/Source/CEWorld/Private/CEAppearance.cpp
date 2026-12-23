// SPDX-License-Identifier: MIT
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
#include "CEData/RenderRecords.h"
#include "Misc/Paths.h"
#include "CEData/DataVfs.h"
#include "CEWorld/CECoordinates.h"
#include "CEData/LooksMenuOverlays.h"
#include "CEData/LooksMenuBody.h"
#include "CEData/LooksMenuPresets.h"
#include "Algo/StableSort.h"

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

namespace
{
	/** A texture set's diffuse, normal and smoothness/specular (empty if it can't be read). */
	FCETextureSwap TextureSwapOf(const FCEGameData& Data, const FFormKey& Key)
	{
		FCETextureSwap Swap;
		FTextureSetInfo Set;
		if (!ReadAs(Data, Key, Set, &CEData::DecodeTextureSet)) return Swap;
		Swap.Diffuse = Set.Textures[0];
		Swap.Normal = Set.Textures[1];
		Swap.SmoothSpec = Set.Textures[7];
		return Swap;
	}
}

namespace
{
	FLinearColor StoredColor(const FColor& C) { return FLinearColor(C.R / 255.f, C.G / 255.f, C.B / 255.f, 1.f); }

	/** The colour and blend a tint setting gives its option: its template colour, else its own colour. */
	void TintColor(const FCEGameData& Data, const FRaceTintOption& Option, const FCETint& Tint, FLinearColor& OutColor, ETintBlend& OutBlend, float& OutAlpha)
	{
		OutColor = StoredColor(Tint.Color);
		// Without its own blend (TTEB) an option blends as its colours do; skin tone and the skin region masks
		// (forehead, eyes, nose, ears, cheeks, mouth, neck) tint the skin rather than paint over it (the "soft light"
		// their colours use, drawn as M_CE_TintLayer does).
		OutBlend = Option.Blend != ETintBlend::Default ? Option.Blend
			: Option.Templates.Num() ? Option.Templates[0].Blend
			: Option.Slot <= 6 || Option.Slot == 12 ? ETintBlend::SoftLight : ETintBlend::Default;
		OutAlpha = 1.f;
		if (const FRaceTintTemplate* T = Tint.Template >= 0 ? Option.FindTemplate(Tint.Template) : nullptr)
		{
			FColorInfo Color;
			if (ReadAs(Data, T->Color, Color, &CEData::DecodeColor) && !Color.IsRemap()) OutColor = StoredColor(Color.Color);
			if (T->Blend != ETintBlend::Default) OutBlend = T->Blend;
			OutAlpha = T->Alpha;
		}
	}

	/**
	 * Face tint layers in the race's option order, the skin tone first; the skin tone also tints the rest of the skin.
	 * Settings for options the race doesn't have (another race's, a mod that's gone) are skipped.
	 */
	void ResolveTints(const FCEGameData& Data, const FRaceInfo& Race, const FCEAppearance& Appearance, FCEActorLook& Out)
	{
		const TArray<FRaceTintGroup>& Groups = Race.TintGroups[Appearance.bFemale ? 1 : 0];
		auto MakeLayer = [&](const FRaceTintOption& Option, const FCETint& Tint)
		{
			FCETintLayer Layer;
			ETintBlend Blend;
			float Alpha;
			TintColor(Data, Option, Tint, Layer.Color, Blend, Alpha);
			Layer.Texture = Option.Textures[0];
			Layer.bDetail = Option.IsDetail();
			Layer.Amount = FMath::Clamp(Tint.Value * Alpha, 0.f, 1.f);
			Layer.Blend = uint8(Blend);
			if (Layer.bDetail && Tint.Template < 0) Layer.Color = FLinearColor::White; // details carry their own colour
			return Layer;
		};
		auto Usable = [&](const FRaceTintOption& Option) -> const FCETint*
		{
			const FCETint* Tint = Appearance.FindTint(Option.Index);
			return Tint && Tint->Value > 0.f && Option.Textures.Num() && !Option.Textures[0].IsEmpty() ? Tint : nullptr;
		};
		// The skin tone first.
		FLinearColor SkinColor = FLinearColor::White;
		for (const FRaceTintGroup& Group : Groups)
		{
			for (const FRaceTintOption& Option : Group.Options)
			{
				const FCETint* Tint = Option.Slot == 12 ? Usable(Option) : nullptr;
				if (!Tint || Out.FaceTint.Num()) continue;
				FCETintLayer Layer = MakeLayer(Option, *Tint);
				// Drawn on the face as the rest of the skin takes it (a multiply: see SkinTint), so face and body
				// match; as soft light (its records' blend) a pale tone lifts the face above the body.
				Layer.Blend = uint8(ETintBlend::Multiply);
				SkinColor = Layer.Color;
				Out.SkinTone = FLinearColor(Layer.Color.R, Layer.Color.G, Layer.Color.B, Layer.Amount);
				Out.FaceTint.Add(Layer);
			}
		}
		// (No skin tone set: the face's own colour. The game's presets and many NPCs have none.)
		if (!Out.FaceTint.Num() && UE_LOG_ACTIVE(LogCEWorld, Verbose))
		{
			FString Report;
			for (const FRaceTintGroup& Group : Groups)
			{
				for (const FRaceTintOption& Option : Group.Options)
				{
					const FCETint* Tint = Appearance.FindTint(Option.Index);
					if (Option.Slot == 12 || Tint) Report += FString::Printf(TEXT(" [%d slot %d tex %s set %s]"), Option.Index, Option.Slot, Option.Textures.Num() ? *Option.Textures[0] : TEXT("-"),
						Tint ? *FString::Printf(TEXT("%.2f t%d"), Tint->Value, Tint->Template) : TEXT("no"));
				}
			}
			FString Have;
			for (const FCETint& T : Appearance.Tints) Have += FString::Printf(TEXT(" %d"), T.Index);
			UE_LOG(LogCEWorld, Verbose, TEXT("Tints: no skin tone (%s, %d groups):%s; appearance has%s"), Appearance.bFemale ? TEXT("female") : TEXT("male"), Groups.Num(), *Report, *Have);
		}
		for (const FRaceTintGroup& Group : Groups)
		{
			for (const FRaceTintOption& Option : Group.Options)
			{
				const FCETint* Tint = Option.Slot != 12 ? Usable(Option) : nullptr;
				if (!Tint) continue;
				FCETintLayer Layer = MakeLayer(Option, *Tint);
				// "Takes the skin tone": plain layers drawn in the skin's own colour (relative blends already follow it).
				if ((Option.Flags & 0x4) && Layer.Blend == uint8(ETintBlend::Default)) Layer.Color *= SkinColor;
				Out.FaceTint.Add(Layer);
			}
		}
	}
}

FFormKey CEWorld::ResolveNpc(const FCEGameData& Data, const FFormKey& Base, uint16 Part, uint32 Seed, int32 Level)
{
	FFormKey At = Base;
	for (int32 Depth = 0; Depth < 16 && !At.IsNull(); ++Depth)
	{
		FRecordData Record;
		FString Error;
		if (!Data.GetDatabase().Read(At, Record, Error)) return FFormKey();
		if (Record.Type == CEData::MakeTag("LVLN"))
		{
			// The game picks by the level of where it stands (its encounter zone's, scaled by the reference's level
			// modifier): entries up to it (the highest such, or any of them for "all levels").
			FLeveledList List;
			if (!CEData::DecodeLeveledList(Record, List) || List.Entries.IsEmpty()) return FFormKey();
			const TArray<const FLeveledList::FEntry*> Choices = List.Eligible(FMath::Max(1, Level), true);
			if (Choices.IsEmpty()) return FFormKey();
			At = Choices[int32(Seed % uint32(Choices.Num()))]->Form;
			Seed = Seed * 1103515245u + 12345u;
			continue;
		}
		FNpcInfo Npc;
		if (!CEData::DecodeNpc(Record, Npc)) return FFormKey();
		const FFormKey Template = Part ? Npc.TemplateFor(Part) : FFormKey();
		if (Template.IsNull()) return At;
		// A template that isn't an actor (vanilla settlers' inventory entry points at a form that doesn't exist):
		// the NPC's own (its own outfit) rather than none.
		FRecordData Next;
		if (!Data.GetDatabase().Read(Template, Next, Error) || (Next.Type != CEData::MakeTag("NPC_") && Next.Type != CEData::MakeTag("LVLN"))) return At;
		At = Template;
	}
	return FFormKey();
}

FCEAppearance CEWorld::AppearanceOf(const FCEGameData& Data, const FFormKey& Base, uint32 Seed, int32 Level)
{
	FCEAppearance Out;
	FNpcInfo Info;
	const FFormKey Npc = ResolveNpc(Data, Base, FNpcInfo::UseTraits, Seed, Level);
	if (ReadAs(Data, Npc, Info, &CEData::DecodeNpc))
	{
		Out.Race = Info.Race;
		Out.bFemale = Info.bFemale;
		for (const FFormKey& Part : Info.HeadParts) Out.HeadParts.Add(Part);
		Out.Weights = Info.Weights;
		if (!Info.HairColor.IsNull()) Out.HairColor = FCEFormRef(Info.HairColor);
		if (!Info.FaceTextureSet.IsNull()) Out.FaceTextures = FCEFormRef(Info.FaceTextureSet);
		Out.FaceGen = FCEFormRef(Npc);
		for (const FFormKey& Mod : Info.TemplateMods) Out.Parts.Add(FCEFormRef(Mod)); // repeats too: three eyes
		for (const TPair<uint32, float>& M : Info.Morphs) Out.SetMorph(M.Key, M.Value * Info.MorphIntensity);
		for (const FNpcInfo::FTint& T : Info.Tints)
		{
			FCETint Tint;
			Tint.Index = T.Index;
			Tint.Value = T.Value;
			Tint.Template = T.Template;
			Tint.Color = T.Color;
			Out.SetTint(Tint);
		}
		for (const FFaceRegionValue& V : Info.FaceRegions)
		{
			FCEFaceRegion R;
			R.Id = V.Id;
			R.Position = V.Position;
			R.Rotation = V.Rotation;
			R.Scale = V.Scale;
			Out.SetFaceRegion(R);
		}
		// Body sliders from BodyGen (a template picked per NPC; placed copies of one base differ by their seed).
		FRecordData RaceRecord;
		FString Error;
		const FString RaceId = Data.GetDatabase().Read(Info.Race, RaceRecord, Error) ? RaceRecord.GetString(CEData::MakeTag("EDID")) : FString();
		const uint32 BodySeed = HashCombine(GetTypeHash(Npc.Plugin), HashCombine(Npc.LocalId, Seed));
		for (const TPair<FString, float>& M : Data.GetBodyGen().Pick(Npc.Plugin.ToString(), Npc.LocalId, Info.bFemale, RaceId, BodySeed))
		{
			Out.SetBodyMorph(M.Key, M.Value);
		}
	}
	// The default outfit: the inventory template's (leveled items pick one entry, by the same seed).
	FNpcInfo Dresser;
	if (ReadAs(Data, ResolveNpc(Data, Base, FNpcInfo::UseInventory, Seed, Level), Dresser, &CEData::DecodeNpc) && !Dresser.DefaultOutfit.IsNull())
	{
		for (const FFormKey& Item : CEWorld::OutfitItems(Data, Dresser.DefaultOutfit, Seed, Level)) Out.Worn.Add(Item);
	}
	return Out;
}

TArray<FFormKey> CEWorld::OutfitItems(const FCEGameData& Data, const FFormKey& Outfit, uint32 Seed, int32 Level)
{
	TArray<FFormKey> Out;
	FRecordData Record;
	FString Error;
	TArray<FFormKey> Items;
	if (!Data.GetDatabase().Read(Outfit, Record, Error) || !CEData::DecodeOutfit(Record, Items)) return Out;
	// Leveled lists as the game resolves them: a list flagged "use all" gives every entry (an outfit's top, bottom,
	// boots, hat lists, which clothing mods add to); otherwise one pick at the wearer's level. The list's and each
	// entry's chance of none are rolled (seeded: the same NPC dresses the same each time).
	uint32 Pick = Seed ^ 0x9E3779B9u;
	auto Next = [&Pick]() { Pick = Pick * 1103515245u + 12345u; return (Pick >> 8) % 100u; };
	TFunction<void(const FFormKey&, int32)> Resolve = [&](const FFormKey& Item, int32 Depth)
	{
		if (Item.IsNull() || Depth > 8) return;
		FRecordData ItemRecord;
		if (!Data.GetDatabase().Read(Item, ItemRecord, Error)) return;
		if (ItemRecord.Type == CEData::MakeTag("ARMO")) { Out.AddUnique(Item); return; }
		FLeveledList List;
		if (!CEData::DecodeLeveledList(ItemRecord, List) || List.Entries.IsEmpty()) return;
		if (List.ChanceNone > 0 && Next() < List.ChanceNone) return;
		if (List.Flags & 0x4)
		{
			for (const FLeveledList::FEntry& E : List.Entries)
			{
				if (Level > 0 && E.Level > Level) continue;
				if (E.ChanceNone > 0 && Next() < E.ChanceNone) continue;
				Resolve(E.Form, Depth + 1);
			}
			return;
		}
		const TArray<const FLeveledList::FEntry*> Choices = List.Eligible(Level > 0 ? Level : MAX_int32, true);
		if (Choices.IsEmpty()) return;
		Next();
		const FLeveledList::FEntry* Chosen = Choices[int32((Pick >> 4) % uint32(Choices.Num()))];
		if (Chosen->ChanceNone > 0 && Next() < Chosen->ChanceNone) return;
		Resolve(Chosen->Form, Depth + 1);
	};
	for (const FFormKey& Item : Items) Resolve(Item, 0);
	return Out;
}

namespace
{
	/** Whether an item's record has a keyword (by editor ID, looked up once per data set). */
	bool HasKeywordNamed(const FCEGameData& Data, const FFormKey& Item, const TCHAR* Keyword)
	{
		const FFormDatabase& Db = Data.GetDatabase();
		const FFormKey Wanted = Db.FindByEditorId(CEData::MakeTag("KYWD"), Keyword);
		FRecordData R;
		FString Error;
		if (Wanted.IsNull() || Item.IsNull() || !Db.Read(Item, R, Error)) return false;
		const TConstArrayView<uint8> K = R.Get(CEData::MakeTag("KWDA"));
		for (int32 i = 0; i + 4 <= K.Num(); i += 4)
		{
			uint32 Id;
			FMemory::Memcpy(&Id, K.GetData() + i, 4);
			if (R.ResolveFormId(Id) == Wanted) return true;
		}
		return false;
	}
}

bool CEWorld::IsPowerArmorItem(const FCEGameData& Data, const FFormKey& Item) { return HasKeywordNamed(Data, Item, TEXT("ArmorTypePower")); }
bool CEWorld::IsPowerArmorFurniture(const FCEGameData& Data, const FFormKey& Furniture) { return HasKeywordNamed(Data, Furniture, TEXT("FurnitureTypePowerArmor")); }
bool CEWorld::IsPowerArmorFrame(const FCEGameData& Data, const FFormKey& Item) { return HasKeywordNamed(Data, Item, TEXT("isPowerArmorFrame")); }

FFormKey CEWorld::BodyRaceOf(const FCEGameData& Data, const FCEAppearance& Appearance)
{
	for (const FCEFormRef& Worn : Appearance.Worn)
	{
		if (!IsPowerArmorFrame(Data, Worn.ToKey())) continue;
		const FFormKey Frame = Data.GetDatabase().FindByEditorId(CEData::MakeTag("RACE"), TEXT("PowerArmorRace"));
		if (!Frame.IsNull()) return Frame;
	}
	return Appearance.Race.ToKey();
}

FString CEWorld::FaceBonesSkeleton(const FCEGameData& Data, const FString& Skeleton, bool bFemale)
{
	if (Skeleton.IsEmpty()) return FString();
	const FString Base = FPaths::GetPath(Skeleton) / FPaths::GetBaseFilename(Skeleton);
	if (Base.EndsWith(TEXT("_facebones"), ESearchCase::IgnoreCase)) return Skeleton;
	for (const TCHAR* Suffix : { bFemale ? TEXT("_female_facebones.nif") : TEXT("_facebones.nif"), TEXT("_facebones.nif") })
	{
		if (Data.GetVfs().Exists(Base + Suffix)) return Base + Suffix;
	}
	return FString();
}

bool CEWorld::ResolveLook(const FCEGameData& Data, const FCEAppearance& Appearance, FCEActorLook& Out, FString& OutError)
{
	Out = FCEActorLook();
	const FFormKey Race = Appearance.Race.ToKey();
	// In power armour: built on the frame's race (skeleton, shape), the wearer's own race still choosing what they wear.
	const FFormKey BodyRace = BodyRaceOf(Data, Appearance);
	FRaceInfo RaceInfo;
	if (!ReadAs(Data, BodyRace, RaceInfo, &CEData::DecodeRace))
	{
		OutError = FString::Printf(TEXT("race %s can't be read"), *BodyRace.ToString());
		return false;
	}
	FRaceInfo OwnRaceInfo;
	if (BodyRace != Race && !ReadAs(Data, Race, OwnRaceInfo, &CEData::DecodeRace)) OwnRaceInfo = RaceInfo;
	const FRaceInfo& WearerRace = BodyRace != Race ? OwnRaceInfo : RaceInfo;
	auto Fits = [&](const FArmorAddonInfo& Addon) { return Addon.FitsRace(Race) || (BodyRace != Race && Addon.FitsRace(BodyRace)); };
	// Made for a race on the same skeleton: used only when nothing of a piece fits the race itself (Beast Master's
	// workshop dogs are Wasteland Workshop raider dogs in the raider dog's skin and gear, whose addons name only the
	// vanilla race; drawn as nothing at all otherwise).
	TMap<FFormKey, bool> SkeletonMatches;
	auto SameSkeleton = [&](const FArmorAddonInfo& Addon)
	{
		if (const bool* Known = SkeletonMatches.Find(Addon.Race)) return *Known;
		FRaceInfo AddonRace;
		const bool bSame = ReadAs(Data, Addon.Race, AddonRace, &CEData::DecodeRace) && !AddonRace.MaleSkeleton.IsEmpty()
			&& AddonRace.MaleSkeleton.Equals(RaceInfo.MaleSkeleton, ESearchCase::IgnoreCase);
		return SkeletonMatches.Add(Addon.Race, bSame);
	};
	Out.Skeleton = Appearance.bFemale && !RaceInfo.FemaleSkeleton.IsEmpty() ? RaceInfo.FemaleSkeleton : RaceInfo.MaleSkeleton;
	Out.AnimationSkeleton = Out.Skeleton;
	Out.bFlies = RaceInfo.bFlies;
	// Face sculpt: the race's regions move face bones, which the "_faceBones" skeleton and head parts have.
	bool bFaceBones = false;
	if (Appearance.FaceRegions.Num())
	{
		const TSharedPtr<const TArray<FFaceRegion>> Regions = Data.GetFaceRegions(WearerRace.EditorId, Appearance.bFemale);
		const FString FaceSkeleton = FaceBonesSkeleton(Data, Out.Skeleton, Appearance.bFemale);
		if (Regions && !FaceSkeleton.IsEmpty())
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
		// (No usable shape, as creatures' "unset" FLT_MAX: the race's default.)
		FVector3f W = Appearance.Weights.ComponentMax(FVector3f::ZeroVector);
		if (!(W.X < 100.f && W.Y < 100.f && W.Z < 100.f)) W = RaceInfo.DefaultWeights[Appearance.bFemale ? 1 : 0].ComponentMax(FVector3f::ZeroVector);
		const float Sum = W.X + W.Y + W.Z;
		W = Sum > 1e-4f && Sum < 300.f ? W / Sum : FVector3f(1.f / 3.f);
		for (const FRaceBoneScale& Scale : RaceInfo.BoneScales[Appearance.bFemale ? 1 : 0])
		{
			Out.BoneScales.Emplace(Scale.Bone, Scale.For(W));
		}
	}

	// A LooksMenu skin override (one the machine has, made for the sex): another skin armour, head rear and face textures.
	const FLooksSkin* SkinOverride = Appearance.Skin.IsEmpty() ? nullptr : Data.FindLooksSkin(Appearance.Skin);
	if (SkinOverride && !SkinOverride->Fits(Appearance.bFemale)) SkinOverride = nullptr;
	const int32 Sex = Appearance.bFemale ? 1 : 0;
	auto AddBody = [&](const FString& Model, const FArmorAddonInfo& Addon)
	{
		Out.Body.Add(Model);
		Out.BodySlots.Add(Addon.Slots);
		Out.BodySkinTextures.Add(TextureSwapOf(Data, Addon.SkinTexture[Sex]));
		// Only addons with a first-person model of their own show in first person (the game's view has no legs or head).
		const FString& First = Addon.Models.For(Appearance.bFemale, true);
		if (!First.IsEmpty() && First != Model && !Out.FirstPersonBody.Contains(First))
		{
			Out.FirstPersonBody.Add(First);
			Out.FirstPersonSkinTextures.Add(TextureSwapOf(Data, Addon.SkinTexture[Sex]));
			Out.FirstPersonSlots.Add(Addon.Slots);
		}
	};

	// An addon's art object: its model, once.
	auto AddArt = [&](const FArmorAddonInfo& Addon)
	{
		FRecordData Art;
		FString ArtError;
		if (Addon.ArtObject.IsNull() || !Data.GetDatabase().Read(Addon.ArtObject, Art, ArtError)) return;
		const FString Model = Art.GetString(CEData::MakeTag("MODL"));
		if (!Model.IsEmpty() && !Out.ArtObjects.Contains(Model)) Out.ArtObjects.Add(Model);
	};
	// Worn armour first: each piece's first addon fitting the race, and the slots it takes.
	uint32 Covered = 0;
	auto Wear = [&](const FFormKey& Item)
	{
		FArmorInfo Armor;
		if (!ReadAs(Data, Item, Armor, &CEData::DecodeArmor) || (Armor.Slots & Covered))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Wear %s: not armour, or its slots 0x%x already covered"), *Item.ToString(), Armor.Slots);
			return;
		}
		bool bAnyFits = false;
		for (const FFormKey& AddonKey : Armor.AddonsFor(0))
		{
			FArmorAddonInfo Addon;
			bAnyFits |= ReadAs(Data, AddonKey, Addon, &CEData::DecodeArmorAddon) && Fits(Addon);
		}
		for (const FFormKey& AddonKey : Armor.AddonsFor(0))
		{
			FArmorAddonInfo Addon;
			if (!ReadAs(Data, AddonKey, Addon, &CEData::DecodeArmorAddon) || !(bAnyFits ? Fits(Addon) : SameSkeleton(Addon)))
			{
				UE_LOG(LogCEWorld, Verbose, TEXT("Wear %s: addon %s doesn't fit race %s"), *Item.ToString(), *AddonKey.ToString(), *Race.ToString());
				continue;
			}
			const FString& Model = Addon.Models.For(Appearance.bFemale);
			UE_LOG(LogCEWorld, Verbose, TEXT("Wear %s: addon %s model '%s'"), *Item.ToString(), *AddonKey.ToString(), *Model);
			if (!Model.IsEmpty() && !Out.Body.Contains(Model)) AddBody(Model, Addon);
			AddArt(Addon);
		}
		// A power armour piece's plating is its mods' models (PA_T45_Torso: PA_T45_Body.nif), its addon only the
		// mount (ArmorPABody.nif): its default combination's (the pieces' own mods aren't carried here yet).
		const bool bPowerArmor = IsPowerArmorItem(Data, Item);
		if (bPowerArmor)
		{
			FRecordData Record;
			FString ModError;
			TArray<FFormKey> Mods;
			if (Data.GetDatabase().Read(Item, Record, ModError)) CEData::DecodeDefaultTemplateMods(Record, Mods);
			// On the piece's slots (a helmet's plating is head gear: unseen by its wearer in first person).
			FArmorAddonInfo Plating;
			Plating.Slots = Armor.Slots;
			for (const FFormKey& ModKey : Mods)
			{
				FObjectModInfo Mod;
				if (ReadAs(Data, ModKey, Mod, &CEData::DecodeObjectMod) && !Mod.Model.IsEmpty() && !Out.Body.Contains(Mod.Model)) AddBody(Mod.Model, Plating);
			}
		}
		// Power armour goes over the wearer, not instead of what they wear (their clothes show inside the frame); a
		// helmet still hides hair.
		Covered |= bPowerArmor ? (Armor.Slots & ((1u << 0) | (1u << 1))) : Armor.Slots;
	};
	if (Appearance.bShowOutfit)
	{
		// An outfit shown instead: what must always show, the outfit, then (if it goes over them) the worn pieces.
		for (const FCEFormRef& WornRef : Appearance.Worn) if (Appearance.OutfitAlwaysShown.Contains(WornRef)) Wear(WornRef.ToKey());
		for (const FCEFormRef& Shown : Appearance.ShownOutfit) Wear(Shown.ToKey());
		if (Appearance.bOutfitOverWorn) for (const FCEFormRef& WornRef : Appearance.Worn) Wear(WornRef.ToKey());
	}
	else for (const FCEFormRef& WornRef : Appearance.Worn) Wear(WornRef.ToKey());
	// Then the naked body where nothing covers it: the race's skin armour, each addon that fits the race.
	FArmorInfo Skin;
	const FFormKey OverrideSkin = SkinOverride ? CEData::ParseLooksForm(SkinOverride->Skin) : FFormKey();
	if ((!OverrideSkin.IsNull() && ReadAs(Data, OverrideSkin, Skin, &CEData::DecodeArmor)) || ReadAs(Data, WearerRace.Skin, Skin, &CEData::DecodeArmor))
	{
		const int32 BodiesBefore = Out.Body.Num();
		TArray<FArmorAddonInfo> SkinOnSkeleton;
		for (const FFormKey& AddonKey : Skin.Addons)
		{
			FArmorAddonInfo Addon;
			if (!ReadAs(Data, AddonKey, Addon, &CEData::DecodeArmorAddon) || (Addon.Slots & Covered)) continue;
			if (Addon.FitsRace(Race))
			{
				const FString& Model = Addon.Models.For(Appearance.bFemale);
				if (!Model.IsEmpty() && !Out.Body.Contains(Model)) AddBody(Model, Addon);
			}
			else
			{
				if (SameSkeleton(Addon)) SkinOnSkeleton.Add(MoveTemp(Addon));
			}
		}
		// Only when none of the skin fits the race at all: a creature drawn as nothing but what it wears.
		if (Out.Body.Num() == BodiesBefore)
		{
			for (const FArmorAddonInfo& Addon : SkinOnSkeleton)
			{
				const FString& Model = Addon.Models.For(Appearance.bFemale);
				if (!Model.IsEmpty() && !Out.Body.Contains(Model)) AddBody(Model, Addon);
			}
			if (SkinOnSkeleton.Num()) UE_LOG(LogCEWorld, Log, TEXT("Appearance: no skin addon fits race %s; %d made for races on its skeleton used"), *Race.ToString(), SkinOnSkeleton.Num());
		}
	}
	// Parts (robots): each mod's model and those of the mods it brings (a collection: its first).
	TFunction<void(const FFormKey&, int32)> AddModPart = [&](const FFormKey& Key, int32 Depth)
	{
		FObjectModInfo Mod;
		if (Depth > 4 || !ReadAs(Data, Key, Mod, &CEData::DecodeObjectMod)) return;
		if (!Mod.Model.IsEmpty()) AddBody(Mod.Model, FArmorAddonInfo());
		// An actor mod's forced inventory (property 1, a form added) is worn: Mr. Handy's thruster brings the armour
		// whose addon shows its flame.
		for (const FObjectModInfo::FProperty& P : Mod.Properties)
		{
			if (P.Property == 1 && P.ValueType == 4 && P.Function != 1 && !P.Form.IsNull()) Wear(P.Form);
		}
		for (const FObjectModInfo::FInclude& Include : Mod.Includes)
		{
			AddModPart(Include.Mod, Depth + 1);
			if (Mod.bCollection) break;
		}
	};
	for (const FCEFormRef& Part : Appearance.Parts) AddModPart(Part.ToKey(), 0);

	// Hats hide hair (slot 30 hair top, 46 headband).
	const bool bHairHidden = (Covered & ((1u << 0) | (1u << 16))) != 0;

	// Head parts and the parts they bring, skipping those made for the other sex.
	// Hair, beards and brows (and what they bring along: hairlines) take the hair colour.
	int32 FaceIndex = INDEX_NONE;
	TFunction<void(const FFormKey&, int32, bool)> AddPart = [&](const FFormKey& Key, int32 Depth, bool bParentHair)
	{
		FHeadPartInfo Part;
		if (Depth > 4 || !ReadAs(Data, Key, Part, &CEData::DecodeHeadPart))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Appearance: head part %s not read"), *Key.ToString());
			return;
		}
		// The skin override's rear of the head in place of this one.
		if (Part.Type == EHeadPartType::HeadRear && SkinOverride)
		{
			const FFormKey Rear = CEData::ParseLooksForm(SkinOverride->HeadRear[Sex]);
			FHeadPartInfo RearPart;
			if (!Rear.IsNull() && Rear != Key && ReadAs(Data, Rear, RearPart, &CEData::DecodeHeadPart)) Part = MoveTemp(RearPart);
		}
		const uint8 SexFlags = Part.Flags & 0x6;
		if (SexFlags != 0 && !(SexFlags & (Appearance.bFemale ? 0x4 : 0x2))) return;
		if (bHairHidden && Part.Type == EHeadPartType::Hair)
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Appearance: hair %s (%s) hidden by what's worn (slots %08x)"), *Key.ToString(), *Part.Model, Covered);
			return;
		}
		// Meat caps close a severed neck: only drawn once the head's off (dismemberment isn't done yet).
		if (Part.Type == EHeadPartType::Meatcaps) return;
		const bool bHair = bParentHair || Part.Type == EHeadPartType::Hair || Part.Type == EHeadPartType::FacialHair || Part.Type == EHeadPartType::Eyebrows;
		const FString Model = FaceBonesModel(Part.Model);
		if (!Model.IsEmpty() && !Out.Head.Contains(Model))
		{
			Out.Head.Add(Model);
			Out.HeadIsHair.Add(bHair);
			const FFormKey FaceSet = Part.Type == EHeadPartType::Face && SkinOverride ? CEData::ParseLooksForm(SkinOverride->Face[Sex]) : FFormKey();
			FCETextureSwap Swap = TextureSwapOf(Data, FaceSet);
			if (Swap.IsEmpty() && Part.Type == EHeadPartType::Face && !Appearance.FaceTextures.IsNull()) Swap = TextureSwapOf(Data, Appearance.FaceTextures.ToKey());
			if (Swap.IsEmpty()) Swap = TextureSwapOf(Data, Part.TextureSet);
			if (Part.Type == EHeadPartType::Face) FaceIndex = Out.HeadTextures.Num();
			Out.HeadTextures.Add(MoveTemp(Swap));
			Out.HeadMorphFiles.Add(Part.ChargenMorphs.IsEmpty() ? FString() : CEData::MeshDataPath(Part.ChargenMorphs));
			Out.HeadExpressionFiles.Add(Part.ExpressionMorphs.IsEmpty() ? FString() : CEData::MeshDataPath(Part.ExpressionMorphs));
		}
		for (const FFormKey& Extra : Part.ExtraParts) AddPart(Extra, Depth + 1, bHair);
	};
	// Only races with a face take head parts (DATA flag 0x2, "FaceGen head"): some dogs' records list a human mouth,
	// which the game ignores (here it hung in the air above them, with no head bone to follow).
	if (WearerRace.Flags & 0x2)
	{
		for (const FCEFormRef& Part : Appearance.HeadParts) AddPart(Part.ToKey(), 0, false);
	}
	// Face shape: each set preset applies its morph; a slider applies its minus or plus morph by how far it's set.
	for (const FCEMorphValue& M : Appearance.Morphs)
	{
		bool bFound = false;
		for (const FRaceMorphGroup& Group : WearerRace.MorphGroups[Appearance.bFemale ? 1 : 0])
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
		for (const FRaceMorphSlider& Slider : WearerRace.MorphSliders)
		{
			if (Slider.Id != M.Key) continue;
			const FString& Morph = M.Value < 0.f ? Slider.Minus : Slider.Plus;
			if (!Morph.IsEmpty()) Out.FaceMorphs.Emplace(Morph, FMath::Abs(M.Value));
			break;
		}
	}
	// Body sliders: a morph's values under each keyword add up.
	for (const FCEBodyMorph& M : Appearance.BodyMorphs)
	{
		TPair<FString, float>* Sum = Out.BodyMorphs.FindByPredicate([&](const TPair<FString, float>& P) { return P.Key.Equals(M.Name, ESearchCase::IgnoreCase); });
		if (Sum) Sum->Value += M.Value; else Out.BodyMorphs.Emplace(M.Name, M.Value);
	}
	ResolveTints(Data, WearerRace, Appearance, Out);
	// An NPC's baked face (the game draws these rather than its tint layers): the face texture with its tints in it.
	if (!Appearance.FaceGen.IsNull() && Out.HeadTextures.IsValidIndex(FaceIndex))
	{
		const FString Folder = FString::Printf(TEXT("textures/actors/character/facecustomization/%s/%08x"),
			*Appearance.FaceGen.Plugin.ToString().ToLower(), Appearance.FaceGen.LocalId & 0xFFFFFF);
		if (Data.GetVfs().Exists(Folder + TEXT("_d.dds")))
		{
			FCETextureSwap& Face = Out.HeadTextures[FaceIndex];
			Face.Diffuse = Folder + TEXT("_d.dds");
			if (Data.GetVfs().Exists(Folder + TEXT("_s.dds"))) Face.SmoothSpec = Folder + TEXT("_s.dds");
			Out.FaceTint.Reset(); // the skin tone stays, for the rest of the skin
			Out.bFaceBaked = true;
		}
	}
	// Skin overlays the machine has (a mod it lacks: skipped), for the sex.
	// Lowest priority first, so higher ones draw over them; equal ones in the order they were put on.
	TArray<const FCEOverlay*> Worn;
	for (const FCEOverlay& O : Appearance.Overlays) Worn.Add(&O);
	Algo::StableSortBy(Worn, [](const FCEOverlay* O) { return O->Priority; });
	for (const FCEOverlay* Worn1 : Worn)
	{
		const FLooksOverlay* Overlay = Data.FindLooksOverlay(Worn1->Key);
		if (!Overlay || !Overlay->Fits(Appearance.bFemale)) continue;
		for (const FLooksOverlaySlot& Slot : Overlay->Slots)
		{
			FCEOverlayDraw& Draw = Out.Overlays.AddDefaulted_GetRef();
			Draw.Material = Slot.Material;
			Draw.Slot = Slot.Slot;
			Draw.Tint = Worn1->Tint;
			Draw.Offset = Worn1->Offset;
			Draw.Scale = Worn1->Scale;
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

FName CEWorld::MfgMorphName(int32 Id)
{
	// The ids are the expression morphs' names in order (as in Screen Archer Menu's Human Morphs list), but for the
	// upper lip's three before the tongue.
	static const FName Names[NumMfgMorphs] = {
		TEXT("BrowSqueeze"), TEXT("JawFwd"), TEXT("JawOpen"), TEXT("LBrowOutUp"), TEXT("LCheekUp"), TEXT("LFrown"), TEXT("LJaw"),
		TEXT("LLipCornerIn"), TEXT("LLipCornerOut"), TEXT("LLwrLidDn"), TEXT("LLwrLidUp"), TEXT("LLwrLipDn"), TEXT("LLwrLipUp"),
		TEXT("LMidBrowDn"), TEXT("LMidBrowUp"), TEXT("LNoseUp"), TEXT("LOutBrowDn"), TEXT("LSmile"), TEXT("LUprLidDn"), TEXT("LUprLidUp"),
		TEXT("LUprLipDn"), TEXT("LUprLipUp"), TEXT("LwrLipFunnel"), TEXT("LwrLipRollIn"), TEXT("LwrLipRollOut"), TEXT("Pucker"),
		TEXT("RBrowOutUp"), TEXT("RCheekUp"), TEXT("RFrown"), TEXT("RJaw"), TEXT("RLipCornerIn"), TEXT("RLipCornerOut"), TEXT("RLwrLidDn"),
		TEXT("RLwrLidUp"), TEXT("RLwrLipDn"), TEXT("RLwrLipUp"), TEXT("RMidBrowDn"), TEXT("RMidBrowUp"), TEXT("RNoseUp"), TEXT("ROutBrowDn"),
		TEXT("RSmile"), TEXT("RUprLidDn"), TEXT("RUprLidUp"), TEXT("RUprLipDn"), TEXT("RUprLipUp"), TEXT("StickyLips"),
		TEXT("UprLipFunnel"), TEXT("UprLipRollIn"), TEXT("UprLipRollOut"), TEXT("Tounge") };
	return Id >= 0 && Id < NumMfgMorphs ? Names[Id] : NAME_None;
}
