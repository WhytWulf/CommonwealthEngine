// SPDX-License-Identifier: MIT
// Garden of Eden Papyrus Script Extender's record field getters and setters (GardenOfEden, GardenOfEden2,
// GardenOfEden3: GetExplosionDamage / SetExplosionDamage, IsHostileEffect, GetLightRadius...), from its published
// declarations; its DLL is never used. Each is one field of the form's record (the game's record layouts, below).
// - A number or flag set is laid over the record as it is read (FCEFieldEdits), so the engine's own reads see it too
//   (an explosion's damage, a light's radius when it next loads); a form or text set is kept and given back by the
//   getter. Both last for the session, as the game's form changes do.
// - A field the record doesn't have reads as 0 / None / ""; setting a number in it does nothing (nothing to lay over).
// - Colours are 0xRRGGBB.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	/**
	 * Kinds: 'f' float, 'i' int32, 'h' uint16, 's' int16, 'b' uint8, 'c' int8, 'o' a form id, 'x' / 'w' / 'y' a flag
	 * (Value's bits) in a uint32 / uint16 / uint8, 'a' the uint32 equals Value (read only), 'C' a colour (RGBA bytes),
	 * 'z' the field's text, 't' its (localized) text, 'P' the field is there (read only).
	 * Script: the GoE script declaring it (1 GardenOfEden, 2 GardenOfEden2, 3 GardenOfEden3), for reference; each is
	 * registered under all three.
	 */
	struct FGoeField { char Script; const TCHAR* Get; const TCHAR* Set; const char* Record; const char* Sub; int32 Offset; char Kind; uint32 Value; };

	const FGoeField GoeFields[] = {
		// ---------------------------------------------------------------- Magic effects (MGEF DATA)
		{ '1', TEXT("GetAssociatedItem"), TEXT("SetAssociatedItem"), "MGEF", "DATA", 8, 'o', 0 },
		{ '1', TEXT("GetEffectVisualsEffectShader"), TEXT("SetEffectVisualsEffectShader"), "MGEF", "DATA", 32, 'o', 0 },
		{ '1', TEXT("GetEffectVisualsExplosion"), TEXT("SetEffectVisualsExplosion"), "MGEF", "DATA", 76, 'o', 0 },
		{ '1', TEXT("GetEffectVisualsProjectile"), TEXT("SetEffectVisualsProjectile"), "MGEF", "DATA", 72, 'o', 0 },
		{ '1', TEXT("GetEquipAbility"), TEXT("SetEquipAbility"), "MGEF", "DATA", 128, 'o', 0 },
		{ '1', TEXT("GetNumCounterEffects"), nullptr, "MGEF", "DATA", 20, 'h', 0 },
		{ '1', TEXT("GetPerkToApply"), TEXT("SetPerkToApply"), "MGEF", "DATA", 136, 'o', 0 },
		{ '1', TEXT("GetResistValue"), TEXT("SetResistValue"), "MGEF", "DATA", 16, 'o', 0 },
		{ '1', TEXT("GetScriptEffectAIDataScore"), TEXT("SetScriptEffectAIDataScore"), "MGEF", "DATA", 144, 'f', 0 },
		{ '1', TEXT("GetScriptEffectAIDataDelayTime"), TEXT("SetScriptEffectAIDataDelayTime"), "MGEF", "DATA", 148, 'f', 0 },
		{ '1', TEXT("GetSpellMakingArea"), TEXT("SetSpellMakingArea"), "MGEF", "DATA", 44, 'i', 0 },
		{ '1', TEXT("GetSpellMakingChargeTime"), TEXT("SetSpellMakingChargeTime"), "MGEF", "DATA", 48, 'f', 0 },
		{ '1', TEXT("IsHostileEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x1 },
		{ '1', TEXT("IsRecoverEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x2 },
		{ '1', TEXT("IsDetrimentalEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x4 },
		{ '1', TEXT("IsNoHitEventEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x10 },
		{ '1', TEXT("IsNoDurationEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x200 },
		{ '1', TEXT("IsNoMagnitudeEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x400 },
		{ '1', TEXT("IsNoAreaEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x800 },
		{ '1', TEXT("IsFXPersistsOnEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x1000 },
		{ '1', TEXT("IsGoryVisualsEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x4000 },
		{ '1', TEXT("IsEffectHiddenInUI"), nullptr, "MGEF", "DATA", 0, 'x', 0x8000 },
		{ '1', TEXT("IsNoRecastEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x20000 },
		{ '1', TEXT("IsPowerAffectsMagnitude"), nullptr, "MGEF", "DATA", 0, 'x', 0x200000 },
		{ '1', TEXT("IsPowerAffectsDuration"), nullptr, "MGEF", "DATA", 0, 'x', 0x400000 },
		{ '1', TEXT("IsPainlessEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x4000000 },
		{ '1', TEXT("IsNoHitEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x8000000 },
		{ '1', TEXT("IsNoDeathDispelEffect"), nullptr, "MGEF", "DATA", 0, 'x', 0x10000000 },
		// (Archetypes, as the game numbers them.)
		{ '1', TEXT("IsValueModifierEffect"), nullptr, "MGEF", "DATA", 64, 'a', 0 },
		{ '1', TEXT("IsScriptEffect"), nullptr, "MGEF", "DATA", 64, 'a', 1 },
		{ '1', TEXT("IsDispelEffect"), nullptr, "MGEF", "DATA", 64, 'a', 2 },
		{ '1', TEXT("IsDualValueModifierEffect"), nullptr, "MGEF", "DATA", 64, 'a', 5 },
		{ '1', TEXT("IsInvisibilityEffect"), nullptr, "MGEF", "DATA", 64, 'a', 11 },
		{ '1', TEXT("IsNightEyeEffect"), nullptr, "MGEF", "DATA", 64, 'a', 14 },
		{ '1', TEXT("IsDetectLifeEffect"), nullptr, "MGEF", "DATA", 64, 'a', 19 },
		{ '1', TEXT("IsParalyzeEffect"), nullptr, "MGEF", "DATA", 64, 'a', 21 },
		{ '1', TEXT("IsStimpakEffect"), nullptr, "MGEF", "DATA", 64, 'a', 31 },
		{ '1', TEXT("IsStaggerEffect"), nullptr, "MGEF", "DATA", 64, 'a', 33 },
		{ '1', TEXT("IsPeakValueEffect"), nullptr, "MGEF", "DATA", 64, 'a', 34 },
		{ '1', TEXT("IsCloakEffect"), nullptr, "MGEF", "DATA", 64, 'a', 35 },
		{ '1', TEXT("IsSlowTimeEffect"), nullptr, "MGEF", "DATA", 64, 'a', 37 },
		{ '1', TEXT("IsDamageEffect"), nullptr, "MGEF", "DATA", 64, 'a', 45 },
		{ '1', TEXT("IsImmunityEffect"), nullptr, "MGEF", "DATA", 64, 'a', 46 },
		{ '1', TEXT("IsJetpackEffect"), nullptr, "MGEF", "DATA", 64, 'a', 48 },

		// ---------------------------------------------------------------- Effect shaders (EFSH DNAM)
		{ '1', TEXT("GetFillAlphaFadeInTime"), TEXT("SetFillAlphaFadeInTime"), "EFSH", "DNAM", 16, 'f', 0 },
		{ '1', TEXT("GetFillAlphaFullTime"), TEXT("SetFillAlphaFullTime"), "EFSH", "DNAM", 20, 'f', 0 },
		{ '1', TEXT("GetFillAlphaFadeOutTime"), TEXT("SetFillAlphaFadeOutTime"), "EFSH", "DNAM", 24, 'f', 0 },
		{ '1', TEXT("GetFillAlphaPersistentPercent"), TEXT("SetFillAlphaPersistentPercent"), "EFSH", "DNAM", 28, 'f', 0 },
		{ '1', TEXT("GetFillAlphaPulseAmplitude"), TEXT("SetFillAlphaPulseAmplitude"), "EFSH", "DNAM", 32, 'f', 0 },
		{ '1', TEXT("GetFillAlphaPulseFrequency"), TEXT("SetFillAlphaPulseFrequency"), "EFSH", "DNAM", 36, 'f', 0 },
		{ '1', TEXT("GetFillTextureUAnimSpeed"), TEXT("SetFillTextureUAnimSpeed"), "EFSH", "DNAM", 40, 'f', 0 },
		{ '1', TEXT("GetFillTextureVAnimSpeed"), TEXT("SetFillTextureVAnimSpeed"), "EFSH", "DNAM", 44, 'f', 0 },
		{ '1', TEXT("GetEdgeExponentValue"), TEXT("SetEdgeExponentValue"), "EFSH", "DNAM", 48, 'f', 0 },
		{ '1', TEXT("GetEdgeAlphaFadeInTime"), TEXT("SetEdgeAlphaFadeInTime"), "EFSH", "DNAM", 56, 'f', 0 },
		{ '1', TEXT("GetEdgeAlphaFullTime"), TEXT("SetEdgeAlphaFullTime"), "EFSH", "DNAM", 60, 'f', 0 },
		{ '1', TEXT("GetEdgeAlphaFadeOutTime"), TEXT("SetEdgeAlphaFadeOutTime"), "EFSH", "DNAM", 64, 'f', 0 },
		{ '1', TEXT("GetEdgeAlphaPersistentPercent"), TEXT("SetEdgeAlphaPersistentPercent"), "EFSH", "DNAM", 68, 'f', 0 },
		{ '1', TEXT("GetEdgeAlphaPulseAmplitude"), TEXT("SetEdgeAlphaPulseAmplitude"), "EFSH", "DNAM", 72, 'f', 0 },
		{ '1', TEXT("GetEdgeAlphaPulseFrequency"), TEXT("SetEdgeAlphaPulseFrequency"), "EFSH", "DNAM", 76, 'f', 0 },
		{ '1', TEXT("GetFillAlphaFullPercent"), TEXT("SetFillAlphaFullPercent"), "EFSH", "DNAM", 80, 'f', 0 },
		{ '1', TEXT("GetEdgeAlphaFullPercent"), TEXT("SetEdgeAlphaFullPercent"), "EFSH", "DNAM", 84, 'f', 0 },
		{ '1', TEXT("GetAlphaTestStartTime"), TEXT("SetAlphaTestStartTime"), "EFSH", "DNAM", 92, 'f', 0 },
		{ '1', TEXT("GetAlphaTestEndTime"), TEXT("SetAlphaTestEndTime"), "EFSH", "DNAM", 96, 'f', 0 },
		{ '1', TEXT("GetAlphaTestStartValue"), TEXT("SetAlphaTestStartValue"), "EFSH", "DNAM", 100, 'f', 0 },
		{ '1', TEXT("GetAlphaTestEndValue"), TEXT("SetAlphaTestEndValue"), "EFSH", "DNAM", 104, 'f', 0 },
		{ '1', TEXT("GetFillTextureUScale"), TEXT("SetFillTextureUScale"), "EFSH", "DNAM", 149, 'f', 0 },
		{ '1', TEXT("GetFillTextureVScale"), TEXT("SetFillTextureVScale"), "EFSH", "DNAM", 153, 'f', 0 },

		// ---------------------------------------------------------------- Explosions (EXPL DATA)
		{ '1', TEXT("GetExplosionLight"), TEXT("SetExplosionLight"), "EXPL", "DATA", 0, 'o', 0 },
		{ '1', TEXT("GetExplosionSound1"), TEXT("SetExplosionSound1"), "EXPL", "DATA", 4, 'o', 0 },
		{ '1', TEXT("GetExplosionSound2"), TEXT("SetExplosionSound2"), "EXPL", "DATA", 8, 'o', 0 },
		{ '1', TEXT("GetExplosionImpactDataSet"), TEXT("SetExplosionImpactDataSet"), "EXPL", "DATA", 12, 'o', 0 },
		{ '1', TEXT("GetExplosionSpawnedProjectile"), TEXT("SetExplosionSpawnedProjectile"), "EXPL", "DATA", 20, 'o', 0 },
		{ '1', TEXT("GetExplosionForce"), TEXT("SetExplosionForce"), "EXPL", "DATA", 24, 'f', 0 },
		{ '1', TEXT("GetExplosionDamage"), TEXT("SetExplosionDamage"), "EXPL", "DATA", 28, 'f', 0 },
		{ '1', TEXT("GetExplosionInnerRadius"), TEXT("SetExplosionInnerRadius"), "EXPL", "DATA", 32, 'f', 0 },
		{ '1', TEXT("GetExplosionOuterRadius"), TEXT("SetExplosionOuterRadius"), "EXPL", "DATA", 36, 'f', 0 },
		{ '1', TEXT("GetExplosionImageSpaceRadius"), TEXT("SetExplosionImageSpaceRadius"), "EXPL", "DATA", 40, 'f', 0 },
		{ '1', TEXT("GetExplosionVerticalOffsetMult"), TEXT("SetExplosionVerticalOffsetMult"), "EXPL", "DATA", 44, 'f', 0 },
		{ '1', TEXT("GetExplosionPlacedObjectAutoFadeDelay"), TEXT("SetExplosionPlacedObjectAutoFadeDelay"), "EXPL", "DATA", 56, 'f', 0 },
		{ '1', TEXT("GetExplosionSpreadDegrees"), TEXT("SetExplosionSpreadDegrees"), "EXPL", "DATA", 76, 'f', 0 },
		{ '1', TEXT("GetExplosionProjectileCount"), TEXT("SetExplosionProjectileCount"), "EXPL", "DATA", 80, 'i', 0 },

		// ---------------------------------------------------------------- Lights (LIGH DATA)
		{ '1', TEXT("GetLightRadius"), TEXT("SetLightRadius"), "LIGH", "DATA", 4, 'i', 0 },
		{ '1', TEXT("GetLightColor"), nullptr, "LIGH", "DATA", 8, 'C', 0 },
		{ '1', TEXT("GetLightFallOffExponent"), TEXT("SetLightFallOffExponent"), "LIGH", "DATA", 16, 'f', 0 },
		{ '1', TEXT("GetLightFOV"), TEXT("SetLightFOV"), "LIGH", "DATA", 20, 'f', 0 },
		{ '1', TEXT("GetNearClipDistance"), TEXT("SetNearClipDistance"), "LIGH", "DATA", 24, 'f', 0 },
		{ '1', TEXT("GetLightNearDistance"), TEXT("SetLightNearDistance"), "LIGH", "DATA", 24, 'f', 0 },
		{ '1', TEXT("GetFlickerPeriod"), TEXT("SetFlickerPeriod"), "LIGH", "DATA", 28, 'f', 0 },
		{ '1', TEXT("GetFlickerIntensityAmplitude"), TEXT("SetFlickerIntensityAmplitude"), "LIGH", "DATA", 32, 'f', 0 },
		{ '1', TEXT("GetFlickerMovementAmplitude"), TEXT("SetFlickerMovementAmplitude"), "LIGH", "DATA", 36, 'f', 0 },
		{ '1', TEXT("GetAttentuationConstant"), TEXT("SetAttentuationConstant"), "LIGH", "DATA", 40, 'f', 0 },
		{ '1', TEXT("GetAttentuationScalar"), nullptr, "LIGH", "DATA", 44, 'f', 0 },
		{ '1', TEXT("GetAttentuationExponent"), TEXT("SetAttentuationExponent"), "LIGH", "DATA", 48, 'f', 0 },
		{ '1', TEXT("GetGodraysNearClipDistance"), TEXT("SetGodraysNearClipDistance"), "LIGH", "DATA", 52, 'f', 0 },

		// ---------------------------------------------------------------- Camera shots (CAMS DATA)
		{ '1', TEXT("GetPlayerTimeMult"), TEXT("SetPlayerTimeMult"), "CAMS", "DATA", 16, 'f', 0 },
		{ '1', TEXT("GetTargetTimeMult"), TEXT("SetTargetTimeMult"), "CAMS", "DATA", 20, 'f', 0 },
		{ '1', TEXT("GetGlobalTimeMult"), TEXT("SetGlobalTimeMult"), "CAMS", "DATA", 24, 'f', 0 },
		{ '1', TEXT("GetCamShotMaxTime"), TEXT("SetCamShotMaxTime"), "CAMS", "DATA", 28, 'f', 0 },
		{ '1', TEXT("GetCamShotMinTime"), TEXT("SetCamShotMinTime"), "CAMS", "DATA", 32, 'f', 0 },
		{ '1', TEXT("GetTargetPercentBetweenActors"), TEXT("SetTargetPercentBetweenActors"), "CAMS", "DATA", 36, 'f', 0 },
		{ '1', TEXT("GetNearTargetDistance"), TEXT("SetNearTargetDistance"), "CAMS", "DATA", 40, 'f', 0 },
		{ '1', TEXT("GetLocationSpring"), TEXT("SetLocationSpring"), "CAMS", "DATA", 44, 'f', 0 },
		{ '1', TEXT("GetTargetSpring"), TEXT("SetTargetSpring"), "CAMS", "DATA", 48, 'f', 0 },
		{ '1', TEXT("GetRotationOffsetX"), TEXT("SetRotationOffsetX"), "CAMS", "DATA", 52, 'f', 0 },
		{ '1', TEXT("GetRotationOffsetY"), TEXT("SetRotationOffsetY"), "CAMS", "DATA", 56, 'f', 0 },
		{ '1', TEXT("GetRotationOffsetZ"), TEXT("SetRotationOffsetZ"), "CAMS", "DATA", 60, 'f', 0 },

		// ---------------------------------------------------------------- Projectiles (PROJ DNAM)
		{ '1', TEXT("CanPassThroughSmallTransparent"), nullptr, "PROJ", "DNAM", 0, 'w', 0x200 },
		{ '1', TEXT("GetProjectileLight"), TEXT("SetProjectileLight"), "PROJ", "DNAM", 16, 'o', 0 },
		{ '1', TEXT("GetMuzzleFlashLight"), TEXT("SetMuzzleFlashLight"), "PROJ", "DNAM", 20, 'o', 0 },
		{ '1', TEXT("GetExplosion"), TEXT("SetExplosion"), "PROJ", "DNAM", 32, 'o', 0 },
		{ '1', TEXT("GetActiveSoundLoop"), TEXT("SetActiveSoundLoop"), "PROJ", "DNAM", 36, 'o', 0 },
		{ '1', TEXT("GetCountdownSound"), TEXT("SetCountdownSound"), "PROJ", "DNAM", 52, 'o', 0 },
		{ '1', TEXT("GetDeactivateSound"), TEXT("SetDeactivateSound"), "PROJ", "DNAM", 56, 'o', 0 },
		{ '1', TEXT("GetWeaponSource"), TEXT("SetWeaponSource"), "PROJ", "DNAM", 60, 'o', 0 },
		{ '1', TEXT("GetDecalTextureSet"), TEXT("SetDecalTextureSet"), "PROJ", "DNAM", 80, 'o', 0 },
		{ '1', TEXT("GetCollisionLayer"), TEXT("SetCollisionLayer"), "PROJ", "DNAM", 84, 'o', 0 },
		{ '1', TEXT("GetVATSProjectile"), TEXT("SetVATSProjectile"), "PROJ", "DNAM", 92, 'o', 0 },

		// ---------------------------------------------------------------- Hazards (HAZD DNAM)
		{ '1', TEXT("GetHazardRadius"), TEXT("SetHazardRadius"), "HAZD", "DNAM", 4, 'f', 0 },
		{ '1', TEXT("GetHazardLifetime"), TEXT("SetHazardLifetime"), "HAZD", "DNAM", 8, 'f', 0 },
		{ '1', TEXT("GetHazardImageSpaceRadius"), TEXT("SetHazardImageSpaceRadius"), "HAZD", "DNAM", 12, 'f', 0 },
		{ '1', TEXT("GetHazardTargetInterval"), TEXT("SetHazardTargetInterval"), "HAZD", "DNAM", 16, 'f', 0 },
		{ '1', TEXT("GetHazardLight"), TEXT("SetHazardLight"), "HAZD", "DNAM", 28, 'o', 0 },
		{ '1', TEXT("GetHazardImpactDataSet"), TEXT("SetHazardImpactDataSet"), "HAZD", "DNAM", 32, 'o', 0 },
		{ '1', TEXT("GetHazardSound"), TEXT("SetHazardSound"), "HAZD", "DNAM", 36, 'o', 0 },
		{ '1', TEXT("GetHazardFullEffectRadius"), TEXT("SetHazardFullEffectRadius"), "HAZD", "DNAM", 40, 'f', 0 },
		{ '1', TEXT("GetHazardTaperWeight"), TEXT("SetHazardTaperWeight"), "HAZD", "DNAM", 44, 'f', 0 },
		{ '1', TEXT("GetHazardTaperCurve"), TEXT("SetHazardTaperCurve"), "HAZD", "DNAM", 48, 'f', 0 },

		// ---------------------------------------------------------------- Characters (NPC_ ACBS and fields)
		{ '1', TEXT("IsFemale"), TEXT("SetFemale"), "NPC_", "ACBS", 0, 'x', 0x1 },
		{ '1', TEXT("IsChargenFacePreset"), TEXT("SetChargenFacePreset"), "NPC_", "ACBS", 0, 'x', 0x4 },
		{ '1', TEXT("IsRespawns"), TEXT("SetRespawns"), "NPC_", "ACBS", 0, 'x', 0x8 },
		{ '1', TEXT("IsAutoCalcStats"), TEXT("SetAutoCalcStats"), "NPC_", "ACBS", 0, 'x', 0x10 },
		{ '1', TEXT("IsPCLevelMult"), TEXT("SetPCLevelMult"), "NPC_", "ACBS", 0, 'x', 0x80 },
		{ '1', TEXT("IsSummonable"), TEXT("SetSummonable"), "NPC_", "ACBS", 0, 'x', 0x4000 },
		{ '1', TEXT("DoesntBleed"), TEXT("SetDoesntBleed"), "NPC_", "ACBS", 0, 'x', 0x10000 },
		{ '1', TEXT("HasBleedoutOverride"), TEXT("SetHasBleedoutOverride"), "NPC_", "ACBS", 0, 'x', 0x40000 },
		{ '1', TEXT("HasOppositeGenderAnims"), TEXT("SetHasOppositeGenderAnims"), "NPC_", "ACBS", 0, 'x', 0x80000 },
		{ '1', TEXT("IsSimpleActor"), TEXT("SetSimpleActor"), "NPC_", "ACBS", 0, 'x', 0x100000 },
		{ '1', TEXT("GetXPValueOffset"), TEXT("SetXPValueOffset"), "NPC_", "ACBS", 4, 's', 0 },
		{ '1', TEXT("GetCalcLevelMin"), TEXT("SetCalcLevelMin"), "NPC_", "ACBS", 8, 'h', 0 },
		{ '1', TEXT("GetCalcLevelMax"), TEXT("SetCalcLevelMax"), "NPC_", "ACBS", 10, 'h', 0 },
		{ '1', TEXT("GetBaseDisposition"), TEXT("SetBaseDisposition"), "NPC_", "ACBS", 12, 's', 0 },
		{ '1', TEXT("HasTraitsTemplate"), TEXT("SetHasTraitsTemplate"), "NPC_", "ACBS", 14, 'w', 0x1 },
		{ '1', TEXT("HasStatsTemplate"), TEXT("SetHasStatsTemplate"), "NPC_", "ACBS", 14, 'w', 0x2 },
		{ '1', TEXT("HasFactionTemplate"), TEXT("SetHasFactionTemplate"), "NPC_", "ACBS", 14, 'w', 0x4 },
		{ '1', TEXT("HasSpellTemplate"), TEXT("SetHasSpellTemplate"), "NPC_", "ACBS", 14, 'w', 0x8 },
		{ '1', TEXT("HasAIDataTemplate"), TEXT("SetHasAIDataTemplate"), "NPC_", "ACBS", 14, 'w', 0x10 },
		{ '1', TEXT("HasAIPackageTemplate"), TEXT("SetHasAIPackageTemplate"), "NPC_", "ACBS", 14, 'w', 0x20 },
		{ '1', TEXT("HasBaseDataTemplate"), TEXT("SetHasBaseDataTemplate"), "NPC_", "ACBS", 14, 'w', 0x80 },
		{ '1', TEXT("HasInventoryTemplate"), TEXT("SetHasInventoryTemplate"), "NPC_", "ACBS", 14, 'w', 0x100 },
		{ '1', TEXT("HasScriptTemplate"), TEXT("SetHasScriptTemplate"), "NPC_", "ACBS", 14, 'w', 0x200 },
		{ '1', TEXT("HasAIDefPackListTemplate"), TEXT("SetHasAIDefPackListTemplate"), "NPC_", "ACBS", 14, 'w', 0x400 },
		{ '1', TEXT("HasAttackDataTemplate"), TEXT("SetHasAttackDataTemplate"), "NPC_", "ACBS", 14, 'w', 0x800 },
		{ '1', TEXT("HasKeywordTemplate"), TEXT("SetHasKeywordTemplate"), "NPC_", "ACBS", 14, 'w', 0x1000 },
		{ '1', TEXT("IsUsesTemplate"), nullptr, "NPC_", "TPLT", 0, 'P', 0 },
		{ '1', TEXT("GetFaceTemplateActorBase"), TEXT("SetFaceTemplateActorBase"), "NPC_", "TPLT", 0, 'o', 0 },
		{ '1', TEXT("GetFarAwaySkin"), TEXT("SetFarAwaySkin"), "NPC_", "ANAM", 0, 'o', 0 },
		{ '1', TEXT("GetPowerArmorFurniture"), TEXT("SetPowerArmorFurniture"), "NPC_", "PFRN", 0, 'o', 0 },
		{ '1', TEXT("GetForcedLocRefType"), TEXT("SetForcedLocRefType"), "NPC_", "FTYP", 0, 'o', 0 },
		{ '1', TEXT("GetGiftFilter"), TEXT("SetGiftFilter"), "NPC_", "GWOR", 0, 'o', 0 },
		{ '1', TEXT("GetShortName"), TEXT("SetShortName"), "NPC_", "SHRT", 0, 't', 0 },
		{ '2', TEXT("GetMinHeight"), TEXT("SetMinHeight"), "NPC_", "NAM6", 0, 'f', 0 },
		{ '2', TEXT("GetMaxHeight"), TEXT("SetMaxHeight"), "NPC_", "NAM4", 0, 'f', 0 },

		// ---------------------------------------------------------------- Factions (FACT)
		{ '1', TEXT("GetFactionCrimeArrest"), TEXT("SetFactionCrimeArrest"), "FACT", "CRVA", 0, 'y', 0xFF },
		{ '1', TEXT("GetFactionCrimeAttackOnSight"), TEXT("SetFactionCrimeAttackOnSight"), "FACT", "CRVA", 1, 'y', 0xFF },
		{ '1', TEXT("GetFactionStartHour"), TEXT("SetFactionStartHour"), "FACT", "VENV", 0, 'h', 0 },
		{ '1', TEXT("GetFactionEndHour"), TEXT("SetFactionEndHour"), "FACT", "VENV", 2, 'h', 0 },
		{ '1', TEXT("GetFactionLocationRadius"), TEXT("SetFactionLocationRadius"), "FACT", "VENV", 4, 'i', 0 },
		{ '1', TEXT("GetFactionBuysStolen"), TEXT("SetFactionBuysStolen"), "FACT", "VENV", 8, 'y', 0xFF },
		{ '1', TEXT("GetFactionNotBuySell"), TEXT("SetFactionNotBuySell"), "FACT", "VENV", 9, 'y', 0xFF },
		{ '1', TEXT("GetFactionBuysNonStolen"), TEXT("SetFactionBuysNonStolen"), "FACT", "VENV", 10, 'y', 0xFF },
		{ '1', TEXT("GetFactionMerchantContainer"), TEXT("SetFactionMerchantContainer"), "FACT", "VENC", 0, 'o', 0 },
		{ '1', TEXT("GetFactionSellBuyList"), TEXT("SetFactionSellBuyList"), "FACT", "VEND", 0, 'o', 0 },

		// ---------------------------------------------------------------- Doors, containers, activators, ammo
		{ '1', TEXT("GetDoorOpenSound"), TEXT("SetDoorOpenSound"), "DOOR", "SNAM", 0, 'o', 0 },
		{ '1', TEXT("GetDoorCloseSound"), TEXT("SetDoorCloseSound"), "DOOR", "ANAM", 0, 'o', 0 },
		{ '1', TEXT("GetDoorLoopSound"), TEXT("SetDoorLoopSound"), "DOOR", "BNAM", 0, 'o', 0 },
		{ '1', TEXT("GetAltOpenText"), TEXT("SetAltOpenText"), "DOOR", "ONAM", 0, 't', 0 },
		{ '1', TEXT("GetAltCloseText"), TEXT("SetAltCloseText"), "DOOR", "CNAM", 0, 't', 0 },
		{ '1', TEXT("GetContainerOpenSound"), TEXT("SetContainerOpenSound"), "CONT", "SNAM", 0, 'o', 0 },
		{ '1', TEXT("GetContainerCloseSound"), TEXT("SetContainerCloseSound"), "CONT", "QNAM", 0, 'o', 0 },
		{ '1', TEXT("GetContainerTakeAllSound"), TEXT("SetContainerTakeAllSound"), "CONT", "TNAM", 0, 'o', 0 },
		{ '1', TEXT("GetContainOnlyList"), TEXT("SetContainOnlyList"), "CONT", "ONAM", 0, 'o', 0 },
		{ '1', TEXT("GetActivatorActivateSound"), TEXT("SetActivatorActivateSound"), "ACTI", "VNAM", 0, 'o', 0 },
		{ '1', TEXT("GetActivatorLoopSound"), TEXT("SetActivatorLoopSound"), "ACTI", "SNAM", 0, 'o', 0 },
		{ '1', TEXT("GetWaterType"), TEXT("SetWaterType"), "ACTI", "WNAM", 0, 'o', 0 },
		{ '2', TEXT("GetAmmoProjectile"), TEXT("SetAmmoProjectile"), "AMMO", "DNAM", 0, 'o', 0 },
		{ '2', TEXT("GetAmmoDamage"), TEXT("SetAmmoDamage"), "AMMO", "DNAM", 8, 'f', 0 },
		{ '2', TEXT("GetAmmoHealth"), TEXT("SetAmmoHealth"), "AMMO", "DNAM", 12, 'i', 0 },
		{ '1', TEXT("GetAmmoShortName"), TEXT("SetAmmoShortName"), "AMMO", "ONAM", 0, 't', 0 },

		// ---------------------------------------------------------------- Idles, idle markers, packages, music, misc
		{ '1', TEXT("GetBehaviorGraphName"), TEXT("SetBehaviorGraphName"), "IDLE", "DNAM", 0, 'z', 0 },
		{ '1', TEXT("GetAnimEventName"), TEXT("SetAnimEventName"), "IDLE", "ENAM", 0, 'z', 0 },
		{ '1', TEXT("GetAnimFileName"), TEXT("SetAnimFileName"), "IDLE", "GNAM", 0, 'z', 0 },
		{ '1', TEXT("GetAnimArchType"), TEXT("SetAnimArchType"), "IDLM", "KNAM", 0, 'o', 0 },
		{ '1', TEXT("GetFlavorAnim"), TEXT("SetFlavorAnim"), "IDLM", "QNAM", 0, 'o', 0 },
		{ '1', TEXT("GetPackageScheduleDataMonth"), TEXT("SetPackageScheduleDataMonth"), "PACK", "PSDT", 0, 'c', 0 },
		{ '1', TEXT("GetPackageScheduleDataDayOfWeek"), TEXT("SetPackageScheduleDataDayOfWeek"), "PACK", "PSDT", 1, 'c', 0 },
		{ '1', TEXT("GetPackageScheduleDataDate"), TEXT("SetPackageScheduleDataDate"), "PACK", "PSDT", 2, 'c', 0 },
		{ '1', TEXT("GetPackageScheduleDataHour"), TEXT("SetPackageScheduleDataHour"), "PACK", "PSDT", 3, 'c', 0 },
		{ '1', TEXT("GetPackageScheduleDataMin"), TEXT("SetPackageScheduleDataMin"), "PACK", "PSDT", 4, 'c', 0 },
		{ '1', TEXT("GetPackageScheduleDataDuration"), TEXT("SetPackageScheduleDataDuration"), "PACK", "PSDT", 8, 'i', 0 },
		{ '1', TEXT("GetPackageCombatStyle"), TEXT("SetPackageCombatStyle"), "PACK", "CNAM", 0, 'o', 0 },
		{ '1', TEXT("GetMusicTypePriority"), TEXT("SetMusicTypePriority"), "MUSC", "PNAM", 0, 'h', 0 },
		{ '1', TEXT("GetMusicTypeFadeDuration"), TEXT("SetMusicTypeFadeDuration"), "MUSC", "WNAM", 0, 'f', 0 },
		{ '1', TEXT("GetMessageShortTitle"), TEXT("SetMessageShortTitle"), "MESG", "NNAM", 0, 't', 0 },
		{ '1', TEXT("GetMessageSWFFile"), TEXT("SetMessageSWFFile"), "MESG", "SNAM", 0, 'z', 0 },
		{ '2', TEXT("GetMessageText"), nullptr, "MESG", "DESC", 0, 't', 0 },
		{ '1', TEXT("GetStaticLeafAmplitude"), TEXT("SetStaticLeafAmplitude"), "STAT", "DNAM", 8, 'f', 0 },
		{ '1', TEXT("GetStaticLeafFrequency"), TEXT("SetStaticLeafFrequency"), "STAT", "DNAM", 12, 'f', 0 },
		{ '1', TEXT("GetParentSoundCategory"), TEXT("SetParentSoundCategory"), "SNCT", "PNAM", 0, 'o', 0 },
		{ '1', TEXT("GetSliderSoundCategory"), TEXT("SetSliderSoundCategory"), "SNCT", "ONAM", 0, 'o', 0 },
		{ '1', TEXT("GetEncounterZoneOwner"), TEXT("SetEncounterZoneOwner"), "ECZN", "DATA", 0, 'o', 0 },
		{ '1', TEXT("GetMatchPCBelowMin"), TEXT("SetMatchPCBelowMin"), "ECZN", "DATA", 10, 'y', 0x2 },
		{ '1', TEXT("GetDisableCombatBoundary"), TEXT("SetDisableCombatBoundary"), "ECZN", "DATA", 10, 'y', 0x4 },
		{ '1', TEXT("GetWorldLocationMarker"), nullptr, "LCTN", "MNAM", 0, 'o', 0 },
		{ '2', TEXT("GetLocationMapMarker"), nullptr, "LCTN", "MNAM", 0, 'o', 0 },
		{ '1', TEXT("GetWorldLocRadius"), TEXT("SetWorldLocRadius"), "LCTN", "RNAM", 0, 'f', 0 },
		{ '1', TEXT("GetActorFadeMult"), TEXT("SetActorFadeMult"), "LCTN", "ANAM", 0, 'f', 0 },
		{ '1', TEXT("GetMusicType"), TEXT("SetMusicType"), "LCTN", "NAM1", 0, 'o', 0 },
		{ '1', TEXT("GetContObjWorkbenchKeyword"), TEXT("SetContObjWorkbenchKeyword"), "COBJ", "BNAM", 0, 'o', 0 },

		// ---------------------------------------------------------------- Interior cell lighting (CELL XCLL)
		{ '3', TEXT("GetInteriorAmbient"), TEXT("SetInteriorAmbient"), "CELL", "XCLL", 0, 'C', 0 },
		{ '3', TEXT("GetInteriorDirectional"), TEXT("SetInteriorDirectional"), "CELL", "XCLL", 4, 'C', 0 },
		{ '3', TEXT("GetInteriorFogColorNear"), TEXT("SetInteriorFogColorNear"), "CELL", "XCLL", 8, 'C', 0 },
		{ '3', TEXT("GetInteriorFogNear"), TEXT("SetInteriorFogNear"), "CELL", "XCLL", 12, 'f', 0 },
		{ '3', TEXT("GetInteriorFogFar"), TEXT("SetInteriorFogFar"), "CELL", "XCLL", 16, 'f', 0 },
		{ '3', TEXT("GetInteriorDirectionalXY"), TEXT("SetInteriorDirectionalXY"), "CELL", "XCLL", 20, 'i', 0 },
		{ '3', TEXT("GetInteriorDirectionalZ"), TEXT("SetInteriorDirectionalZ"), "CELL", "XCLL", 24, 'i', 0 },
		{ '3', TEXT("GetInteriorDirectionalFade"), TEXT("SetInteriorDirectionalFade"), "CELL", "XCLL", 28, 'f', 0 },
		{ '3', TEXT("GetInteriorClipDist"), TEXT("SetInteriorClipDist"), "CELL", "XCLL", 32, 'f', 0 },
		{ '3', TEXT("GetInteriorFogPower"), TEXT("SetInteriorFogPower"), "CELL", "XCLL", 36, 'f', 0 },
		{ '3', TEXT("GetInteriorDirectionalAmbientLightingColorFresnelPower"), TEXT("SetInteriorDirectionalAmbientLightingColorFresnelPower"), "CELL", "XCLL", 68, 'f', 0 },
		{ '3', TEXT("GetInteriorFogColorFar"), TEXT("SetInteriorFogColorFar"), "CELL", "XCLL", 72, 'C', 0 },
		{ '3', TEXT("GetInteriorFogMax"), TEXT("SetInteriorFogMax"), "CELL", "XCLL", 76, 'f', 0 },
		{ '3', TEXT("GetInteriorLightFadeStart"), TEXT("SetInteriorLightFadeStart"), "CELL", "XCLL", 80, 'f', 0 },
		{ '3', TEXT("GetInteriorLightFadeEnd"), TEXT("SetInteriorLightFadeEnd"), "CELL", "XCLL", 84, 'f', 0 },
		{ '3', TEXT("GetInteriorFogHeightMid"), TEXT("SetInteriorFogHeightMid"), "CELL", "XCLL", 92, 'f', 0 },
		{ '3', TEXT("GetInteriorFogHeightRange"), TEXT("SetInteriorFogHeightRange"), "CELL", "XCLL", 96, 'f', 0 },
		{ '3', TEXT("GetInteriorFogColorHighNear"), TEXT("SetInteriorFogColorHighNear"), "CELL", "XCLL", 100, 'C', 0 },
		{ '3', TEXT("GetInteriorFogColorHighFar"), TEXT("SetInteriorFogColorHighFar"), "CELL", "XCLL", 104, 'C', 0 },
		{ '3', TEXT("GetInteriorFogHighDensityScale"), TEXT("SetInteriorFogHighDensityScale"), "CELL", "XCLL", 108, 'f', 0 },
		{ '3', TEXT("GetInteriorFogNearColorScale"), TEXT("SetInteriorFogNearColorScale"), "CELL", "XCLL", 112, 'f', 0 },
		{ '3', TEXT("GetInteriorFogFarColorScale"), TEXT("SetInteriorFogFarColorScale"), "CELL", "XCLL", 116, 'f', 0 },
		{ '3', TEXT("GetInteriorFogHighNearColorScale"), TEXT("SetInteriorFogHighNearColorScale"), "CELL", "XCLL", 120, 'f', 0 },
		{ '3', TEXT("GetInteriorFogHighFarColorScale"), TEXT("SetInteriorFogHighFarColorScale"), "CELL", "XCLL", 124, 'f', 0 },
		{ '3', TEXT("GetInteriorFogFarHeightMid"), TEXT("SetInteriorFogFarHeightMid"), "CELL", "XCLL", 128, 'f', 0 },
		{ '3', TEXT("GetInteriorFogFarHeightRange"), TEXT("SetInteriorFogFarHeightRange"), "CELL", "XCLL", 132, 'f', 0 },
		{ '3', TEXT("HasPrecomputedVisibility"), nullptr, "CELL", "VISI", 0, 'P', 0 },
		{ '2', TEXT("GetCellEncounterZone"), nullptr, "CELL", "XEZN", 0, 'o', 0 },
		{ '2', TEXT("GetCellLocation"), nullptr, "CELL", "XLCN", 0, 'o', 0 },
	};

	uint32 GoeSig(const char* S) { return uint32(uint8(S[0])) | uint32(uint8(S[1])) << 8 | uint32(uint8(S[2])) << 16 | uint32(uint8(S[3])) << 24; }
	int32 GoeSizeOf(char Kind) { switch (Kind) { case 'f': case 'i': case 'x': case 'a': return 4; case 'h': case 's': case 'w': return 2; case 'b': case 'c': case 'y': return 1; default: return 0; } }
}

void UCEScriptSubsystem::RegisterGoeFieldNatives()
{
	FScriptVM& V = *VM;
	// Forms and texts set (by "<form>|<field>|<offset>").
	TSharedRef<TMap<FString, SV>> Kept = MakeShared<TMap<FString, SV>>();
	auto KeyOf = [](const FFormKey& Form, const FGoeField& F) { return FString::Printf(TEXT("%s|%hs|%d"), *Form.ToString(), F.Sub, F.Offset); };

	for (const FGoeField& Field : GoeFields)
	{
		const FGoeField* F = &Field;
		// (Each under all three scripts: a script that doesn't declare it never asks.)
		for (const TCHAR* Script : { TEXT("GardenOfEden"), TEXT("GardenOfEden2"), TEXT("GardenOfEden3") })
		{
		V.RegisterNative(Script, F->Get, [this, F, Kept, KeyOf](FNativeCall& C)
		{
			const FFormKey Form = ArgForm(C, 0);
			const bool bBool = F->Kind == 'x' || F->Kind == 'w' || F->Kind == 'y' || F->Kind == 'a' || F->Kind == 'P';
			const bool bText = F->Kind == 'z' || F->Kind == 't';
			const bool bFloat = F->Kind == 'f';
			C.Result = bBool ? SV::MakeBool(false) : bText ? SV::MakeString(FString()) : bFloat ? SV::MakeFloat(0.f) : F->Kind == 'o' ? SV() : SV::MakeInt(0);
			if (Form.IsNull()) return;
			if (const SV* K = Kept->Find(KeyOf(Form, *F))) { C.Result = *K; return; }
			FRecordData R;
			if (!ReadRecord(Form, R) || R.Type != GoeSig(F->Record)) return;
			const uint32 Sub = GoeSig(F->Sub);
			switch (F->Kind)
			{
			case 'f': { float X = 0.f; R.Read(Sub, F->Offset, X); C.Result = SV::MakeFloat(X); break; }
			case 'i': { int32 X = 0; R.Read(Sub, F->Offset, X); C.Result = SV::MakeInt(X); break; }
			case 'h': { uint16 X = 0; R.Read(Sub, F->Offset, X); C.Result = SV::MakeInt(X); break; }
			case 's': { int16 X = 0; R.Read(Sub, F->Offset, X); C.Result = SV::MakeInt(X); break; }
			case 'b': { uint8 X = 0; R.Read(Sub, F->Offset, X); C.Result = SV::MakeInt(X); break; }
			case 'c': { int8 X = 0; R.Read(Sub, F->Offset, X); C.Result = SV::MakeInt(X); break; }
			case 'x': { uint32 X = 0; R.Read(Sub, F->Offset, X); C.Result = SV::MakeBool((X & F->Value) != 0); break; }
			case 'w': { uint16 X = 0; R.Read(Sub, F->Offset, X); C.Result = SV::MakeBool((X & F->Value) != 0); break; }
			case 'y': { uint8 X = 0; R.Read(Sub, F->Offset, X); C.Result = SV::MakeBool((X & F->Value) != 0); break; }
			case 'a': { uint32 X = ~0u; C.Result = SV::MakeBool(R.Read(Sub, F->Offset, X) && X == F->Value); break; }
			case 'P': C.Result = SV::MakeBool(R.Get(Sub).Num() > 0); break;
			case 'C': { uint8 RGB[3] = {}; for (int32 i = 0; i < 3; ++i) R.Read(Sub, F->Offset + i, RGB[i]); C.Result = SV::MakeInt(int32(RGB[0]) << 16 | int32(RGB[1]) << 8 | RGB[2]); break; }
			case 'o': { const FFormKey K = R.GetFormKey(Sub, F->Offset); C.Result = K.IsNull() ? SV() : FormValue(K, TEXT("Form")); break; }
			case 'z': C.Result = SV::MakeString(R.GetString(Sub)); break;
			case 't': { const TSharedPtr<const FCEGameData> D = GameData(); C.Result = SV::MakeString(D ? D->GetText(R, Sub) : FString()); break; }
			default: break;
			}
		});
		if (!F->Set) continue;
		V.RegisterNative(Script, F->Set, [this, F, Kept, KeyOf](FNativeCall& C)
		{
			const FFormKey Form = ArgForm(C, 0);
			FRecordData R;
			if (Form.IsNull() || !C.Args.IsValidIndex(1) || !ReadRecord(Form, R) || R.Type != GoeSig(F->Record)) { C.Result = SV::MakeBool(false); return; }
			const SV& Value = C.Args[1];
			// Texts and forms: kept and given back; the setter returning a String gives the old text.
			if (F->Kind == 'o' || F->Kind == 'z' || F->Kind == 't')
			{
				Kept->Add(KeyOf(Form, *F), F->Kind == 'o' ? Value : SV::MakeString(Value.AsString()));
				C.Result = F->Kind == 'o' ? SV::MakeBool(true) : SV::MakeString(Value.AsString());
				return;
			}
			const TSharedPtr<const FCEGameData> D = GameData();
			if (!D) { C.Result = SV::MakeBool(false); return; }
			const uint32 Sub = GoeSig(F->Sub);
			uint8 Bytes[4] = {};
			const int32 Size = F->Kind == 'C' ? 3 : GoeSizeOf(F->Kind);
			switch (F->Kind)
			{
			case 'f': { const float X = Value.AsFloat(); FMemory::Memcpy(Bytes, &X, 4); break; }
			case 'i': { const int32 X = Value.AsInt(); FMemory::Memcpy(Bytes, &X, 4); break; }
			case 'h': case 's': { const int16 X = int16(Value.AsInt()); FMemory::Memcpy(Bytes, &X, 2); break; }
			case 'b': case 'c': Bytes[0] = uint8(Value.AsInt()); break;
			case 'x': { uint32 X = 0; R.Read(Sub, F->Offset, X); X = Value.AsBool() ? (X | F->Value) : (X & ~F->Value); FMemory::Memcpy(Bytes, &X, 4); break; }
			case 'w': { uint16 X = 0; R.Read(Sub, F->Offset, X); X = uint16(Value.AsBool() ? (X | F->Value) : (X & ~F->Value)); FMemory::Memcpy(Bytes, &X, 2); break; }
			case 'y': { uint8 X = 0; R.Read(Sub, F->Offset, X); X = uint8(Value.AsBool() ? (X | F->Value) : (X & ~F->Value)); Bytes[0] = F->Value == 0xFF ? uint8(Value.AsBool()) : X; break; }
			case 'C': { const int32 X = Value.AsInt(); Bytes[0] = uint8(X >> 16); Bytes[1] = uint8(X >> 8); Bytes[2] = uint8(X); break; }
			default: C.Result = SV::MakeBool(false); return;
			}
			RecordCache.Remove(Form);
			D->GetFieldEdits().Set(Form, Sub, F->Offset, TConstArrayView<uint8>(Bytes, Size));
			C.Result = SV::MakeBool(R.Get(Sub).Num() >= F->Offset + Size);
		});
		}
	}
	// A light's colour from its parts.
	for (const TCHAR* Script : { TEXT("GardenOfEden"), TEXT("GardenOfEden2"), TEXT("GardenOfEden3") }) V.RegisterNative(Script, TEXT("SetLightColor"), [this](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> D = GameData();
		if (Form.IsNull() || !D || C.Args.Num() < 4) return;
		const uint8 Bytes[3] = { uint8(C.Args[1].AsInt()), uint8(C.Args[2].AsInt()), uint8(C.Args[3].AsInt()) };
		RecordCache.Remove(Form);
			D->GetFieldEdits().Set(Form, Tag("DATA"), 8, TConstArrayView<uint8>(Bytes, 3));
	});
	// A cell's directional ambient colour by face (0-5: X+, X-, Y+, Y-, Z+, Z-; 6 specular), XCLL 40 on.
	for (const TCHAR* Script : { TEXT("GardenOfEden"), TEXT("GardenOfEden2"), TEXT("GardenOfEden3") }) V.RegisterNative(Script, TEXT("GetInteriorDirectionalAmbientLightingColorValue"), [this](FNativeCall& C)
	{
		FRecordData R;
		const int32 Face = C.Args.IsValidIndex(1) ? C.Args[1].AsInt() : -1;
		uint8 RGB[3] = {};
		if (Face >= 0 && Face < 7 && ReadRecord(ArgForm(C, 0), R)) for (int32 i = 0; i < 3; ++i) R.Read(Tag("XCLL"), 40 + Face * 4 + i, RGB[i]);
		C.Result = SV::MakeInt(int32(RGB[0]) << 16 | int32(RGB[1]) << 8 | RGB[2]);
	});
	for (const TCHAR* Script : { TEXT("GardenOfEden"), TEXT("GardenOfEden2"), TEXT("GardenOfEden3") }) V.RegisterNative(Script, TEXT("SetInteriorDirectionalAmbientLightingColorValue"), [this](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		const TSharedPtr<const FCEGameData> D = GameData();
		const int32 Face = C.Args.IsValidIndex(1) ? C.Args[1].AsInt() : -1;
		if (Form.IsNull() || !D || Face < 0 || Face >= 7 || !C.Args.IsValidIndex(2)) { C.Result = SV::MakeBool(false); return; }
		const int32 X = C.Args[2].AsInt();
		const uint8 Bytes[3] = { uint8(X >> 16), uint8(X >> 8), uint8(X) };
		RecordCache.Remove(Form);
			D->GetFieldEdits().Set(Form, Tag("XCLL"), 40 + Face * 4, TConstArrayView<uint8>(Bytes, 3));
		C.Result = SV::MakeBool(true);
	});
}
