// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "CEData/Conditions.h"
#include "CEData/FaceBoneRegions.h"

struct FRecordData;

/**
 * What an actor is drawn from: its race (skeleton, naked skin), armour and its addons (the meshes each race and sex
 * wears), head parts, and the NPC's own choices. Field layouts follow public community documentation (xEdit's FO4
 * definitions). Model paths are data paths ("meshes/...").
 */

/** A model per sex, in third and first person (ARMA MOD2..MOD5). Empty where the record has none. */
struct CEDATA_API FActorModels
{
	FString Male, Female, MaleFirstPerson, FemaleFirstPerson;
	const FString& For(bool bFemale, bool bFirstPerson = false) const
	{
		const FString& Own = bFemale ? (bFirstPerson ? FemaleFirstPerson : Female) : (bFirstPerson ? MaleFirstPerson : Male);
		const FString& Other = bFemale ? (bFirstPerson ? MaleFirstPerson : Male) : (bFirstPerson ? FemaleFirstPerson : Female);
		return Own.IsEmpty() ? Other : Own;
	}
};

/**
 * One of a race's behaviour subgraphs (RACE Subgraph Data): which behaviour file the root graph swaps in, and where its
 * clips are looked up, when the actor (and its target, e.g. the furniture) has the keywords.
 */
struct CEDATA_API FRaceSubgraph
{
	enum class ERole : uint8 { MT = 0, Weapon = 1, Furniture = 2, Idle = 3, Pipboy = 4 };
	TArray<FFormKey> ActorKeywords;
	TArray<FFormKey> TargetKeywords;
	/** Behaviour file, relative to the actor's folder ("Actors\\Character\\Behaviors\\...hkx" as stored). */
	FString BehaviorGraph;
	/** Animation folders searched for the graph's clips, most specific first (as stored). */
	TArray<FString> AnimationPaths;
	ERole Role = ERole::MT;
	bool bFirstPerson = false;
};

/** How a bone scales with body shape (RACE BSMB/BSMS): its scale at fully thin, muscular and large. */
struct CEDATA_API FRaceBoneScale
{
	FName Bone;
	FVector3f Thin = FVector3f::OneVector;
	FVector3f Muscular = FVector3f::OneVector;
	FVector3f Fat = FVector3f::OneVector;
	/** The scale for a body shape (thin, muscular, large weights, summing to 1). */
	FVector3f For(const FVector3f& Weights) const { return Thin * Weights.X + Muscular * Weights.Y + Fat * Weights.Z; }
};

/** A face preset in a race's morph group (MPPI/MPPN/MPPM/MPPT/MPPF): applies a named morph of the head's .tri. */
struct CEDATA_API FRaceMorphPreset
{
	uint32 Id = 0;
	/** Display name (a string id in a localized plugin; see FRaceMorphGroup). */
	uint32 NameId = 0;
	FString NameText;
	FString Morph;
	FFormKey Texture;
	uint8 Flags = 0;
};

/** A character creation morph group ("Nose", "Eyes"...) for one sex (MPGN + presets). */
struct CEDATA_API FRaceMorphGroup
{
	FString Name;
	TArray<FRaceMorphPreset> Presets;
};

/** How a tint layer goes onto the face (TTEB / template colour blend operation). */
enum class ETintBlend : uint8 { Default = 0, Multiply, Overlay, SoftLight, HardLight };

/** A colour an option can take (TTEC entry): a CLFM, its strength, the index NPC_ TEND refers to, and its blend. */
struct CEDATA_API FRaceTintTemplate
{
	FFormKey Color;
	float Alpha = 1.f;
	uint16 Index = 0;
	ETintBlend Blend = ETintBlend::Default;
};

/**
 * A face tint option (TETI and what follows): a mask or detail texture laid over the face. Slot is the kind (12 skin
 * tone, 13 paint and lip colour, 20 dirt, 21 scars, 22 face details such as freckles and face tattoos, 23 brows...);
 * Index is what NPC_ records and FCEAppearance refer to. Textures are data paths: a grey mask coloured by a template,
 * or a "_d" detail texture with its own colour and alpha (then a "_n" normal and "_s" specular may follow).
 */
struct CEDATA_API FRaceTintOption
{
	uint16 Slot = 0;
	uint16 Index = 0;
	uint32 NameId = 0;
	FString NameText;
	/** TTEF: 0x1 on/off only, 0x2 offered in character creation, 0x4 takes the skin tone. */
	uint16 Flags = 0;
	TArray<FString> Textures;
	ETintBlend Blend = ETintBlend::Default;
	TArray<FRaceTintTemplate> Templates;
	float Default = 0.f;

	bool IsDetail() const { return Textures.Num() && Textures[0].EndsWith(TEXT("_d.dds")); }
	const FRaceTintTemplate* FindTemplate(int32 TemplateIndex) const
	{
		return Templates.FindByPredicate([TemplateIndex](const FRaceTintTemplate& T) { return T.Index == TemplateIndex; });
	}
};

/** A group of tint options in character creation ("Skin Tone", "Dirt", "Face Paint"...). */
struct CEDATA_API FRaceTintGroup
{
	uint32 NameId = 0;
	FString NameText;
	uint32 Category = 0;
	TArray<FRaceTintOption> Options;
};

/** A two-way face slider (MSID/MSM0/MSM1): below zero applies Minus, above zero Plus. */
struct CEDATA_API FRaceMorphSlider
{
	uint32 Id = 0;
	FString Minus, Plus;
};

struct CEDATA_API FRaceInfo
{
	FString EditorId;
	/** Skin armour worn under everything (body, hands). */
	FFormKey Skin;
	/** Skeleton models (ANAM after the male / female markers). */
	FString MaleSkeleton, FemaleSkeleton;
	/** Behaviour projects (the models after the NAM3 marker), as stored ("Actors\\Character\\RaiderProject.hkx"). */
	FString MaleBehaviorGraph, FemaleBehaviorGraph;
	/** Race whose subgraphs this race uses (SRAC); and (SADD, on a mod's additive race such as
	 *  HumanRaceSubgraphDataAdditiveAKM) the race this one's subgraphs are added to (HumanRaceSubGraphData). */
	FFormKey SubgraphTemplateRace, SubgraphAdditiveRace;
	TArray<FRaceSubgraph> Subgraphs;
	/** DATA flags: 0x1 playable (offered in character creation), 0x2 has a face (takes head parts). */
	uint32 Flags = 0;
	bool IsPlayable() const { return (Flags & 0x1) != 0; }
	/** Has a flying movement type (FLMV): the game holds it up off the ground (bloatflies, stingwings). */
	bool bFlies = false;
	/** Character creation, by sex (0 male, 1 female): preset faces (RPRM/RPRF, NPC_s) and hair colours (AHCM/AHCF, CLFM). */
	TArray<FFormKey> Presets[2];
	TArray<FFormKey> HairColors[2];
	/** Face presets by sex, and the sliders (both sexes). NPC_ MSDK keys are preset or slider ids. */
	TArray<FRaceMorphGroup> MorphGroups[2];
	/** The plugin the record came from (whose string tables hold localized preset names). */
	FName SourcePlugin;
	TArray<FRaceMorphSlider> MorphSliders;
	/** Face tint groups by sex (TTGP ... TTGE in the head data). */
	TArray<FRaceTintGroup> TintGroups[2];
	/** A tint option by its index (null if the race has none for that sex). */
	const FRaceTintOption* FindTint(bool bFemale, uint16 Index) const
	{
		for (const FRaceTintGroup& G : TintGroups[bFemale ? 1 : 0])
			for (const FRaceTintOption& O : G.Options)
				if (O.Index == Index) return &O;
		return nullptr;
	}
	/** Body shape's bone scales by sex (BSMP sets; the BMMP range sets are for face sculpting, not read). */
	TArray<FRaceBoneScale> BoneScales[2];
	/** Default body shape by sex (thin, muscular, fat). */
	FVector3f DefaultWeights[2] = { FVector3f(1.f / 3.f), FVector3f(1.f / 3.f) };
};

/** A colour form (CLFM): a colour, or for hair a position in the hair colour lookup (Remapping). */
struct CEDATA_API FColorInfo
{
	FString EditorId;
	FColor Color = FColor::White;
	float RemapIndex = 0.f;
	/** FNAM: 0x1 playable, 0x2 remapping index (RemapIndex is meaningful, not Color), 0x4 extended lookup. */
	uint32 Flags = 0;
	bool IsRemap() const { return (Flags & 0x2) != 0; }
};

struct CEDATA_API FArmorInfo
{
	FString EditorId;
	/** Biped slots covered (bit n = slot 30 + n). */
	uint32 Slots = 0;
	/** Addons (ARMA), in the order the record lists them. */
	TArray<FFormKey> Addons;
	/** Each addon's index (INDX): the variants of one piece (light, mid, heavy) share a slot; an instance wears one index. */
	TArray<uint16> AddonIndices;

	/** The addons an instance with this addon index wears (the lowest index there is, if none has it). */
	TArray<FFormKey> AddonsFor(uint16 Index = 0) const
	{
		TArray<FFormKey> Out;
		if (AddonIndices.Num() != Addons.Num()) return Addons;
		uint16 Use = MAX_uint16;
		for (const uint16 I : AddonIndices) if (I == Index) { Use = Index; break; }
		if (Use == MAX_uint16) for (const uint16 I : AddonIndices) Use = FMath::Min(Use, I);
		for (int32 i = 0; i < Addons.Num(); ++i) if (AddonIndices[i] == Use) Out.Add(Addons[i]);
		return Out;
	}
};

struct CEDATA_API FArmorAddonInfo
{
	FString EditorId;
	uint32 Slots = 0;
	FFormKey Race;
	/** Further races this addon fits. */
	TArray<FFormKey> AdditionalRaces;
	FActorModels Models;
	/** Skin texture sets (TXST: NAM0 male, NAM1 female): on the models' skin, in place of their own textures. */
	FFormKey SkinTexture[2];
	/** ONAM: an art object (ARTO) shown on the wearer while it's worn (Mr. Handy's thruster flame). */
	FFormKey ArtObject;
	bool FitsRace(const FFormKey& R) const { return Race == R || AdditionalRaces.Contains(R); }
};

/**
 * A texture set (TXST): textures to use in place of a model's own. TX00 diffuse, TX01 normal, TX02 glow or skin
 * detail, TX03 height, TX04 environment, TX05 environment mask, TX06 wrinkles, TX07 smoothness/specular; data paths,
 * empty where it doesn't set one. Or a material file (MNAM) instead.
 */
struct CEDATA_API FTextureSetInfo
{
	FString EditorId;
	FString Textures[8];
	FString Material;
	bool IsEmpty() const { for (const FString& T : Textures) if (!T.IsEmpty()) return false; return Material.IsEmpty(); }
};

/** Head part kinds (HDPT PNAM). */
enum class EHeadPartType : uint8 { Misc = 0, Face = 1, Eyes = 2, Hair = 3, FacialHair = 4, Scar = 5, Eyebrows = 6, Meatcaps = 7, Teeth = 8, HeadRear = 9 };

struct CEDATA_API FHeadPartInfo
{
	FString EditorId;
	FString Model;
	EHeadPartType Type = EHeadPartType::Misc;
	/** DATA: 0x1 playable, 0x2 male, 0x4 female, 0x8 is an extra part, 0x10 solid tint, 0x20 uses body texture. */
	uint8 Flags = 0;
	/** Parts that come along with this one (HNAM): a hair's hairline, eyes' lashes. */
	TArray<FFormKey> ExtraParts;
	/** The races it's for (RNAM: a form list of RACE). */
	FFormKey ValidRaces;
	/** Its character creation morphs (the .tri after NAM0 = 2), as stored ("Actors\...\BaseMaleHeadCharGen.tri"). */
	FString ChargenMorphs;
	/** Its expression morphs (the .tri after NAM0 = 1: "JawOpen", "LSmile"... that faces move by), as stored. */
	FString ExpressionMorphs;
	/** TNAM: its texture set (TXST), in place of the model's own textures. */
	FFormKey TextureSet;
	bool IsPlayable() const { return (Flags & 0x1) != 0; }
	bool IsExtraPart() const { return (Flags & 0x8) != 0; }
	bool ForSex(bool bFemale) const { return (Flags & (bFemale ? 0x4 : 0x2)) != 0; }
};

struct CEDATA_API FNpcInfo
{
	FString EditorId;
	FFormKey Race;
	bool bFemale = false;
	/** Own skin armour (WNAM), overriding the race's; null for none. */
	FFormKey Skin;
	TArray<FFormKey> HeadParts;
	FFormKey DefaultOutfit;
	/** Body shape (MWGT): thin, muscular, fat (they add up to 1). */
	FVector3f Weights = FVector3f(1.f / 3.f, 1.f / 3.f, 1.f / 3.f);
	/** Keywords (KWDA): animation archetypes and the like. */
	TArray<FFormKey> Keywords;
	/** Hair colour (HCLF, a CLFM). */
	FFormKey HairColor;
	/** The face's own textures (FTST, a TXST): named characters' painted faces in place of the race's. */
	FFormKey FaceTextureSet;
	/** Face morphs: race preset / slider ids (MSDK) and their values (MSDV), and the overall intensity (FMIN). */
	TArray<TPair<uint32, float>> Morphs;
	float MorphIntensity = 1.f;
	/** Face sculpt: region settings (FMRI + FMRS). */
	TArray<FFaceRegionValue> FaceRegions;
	/** Face tint layers (TETI + TEND): the race's option index, strength (0-1), colour and template colour index (-1 none). */
	struct FTint
	{
		uint16 Index = 0;
		float Value = 0.f;
		FColor Color = FColor::White;
		int16 Template = -1;
	};
	TArray<FTint> Tints;
	/**
	 * Templates: which parts come from a template (ACBS flags: 0x1 traits (race, sex, face, body), 0x40 model/animation,
	 * 0x1000 keywords...), the default template (TPLT, an NPC_ or LVLN) and per-part ones (TPTA, indexed by flag bit).
	 */
	uint16 TemplateFlags = 0;
	FFormKey DefaultTemplate;
	/** Its object template's default mods (OBTE/OBTS): a robot's parts (torso, legs, eyes, arms, armour). */
	TArray<FFormKey> TemplateMods;
	TArray<FFormKey> TemplateActors;

	/** AI packages (PKID), in priority order: the first whose schedule and conditions hold runs. */
	TArray<FFormKey> Packages;
	/** DPLT: a form list of packages to fall back on when none of Packages applies. */
	FFormKey DefaultPackageList;

	enum : uint16 { UseTraits = 0x1, UseAIPackages = 0x20, UseModelAnimation = 0x40, UseBaseData = 0x80, UseInventory = 0x100, UseDefaultPackageList = 0x400, UseKeywords = 0x1000 };
	/** The template for a part (one of the Use flags): its own entry in TPTA, else the default template; null if not templated. */
	FFormKey TemplateFor(uint16 Flag) const
	{
		if (!(TemplateFlags & Flag)) return FFormKey();
		const int32 Bit = FMath::CountTrailingZeros(uint32(Flag));
		return TemplateActors.IsValidIndex(Bit) && !TemplateActors[Bit].IsNull() ? TemplateActors[Bit] : DefaultTemplate;
	}
};

/** An idle marker (IDLM): a spot where actors play idles (leaning, smoking, looking at a map...). */
struct CEDATA_API FIdleMarkerInfo
{
	FString EditorId;
	/** IDLF: 0x1 run in sequence, 0x4 do once, 0x10 ignored by sandbox. */
	uint8 Flags = 0;
	/** IDLT: seconds to stay (0: the idles' own length). */
	float Timer = 0.f;
	/** IDLA: the idles (IDLE) it plays. */
	TArray<FFormKey> Idles;
	TArray<FFormKey> Keywords;
	bool IsIgnoredBySandbox() const { return (Flags & 0x10) != 0; }
};

/** A leveled list (LVLN, LVLI): its entries' forms with their levels, in order. */
struct CEDATA_API FLeveledList
{
	struct FEntry
	{
		uint16 Level = 1;
		FFormKey Form;
		uint16 Count = 1;
		/** Percent chance the entry gives nothing (LVLO's own). */
		uint8 ChanceNone = 0;
	};
	TArray<FEntry> Entries;
	/** LVLF: 0x1 all levels, 0x2 each, 0x4 use all. */
	uint8 Flags = 0;
	/** LVLD: percent chance the list gives nothing at all. */
	uint8 ChanceNone = 0;

	/**
	 * The entries a pick at Level chooses among, as the game picks: those at or below it, only the highest such level
	 * unless the list calculates from all levels (0x1). None below it: an actor list (bLowestIfNone) still gives its
	 * lowest entries (something has to stand there), an item list gives nothing.
	 */
	TArray<const FEntry*> Eligible(int32 Level, bool bLowestIfNone) const
	{
		TArray<const FEntry*> Out;
		int32 Lowest = MAX_int32, Highest = -1;
		for (const FEntry& E : Entries)
		{
			Lowest = FMath::Min<int32>(Lowest, E.Level);
			if (E.Level <= Level) Highest = FMath::Max<int32>(Highest, E.Level);
		}
		if (Highest < 0)
		{
			if (!bLowestIfNone) return Out;
			Highest = Lowest;
			Level = Lowest;
		}
		for (const FEntry& E : Entries)
		{
			if (E.Level <= Level && ((Flags & 0x1) || E.Level == Highest)) Out.Add(&E);
		}
		return Out;
	}
};

/** An encounter zone (ECZN): the level range of what's leveled in the cells and references that name it. */
struct FEncounterZoneInfo
{
	FFormKey Owner;
	FFormKey Location;
	int32 MinLevel = 0;
	/** 0: no maximum. */
	int32 MaxLevel = 0;
	/** 0x1 never resets, 0x2 match the player below the minimum, 0x4 no combat boundary, 0x8 workshop. */
	uint8 Flags = 0;
	bool NeverResets() const { return (Flags & 0x1) != 0; }
	bool MatchesPlayerBelowMin() const { return (Flags & 0x2) != 0; }
};

/**
 * An idle (IDLE): what an actor's behaviour graph is told to do (Event), and for dynamic idles the animation file the
 * graph's dynamic-animation clips play. Idles form a tree (Parent, PreviousSibling) whose conditions pick one; packages,
 * furniture and scripts (PlayIdle) name them, and animation frameworks' plugins add their scenes as idles.
 */
struct CEDATA_API FIdleInfo
{
	FString EditorId;
	/** The behaviour file it's for (DNAM), as written ("Actors\Character\Behaviors\RaiderRootBehavior.hkx"). */
	FString BehaviorGraph;
	/** Event sent to the graph (ENAM), e.g. "dyn_Activation", "dyn_ActivationLoop", "IdleChairSitting". */
	FString Event;
	/** Animation played by dynamic animation generators (GNAM), a data path ("meshes/actors/..."); empty if none. */
	FString AnimationFile;
	FFormKey Parent;
	FFormKey PreviousSibling;
	/** DATA: looping min / max, flags (0x1 parent, 0x2 sequence, 0x4 no attacking, 0x8 blocking), replay delay. */
	uint8 LoopMin = 0, LoopMax = 0, Flags = 0;
	uint16 ReplayDelay = 0;
	int32 NumConditions = 0;
	/** When this idle (or, for a parent, its subtree) may be picked. */
	TArray<FCondition> Conditions;

	bool IsParent() const { return (Flags & 0x1) != 0; }
};

/** Where an actor sits, lies or leans on a piece of furniture (FURN SNAM, with FNPR's type), in the object's space. */
struct CEDATA_API FFurnitureMarker
{
	/** The actor's root (feet) there, game units, and the way it faces (radians about Z; 0 faces +Y). */
	FVector3f Offset = FVector3f::ZeroVector;
	float Heading = 0.f;
	/** Marker keyword (picks animations, e.g. a chair side), null if none. */
	FFormKey Keyword;
	/** Entry directions: 0x1 front, 0x2 rear, 0x4 right, 0x8 left, 0x10 other. */
	uint8 EntryTypes = 0;
	/** FNPR: 1 sit, 2 lay, 4 lean; 0 if unknown. */
	uint16 Type = 0;
};

/** A furniture base object (FURN): chair, bed, workbench, terminal... */
struct CEDATA_API FFurnitureInfo
{
	FString EditorId;
	FString Model;
	/** KWDA: pick the race's furniture subgraph (as target keywords) and say what the furniture allows. */
	TArray<FFormKey> Keywords;
	/** MNAM: bit i, marker i is in use; high bits are flags. */
	uint32 ActiveMarkers = 0;
	TArray<FFurnitureMarker> Markers;
	/** WBDT bench type: 0 none, 2 weapons, 5 chemistry/cooking, 7 armour, 8 power armour, 9 robot. */
	uint8 BenchType = 0;

	/** Markers in use (MNAM's bits; all if it names none). */
	bool IsMarkerActive(int32 Index) const { return (ActiveMarkers & 0xFFFFFF) == 0 || (Index < 24 && (ActiveMarkers & (1u << Index)) != 0); }
};

namespace CEData
{
	CEDATA_API bool DecodeFurniture(const FRecordData& Record, FFurnitureInfo& Out);
	CEDATA_API bool DecodeIdle(const FRecordData& Record, FIdleInfo& Out);
	CEDATA_API bool DecodeRace(const FRecordData& Record, FRaceInfo& Out);
	CEDATA_API bool DecodeArmor(const FRecordData& Record, FArmorInfo& Out);
	CEDATA_API bool DecodeArmorAddon(const FRecordData& Record, FArmorAddonInfo& Out);
	CEDATA_API bool DecodeHeadPart(const FRecordData& Record, FHeadPartInfo& Out);
	CEDATA_API bool DecodeTextureSet(const FRecordData& Record, FTextureSetInfo& Out);
	CEDATA_API bool DecodeColor(const FRecordData& Record, FColorInfo& Out);
	/** A form list (FLST): its entries (LNAM) in order. */
	CEDATA_API bool DecodeFormList(const FRecordData& Record, TArray<FFormKey>& Out);
	CEDATA_API bool DecodeNpc(const FRecordData& Record, FNpcInfo& Out);
	CEDATA_API bool DecodeLeveledList(const FRecordData& Record, FLeveledList& Out);
	CEDATA_API bool DecodeEncounterZone(const FRecordData& Record, FEncounterZoneInfo& Out);
	CEDATA_API bool DecodeIdleMarker(const FRecordData& Record, FIdleMarkerInfo& Out);
	/** An outfit (OTFT): its items (INAM: armour or leveled item lists). */
	CEDATA_API bool DecodeOutfit(const FRecordData& Record, TArray<FFormKey>& OutItems);
}
