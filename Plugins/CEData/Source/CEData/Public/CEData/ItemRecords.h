// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"

struct FRecordData;

/** What kind of thing an item is (its record type, and for MISC whether it breaks down into components). */
enum class EItemKind : uint8 { None, Weapon, Apparel, Aid, Ammo, Misc, Junk, Note, Key, Book };

/** Weapon animation types (WEAP DNAM). */
enum class EWeaponAnimation : uint8 { HandToHand = 0, OneHandSword, OneHandDagger, OneHandAxe, OneHandMace, TwoHandSword, TwoHandAxe, Bow, Staff, Gun, Grenade, Mine };

/**
 * How a gun's view zooms when aimed (a ZOOM record, then its object mods' zoom properties): the magnification, the
 * game's 2D scope overlay (scopes that have one), the screen effect, and where the eye sits relative to the sighted
 * first-person rig (game units: x right, y forward, z up).
 */
struct CEDATA_API FWeaponZoom
{
	/** Magnification of the world view (4 = 4x); 0 or 1 = the plain sights' own. */
	float FovMult = 0.f;
	/** The scope overlay drawn instead of the gun (ZOOM Overlay; weapons with "Has Scope"). */
	uint32 Overlay = 0;
	FFormKey ImageSpaceModifier;
	FVector3f CameraOffset = FVector3f::ZeroVector;
	/** Has Scope (DNAM flag 0x200000, or the HasScope property): the game shows its scope screen when sighted. */
	bool bHasScope = false;
};

/**
 * An item that can be carried (WEAP, ARMO, ALCH, AMMO, MISC, NOTE, KEYM, BOOK): what an inventory shows and what
 * equipping it needs. The name is the record's FULL, which may be a localized string id (FCEGameData resolves names).
 */
struct CEDATA_API FItemRecordInfo
{
	EItemKind Kind = EItemKind::None;
	FString EditorId;
	/** The model it has in the world (dropped, on a shelf); for apparel the male world model. Mesh data path. */
	FString Model;
	float Weight = 0.f;
	int32 Value = 0;
	/** Not shown or usable by players (record flag 0x4 on WEAP/ARMO/AMMO, or the weapon's "not playable" flag). */
	bool bNonPlayable = false;
	TArray<FFormKey> Keywords;
	/** Equip slot type (ETYP: either hand, both hands, grenade slot...), null if none. */
	FFormKey EquipType;
	/** INRD: the instance naming rules its name is built by with its mods on (weapons, apparel); null if none. */
	FFormKey NamingRules;

	// Weapons.
	FFormKey Ammo;
	int32 Damage = 0;
	EWeaponAnimation Animation = EWeaponAnimation::HandToHand;
	float Speed = 1.f;
	float Reach = 1.f;
	int32 Capacity = 0;
	/** DNAM: the range AI uses it at (game units; the flamer's 100..500) and the pause before a shot. */
	float MinRange = 0.f, MaxRange = 0.f, AttackDelay = 0.f;
	/** Ammo: the projectile it fires (DNAM). Weapons: the projectile they fire instead of their ammo's (FNAM; a
	 *  grenade's, which has no ammo). */
	FFormKey Projectile;
	/** Damage of other types (DAMA: energy, fire...; a laser's is all there), on top of Damage: their sum. */
	int32 TypedDamage = 0;
	/** DAMA by type (DMGT, amount): a weapon's damage of each type (on top of Damage, which is physical); apparel's
	 *  resistance to each (on top of ArmorRating, which is against physical). Mods change them (ApplyWeaponMods, ApplyArmorMods). */
	TArray<TPair<FFormKey, int32>> DamageTypes;
	/** Enchantments it carries (EITM, and those its mods add: a legendary's): effects on whoever it strikes, or (an
	 *  effect giving a perk) on whoever wields or wears it. */
	TArray<FFormKey> Enchantments;
	/** Actor values its mods give its wielder or wearer (OMOD ActorValues: armour piercing's ArmorPenetration, a
	 *  legendary's own value). */
	TArray<TPair<FFormKey, float>> ActorValues;
	/** Weapons (CRDT, mods' CriticalDamageMult and CritEffect): a critical hit's damage multiplier and its spell. */
	float CritDamageMult = 2.f;
	FFormKey CritEffect;
	int32 TotalDamage() const { return Damage + TypedDamage; }
	/** DNAM flags (0x8000 automatic, 0x20000 can't drop, 0x80000 embedded...). */
	uint32 WeaponFlags = 0;
	/** DNAM On Hit: 0 the normal dismember / explode rules, 1 dismember only, 2 explode only, 3 neither. */
	uint8 OnHit = 0;
	/** Sounds (SNDR): picking it up and putting it down (YNAM/ZNAM, any item); a weapon's attack (positional, and the
	 *  2D one its wielder hears), attack loop (automatic), dry fire, equip and unequip (DNAM). */
	FFormKey PickUpSound;
	FFormKey PutDownSound;
	FFormKey AttackSound;
	FFormKey Attack2DSound;
	FFormKey AttackLoopSound;
	FFormKey AttackFailSound;
	FFormKey EquipSound;
	FFormKey UnequipSound;
	/** The first-person model (MOD4), if it has one of its own. */
	FString FirstPersonModel;
	/** Mods it comes with by default (its object template's default combination: OMOD forms). */
	TArray<FFormKey> DefaultMods;
	/** Its zoom record (WZMD) and how aiming down its sights looks (see FWeaponZoom; ApplyWeaponMods fills it). */
	FFormKey ZoomData;
	FWeaponZoom Zoom;
	/** Seconds the view takes to go onto the sights (FNAM). */
	float SightedTransitionSeconds = 0.25f;

	// Apparel.
	/** Biped slots it covers (bit n = slot 30 + n). */
	uint32 Slots = 0;
	int32 ArmorRating = 0;

	bool IsEquippable() const { return Kind == EItemKind::Weapon || Kind == EItemKind::Apparel; }
	bool IsAutomatic() const { return (WeaponFlags & 0x8000) != 0; }
	bool IsBoltAction() const { return (WeaponFlags & 0x400000) != 0; }
};

/** A projectile (PROJ DNAM): how it flies. Bullets are beams (hitscan), a flamer's stream a flame. */
struct CEDATA_API FProjectileInfo
{
	enum : uint16 { Missile = 0x1, Lobber = 0x2, Beam = 0x4, Flame = 0x8, Cone = 0x10, Barrier = 0x20, Arrow = 0x40 };
	FString EditorId;
	uint16 Flags = 0;
	uint16 Type = 0;
	float Gravity = 0.f;
	/** Game units a second, and how far it goes (a 10mm round 10000, a flamer's stream 512). */
	float Speed = 0.f;
	float Range = 0.f;
	/** What flies (a bloatfly's maggot, a missile), mesh data path; empty for beams. */
	FString Model;
	/** Flags: it explodes (Explosion), and on its timer rather than on impact (a frag grenade; a molotov breaks). */
	enum : uint16 { Explodes = 0x2, AltTrigger = 0x4 };
	/** What it does where it lands (EXPL: a grenade's blast, a molotov's fire), and its timer (seconds). */
	FFormKey Explosion;
	float ExplosionTimer = 0.f;
	/** Seconds after it's fired that it goes off (0: when it hits something). */
	float Fuse() const { return (Flags & AltTrigger) ? ExplosionTimer : 0.f; }
	/** Its glow in flight (LIGH). */
	FFormKey Light;
};

/** An explosion (EXPL DATA): its blast, and what it leaves behind (a molotov's fire hazard). Distances in game units. */
struct CEDATA_API FExplosionInfo
{
	FString EditorId;
	FString Model;
	FFormKey Light, Sound, Sound2, ImpactData;
	/** Placed where it went off: a hazard (HAZD, fire), an object. */
	FFormKey PlacedObject;
	FFormKey SpawnProjectile;
	/** What it does to those it hits (EITM: an enchantment). */
	FFormKey Enchantment;
	float Force = 0.f, Damage = 0.f;
	/** Full damage within the inner radius, falling to none at the outer. */
	float InnerRadius = 0.f, OuterRadius = 0.f;
	uint32 Flags = 0;
};

/**
 * How a placed object breaks (DEST on statics, movable statics, activators, misc items...): its health, and stages it
 * passes through as that falls (a car: smoking, burning, exploding into a hulk).
 */
struct CEDATA_API FDestructionStage
{
	enum : uint8 { CapDamage = 0x1, Disable = 0x2, Destroy = 0x4, IgnoreExternalDamage = 0x8, BecomesDynamic = 0x10 };
	/** Entered when health falls to this share (percent) of the whole. */
	uint8 HealthPercent = 0;
	uint8 Index = 0, ModelStage = 0, Flags = 0;
	/** Health it then loses a second by itself (a fire taking hold), in health points. */
	int32 SelfDamagePerSecond = 0;
	FFormKey Explosion, Debris;
	int32 DebrisCount = 0;
	/** The model it becomes (DMDL; empty: it keeps its look), and its animation sequence (DSTA). */
	FString Model;
	FString Sequence;
};
struct CEDATA_API FDestructionInfo
{
	int32 Health = 0;
	uint8 Flags = 0;
	/** In order (highest health first). */
	TArray<FDestructionStage> Stages;
	bool IsValid() const { return Health > 0 && Stages.Num() > 0; }
};

/** A magic effect (MGEF DATA): what it does (its archetype, on which actor value) and how it looks. */
struct CEDATA_API FMagicEffectInfo
{
	enum : uint32 { Hostile = 0x1, Recover = 0x2, Detrimental = 0x4, NoHitEvent = 0x10, NoDuration = 0x200, NoMagnitude = 0x400, HideInUI = 0x8000, Painless = 0x4000000 };
	/** Archetypes (as the game numbers them). */
	enum EArchetype : uint32 { ValueModifier = 0, Script = 1, Dispel = 2, Absorb = 4, DualValueModifier = 5, Calm = 6, Demoralize = 7, Frenzy = 8,
		Invisibility = 11, Light = 12, Paralysis = 21, ValueAndParts = 31, AccumulateMagnitude = 32, Stagger = 33, PeakValueModifier = 34,
		Cloak = 35, SpawnHazard = 40 };
	FString EditorId;
	uint32 Flags = 0;
	uint32 Archetype = 0;
	FFormKey ResistValue, ActorValue, SecondActorValue, HitShader, Projectile, Explosion, AssociatedItem;
	/** Hit effect art (ARTO): shown on whoever it's on while it lasts (a Stealth Boy's, a chem's). */
	FFormKey HitArt;
	/** What it does to the view of the one it's on (DATA's image space modifier: a chem's haze, night vision). */
	FFormKey ImageSpaceModifier;
	/** The perk it gives whoever has it (DATA: equipped legendaries' and armour piercing's effects). */
	FFormKey Perk;
	float SecondValueWeight = 0.f;
	uint32 CastingType = 0, Delivery = 0;
	TArray<FFormKey> Keywords;
	bool IsDetrimental() const { return (Flags & Detrimental) != 0; }
};

/** One effect of a spell, enchantment, potion or ingredient (EFID + EFIT): magnitude, area, seconds. */
struct CEDATA_API FEffectItem
{
	FFormKey Effect;
	float Magnitude = 0.f;
	int32 Area = 0, Duration = 0;
	/** It has conditions (CTDA) deciding when it applies: the record's fields [FirstField, EndField) (DecodeConditions). */
	bool bConditional = false;
	int32 FirstField = 0, EndField = 0;
};
/** SPEL / ENCH / ALCH / INGR effects, and (SPEL SPIT) the spell's type: 4 an ability (constant, while it's had). */
struct CEDATA_API FSpellInfo
{
	enum : uint32 { TypeSpell = 0, TypeDisease = 1, TypePower = 2, TypeLesserPower = 3, TypeAbility = 4, TypePoison = 5, TypeAddiction = 10 };
	FString EditorId;
	uint32 Type = 0, CastingType = 0, Delivery = 0;
	TArray<FEffectItem> Effects;
};

/**
 * A hazard (HAZD DNAM): an area that hurts (radiation round a glowing barrel, fire left by a molotov, gas). Radii are in
 * feet, not game units: RadiationHazardStrong256 says 12 (12 ft = 256 units), RadiationHazardNukaRepeater 24.
 */
struct CEDATA_API FHazardInfo
{
	/** Flags: only the player is touched; the effect thins out away from the middle (Taper*). */
	static constexpr uint32 PlayerOnly = 0x01;
	static constexpr uint32 Tapers = 0x20;
	FString EditorId;
	FString Model;
	uint32 Limit = 0;
	float Radius = 0.f, Lifetime = 0.f, TargetInterval = 0.f;
	uint32 Flags = 0;
	/** Tapering (DNAM 40..48): full strength within TaperFullRadius (feet), then falling off with weight and curve. */
	float TaperFullRadius = 0.f, TaperWeight = 1.f, TaperCurve = 1.f;
	/** A radius in cm (from feet). */
	static float FeetToCm(float Feet) { return Feet * 30.48f; }
	/** What it does to those in it (SPEL / ENCH), its light and sound. */
	FFormKey Spell, Light, Sound;
};

/** One entry of an inventory list (CNTO): an item, or a leveled list to pick from, and how many. */
/** An object mod (OMOD): a weapon or armour part, or a collection to pick one mod from. */
struct CEDATA_API FObjectModInfo
{
	struct FInclude { FFormKey Mod; bool bOptional = false; };
	FString EditorId;
	/** Its part's model (meshes/...), if it adds one. */
	FString Model;
	/** A mod collection: Includes are alternatives (one of them applies), not additions. */
	bool bCollection = false;
	FFormKey AttachPoint;
	/** The slots it opens for further mods (attach parent slot keywords, as an item's APPR). */
	TArray<FFormKey> AttachParentSlots;
	/** What it's for (DATA form type: WEAP, ARMO, NPC_; 0 none). */
	uint32 FormType = 0;
	/** The items it fits: any having one of these keywords (MNAM). */
	TArray<FFormKey> TargetKeywords;
	/** Its loose mod: the item taking it off gives back and fitting it uses up (LNAM). */
	FFormKey LooseMod;
	TArray<FInclude> Includes;
	/** What it changes on the item (DATA properties): a property id (weapons: 52 AttackSound, 53 AttackSound2D, 54
	 *  AttackLoop, 55 AttackFailSound, 57 EquipSound, 58 UnEquipSound, 61 Ammo...), how, and the value. Form values are
	 *  resolved into Form. */
	struct FProperty
	{
		uint16 Property = 0;
		/** 0 int, 1 float, 2 bool, 3 string, 4 form+int, 5 enum, 6 form+float. */
		uint8 ValueType = 0;
		/** Float: 0 set, 1 mul+add, 2 add; bool: set/and/or; form: 0 set, 1 remove, 2 add. */
		uint8 Function = 0;
		uint32 Value1 = 0;
		uint32 Value2 = 0;
		FFormKey Form;
	};
	TArray<FProperty> Properties;
};

struct CEDATA_API FInventoryEntry
{
	FFormKey Item;
	int32 Count = 1;
};

namespace CEData
{
	/** Whether a record type is an item DecodeItem reads. */
	CEDATA_API bool IsItemType(uint32 Type);
	/** Reads an item record of any of the carried types; false if it isn't one. */
	CEDATA_API bool DecodeItem(const FRecordData& Record, FItemRecordInfo& Out);
	/** A record's inventory list (CNTO entries: NPC_, CONT). */
	CEDATA_API bool DecodeObjectMod(const FRecordData& Record, FObjectModInfo& Out);
	/** A mod's change to a (damage type, amount) list (OMOD form+int functions: 0 set, 1 remove, 2 add). */
	CEDATA_API void ChangeDamageType(TArray<TPair<FFormKey, int32>>& Types, const FFormKey& Type, int32 Amount, uint8 Function);
	CEDATA_API bool DecodeProjectile(const FRecordData& Record, FProjectileInfo& Out);
	CEDATA_API bool DecodeExplosion(const FRecordData& Record, FExplosionInfo& Out);
	CEDATA_API bool DecodeHazard(const FRecordData& Record, FHazardInfo& Out);
	CEDATA_API bool DecodeMagicEffect(const FRecordData& Record, FMagicEffectInfo& Out);
	/** A spell's, enchantment's, potion's or ingredient's effects. */
	CEDATA_API bool DecodeSpell(const FRecordData& Record, FSpellInfo& Out);
	/** A zoom record (ZOOM GNAM): magnification, overlay, image space modifier, camera offset. */
	CEDATA_API bool DecodeZoom(const FRecordData& Record, FWeaponZoom& Out);
	/** Any record's destruction data (DEST ... DSTF); false if it has none. */
	CEDATA_API bool DecodeDestruction(const FRecordData& Record, FDestructionInfo& Out);
	/** A weapon's or NPC's object template (OBTE/OBTS): the mods its default combination includes. */
	CEDATA_API void DecodeDefaultTemplateMods(const FRecordData& Record, TArray<FFormKey>& Out);
	CEDATA_API void DecodeInventory(const FRecordData& Record, TArray<FInventoryEntry>& Out);
}
