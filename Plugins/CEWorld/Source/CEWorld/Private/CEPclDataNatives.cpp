// SPDX-License-Identifier: MIT
// Papyrus Common Library's record data: <Class>.GetData(form) -> its System:<Class>#Data struct, SetData(form, data);
// EncounterZone.Get/SetGameData; Perk's entries; Message.MessageBoxEx; and the ScriptObject functions (variables,
// auto properties, parents, copies). From the library's published declarations (its .pex files).
// - GetData reads the record's fields (the offsets below are the game's record layouts); members a record doesn't
//   store stay at their defaults (0, "", None).
// - SetData keeps the struct for the form (this session) and GetData gives it back after; the engine's own use of
//   the record (how a door sounds, what a container holds) is unchanged.
// - Perk entries: the PRKE/DATA/EPFT/EPFD entries in order (DecodePerk); set values are kept the same way.
// - MessageBoxEx shows the box; the receiver's function gets the chosen button's index.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/ItemRecords.h"
#include "CEData/PerkRecords.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	/** One member read from the record: Sub's bytes at Offset as Kind. Kinds: 'b' u8, 'c' i8, 'h' u16, 'i' u32/i32,
	 *  'f' float, 'o' form id, 'z' the field's text, 't' the field's (localized) text, 'H' the record header's flags,
	 *  'B' a bool (u8 not 0), 'x' a bool: bit Offset of the u32 at the start of Sub. */
	struct FPclMember { const TCHAR* Name; const char* Sub; int32 Offset; TCHAR Kind; };
	struct FPclLayout { const TCHAR* Class; const char* Record; TArray<FPclMember> Members; };

	const TArray<FPclLayout>& PclLayouts()
	{
		static const TArray<FPclLayout> L = {
			{ TEXT("Activator"), "ACTI", { { TEXT("FormFlags"), "", 0, 'H' }, { TEXT("LoopSound"), "SNAM", 0, 'o' }, { TEXT("ActivateSound"), "VNAM", 0, 'o' }, { TEXT("Water"), "WNAM", 0, 'o' }, { TEXT("Flags"), "FNAM", 0, 'h' } } },
			{ TEXT("AimModel"), "AMDL", {
				{ TEXT("ConeMinAngle"), "DNAM", 0, 'f' }, { TEXT("ConeMaxAngle"), "DNAM", 4, 'f' }, { TEXT("ConeIncreasePerShot"), "DNAM", 8, 'f' }, { TEXT("ConeDecreasePerSec"), "DNAM", 12, 'f' },
				{ TEXT("ConeDecreaseDelayMS"), "DNAM", 16, 'i' }, { TEXT("ConeSneakMult"), "DNAM", 20, 'f' }, { TEXT("RecoilDiminishSpringForce"), "DNAM", 24, 'f' }, { TEXT("RecoilDiminishSightsMult"), "DNAM", 28, 'f' },
				{ TEXT("RecoilMaxAnglePerShot"), "DNAM", 32, 'f' }, { TEXT("RecoilMinAnglePerShot"), "DNAM", 36, 'f' }, { TEXT("RecoilHipMult"), "DNAM", 40, 'f' }, { TEXT("RunawayRecoilShots"), "DNAM", 44, 'i' },
				{ TEXT("RecoilArcAngle"), "DNAM", 48, 'f' }, { TEXT("RecoilArcRotateAngle"), "DNAM", 52, 'f' }, { TEXT("BaseStability"), "DNAM", 60, 'f' } } },
			{ TEXT("Ammo"), "AMMO", { { TEXT("UsedProjectile"), "DNAM", 0, 'o' }, { TEXT("Flags"), "DNAM", 4, 'b' }, { TEXT("Damage"), "DNAM", 8, 'f' }, { TEXT("Health"), "DNAM", 12, 'i' }, { TEXT("ShortName"), "ONAM", 0, 't' } } },
			{ TEXT("Book"), "BOOK", { { TEXT("Flags"), "DNAM", 0, 'b' }, { TEXT("TextOffsetX"), "DNAM", 8, 'i' }, { TEXT("TextOffsetY"), "DNAM", 12, 'i' }, { TEXT("InventoryModel"), "INAM", 0, 'o' } } },
			{ TEXT("Cell"), "CELL", { { TEXT("FormFlags"), "", 0, 'H' }, { TEXT("Flags"), "DATA", 0, 'h' } } },
			{ TEXT("WorldSpace"), "WRLD", { { TEXT("FormFlags"), "", 0, 'H' }, { TEXT("Flags"), "DATA", 0, 'b' } } },
			{ TEXT("Component"), "CMPO", { { TEXT("CraftSound"), "CUSD", 0, 'o' }, { TEXT("ScrapItem"), "MNAM", 0, 'o' }, { TEXT("ScrapScalar"), "GNAM", 0, 'o' } } },
			{ TEXT("Container"), "CONT", { { TEXT("FormFlags"), "", 0, 'H' }, { TEXT("Flags"), "DATA", 0, 'b' }, { TEXT("OpenSound"), "SNAM", 0, 'o' }, { TEXT("CloseSound"), "QNAM", 0, 'o' }, { TEXT("TakeAllSound"), "TNAM", 0, 'o' } } },
			{ TEXT("Door"), "DOOR", { { TEXT("FormFlags"), "", 0, 'H' }, { TEXT("OpenSound"), "SNAM", 0, 'o' }, { TEXT("CloseSound"), "ANAM", 0, 'o' }, { TEXT("LoopSound"), "BNAM", 0, 'o' }, { TEXT("Flags"), "FNAM", 0, 'b' },
				{ TEXT("AltOpenText"), "ONAM", 0, 't' }, { TEXT("AltCloseText"), "CNAM", 0, 't' } } },
			{ TEXT("Enchantment"), "ENCH", { { TEXT("Flags"), "ENIT", 4, 'i' }, { TEXT("CastType"), "ENIT", 8, 'i' }, { TEXT("TargetType"), "ENIT", 16, 'i' }, { TEXT("Type"), "ENIT", 20, 'i' },
				{ TEXT("ChargeTime"), "ENIT", 24, 'f' }, { TEXT("BaseEnchantment"), "ENIT", 28, 'o' }, { TEXT("WornRestrictions"), "ENIT", 32, 'o' } } },
			{ TEXT("EncounterZone"), "ECZN", { { TEXT("Owner"), "DATA", 0, 'o' }, { TEXT("ParentLocation"), "DATA", 4, 'o' }, { TEXT("OwnerRank"), "DATA", 8, 'c' }, { TEXT("MinLevel"), "DATA", 9, 'c' }, { TEXT("Flags"), "DATA", 10, 'b' }, { TEXT("MaxLevel"), "DATA", 11, 'c' } } },
			{ TEXT("Explosion"), "EXPL", {
				{ TEXT("UsedLight"), "DATA", 0, 'o' }, { TEXT("Sound01"), "DATA", 4, 'o' }, { TEXT("Sound02"), "DATA", 8, 'o' }, { TEXT("ImpactData"), "DATA", 12, 'o' }, { TEXT("PlacedObject"), "DATA", 16, 'o' },
				{ TEXT("SpawnedProjectile"), "DATA", 20, 'o' }, { TEXT("Force"), "DATA", 24, 'f' }, { TEXT("Damage"), "DATA", 28, 'f' }, { TEXT("InnerRadius"), "DATA", 32, 'f' }, { TEXT("OuterRadius"), "DATA", 36, 'f' },
				{ TEXT("ImageSpaceRadius"), "DATA", 40, 'f' }, { TEXT("VerticalOffsetMult"), "DATA", 44, 'f' }, { TEXT("Flags"), "DATA", 48, 'i' }, { TEXT("SoundLevel"), "DATA", 52, 'i' },
				{ TEXT("PlacedObjectAutoFadeDelay"), "DATA", 56, 'f' }, { TEXT("StaggerMagnitude"), "DATA", 60, 'i' }, { TEXT("ProjectileSpreadAngle"), "DATA", 76, 'f' }, { TEXT("ProjectileCount"), "DATA", 80, 'i' } } },
			{ TEXT("Faction"), "FACT", {
				{ TEXT("Flags"), "DATA", 0, 'i' }, { TEXT("ExteriorJailMarker"), "JAIL", 0, 'o' }, { TEXT("CompanionWaitMarker"), "WAIT", 0, 'o' }, { TEXT("StolenItemsContainer"), "STOL", 0, 'o' },
				{ TEXT("PlayerInventoryContainer"), "PLCN", 0, 'o' }, { TEXT("SharedCrimeFactions"), "CRGR", 0, 'o' }, { TEXT("JailOutfit"), "JOUT", 0, 'o' },
				{ TEXT("Arrests"), "CRVA", 0, 'B' }, { TEXT("AttacksOnSight"), "CRVA", 1, 'B' }, { TEXT("MurderValue"), "CRVA", 2, 'h' }, { TEXT("AssaultValue"), "CRVA", 4, 'h' }, { TEXT("TrespassValue"), "CRVA", 6, 'h' },
				{ TEXT("PickpocketValue"), "CRVA", 8, 'h' }, { TEXT("StealMult"), "CRVA", 12, 'f' }, { TEXT("EscapeValue"), "CRVA", 16, 'h' },
				{ TEXT("MerchantContainer"), "VENC", 0, 'o' }, { TEXT("MerchantStartHour"), "VENV", 0, 'h' }, { TEXT("MerchantEndHour"), "VENV", 2, 'h' }, { TEXT("MerchantRadius"), "VENV", 4, 'i' },
				{ TEXT("BuysStolenItems"), "VENV", 8, 'B' }, { TEXT("TradesEverything"), "VENV", 9, 'B' }, { TEXT("BuysNonStolenItems"), "VENV", 10, 'B' } } },
			{ TEXT("Flora"), "FLOR", { { TEXT("HarvestItem"), "PFIG", 0, 'o' }, { TEXT("HarvestSound"), "SNAM", 0, 'o' }, { TEXT("SpringHarvestChance"), "PFPC", 0, 'b' }, { TEXT("SummerHarvestChance"), "PFPC", 1, 'b' },
				{ TEXT("FallHarvestChance"), "PFPC", 2, 'b' }, { TEXT("WinterHarvestChance"), "PFPC", 3, 'b' } } },
			{ TEXT("Holotape"), "NOTE", { { TEXT("Type"), "DNAM", 0, 'b' }, { TEXT("PlayingProgram"), "PNAM", 0, 'z' }, { TEXT("PlayingScene"), "SNAM", 0, 'o' }, { TEXT("PlayingSound"), "SNAM", 0, 'o' }, { TEXT("PlayingTerminal"), "TNAM", 0, 'o' } } },
			{ TEXT("MagicEffect"), "MGEF", {
				{ TEXT("Flags"), "DATA", 0, 'i' }, { TEXT("BaseCost"), "DATA", 4, 'f' }, { TEXT("ResistValue"), "DATA", 16, 'o' }, { TEXT("CastingLight"), "DATA", 24, 'o' }, { TEXT("TaperWeight"), "DATA", 28, 'f' },
				{ TEXT("HitShader"), "DATA", 32, 'o' }, { TEXT("EnchantShader"), "DATA", 36, 'o' }, { TEXT("SpellArea"), "DATA", 44, 'i' }, { TEXT("SpellChargeTime"), "DATA", 48, 'f' }, { TEXT("TaperCurve"), "DATA", 52, 'f' },
				{ TEXT("TaperDuration"), "DATA", 56, 'f' }, { TEXT("SecondaryValueWeight"), "DATA", 60, 'f' }, { TEXT("Archetype"), "DATA", 64, 'i' }, { TEXT("PrimaryValue"), "DATA", 68, 'o' },
				{ TEXT("EffectProjectile"), "DATA", 72, 'o' }, { TEXT("EffectExplosion"), "DATA", 76, 'o' }, { TEXT("CastType"), "DATA", 80, 'i' }, { TEXT("TargetType"), "DATA", 84, 'i' }, { TEXT("SecondaryValue"), "DATA", 88, 'o' },
				{ TEXT("CastingArt"), "DATA", 92, 'o' }, { TEXT("HitArt"), "DATA", 96, 'o' }, { TEXT("ImpactData"), "DATA", 100, 'o' }, { TEXT("SkillUsageMult"), "DATA", 104, 'f' }, { TEXT("Enchant"), "DATA", 116, 'o' },
				{ TEXT("HitVisuals"), "DATA", 120, 'o' }, { TEXT("EnchantVisuals"), "DATA", 124, 'o' }, { TEXT("EquipAbility"), "DATA", 128, 'o' }, { TEXT("ImageSpaceMod"), "DATA", 132, 'o' }, { TEXT("ApplyingPerk"), "DATA", 136, 'o' },
				{ TEXT("AIScore"), "DATA", 144, 'f' }, { TEXT("AIDelayTime"), "DATA", 148, 'f' }, { TEXT("Description"), "DNAM", 0, 't' } } },
			{ TEXT("Message"), "MESG", { { TEXT("Flags"), "DNAM", 0, 'i' }, { TEXT("DisplayTime"), "TNAM", 0, 'i' }, { TEXT("ShortName"), "NNAM", 0, 't' }, { TEXT("OwnerQuest"), "QNAM", 0, 'o' }, { TEXT("InterfaceFile"), "SNAM", 0, 'z' } } },
			{ TEXT("MovementType"), "MOVT", { { TEXT("Name"), "MNAM", 0, 'z' } } },
			{ TEXT("Potion"), "ALCH", { { TEXT("Flags"), "ENIT", 4, 'i' }, { TEXT("Addiction"), "ENIT", 8, 'o' }, { TEXT("AddictionChance"), "ENIT", 12, 'f' }, { TEXT("ConsumeSound"), "ENIT", 16, 'o' },
				{ TEXT("CraftSound"), "CUSD", 0, 'o' }, { TEXT("AddictionName"), "DNAM", 0, 't' } } },
			{ TEXT("Projectile"), "PROJ", {
				{ TEXT("Flags"), "DNAM", 0, 'h' }, { TEXT("Type"), "DNAM", 2, 'h' }, { TEXT("Gravity"), "DNAM", 4, 'f' }, { TEXT("Speed"), "DNAM", 8, 'f' }, { TEXT("Range"), "DNAM", 12, 'f' }, { TEXT("EffectLight"), "DNAM", 16, 'o' },
				{ TEXT("MuzzleFlashLight"), "DNAM", 20, 'o' }, { TEXT("ExplosionProximity"), "DNAM", 24, 'f' }, { TEXT("ExplosionTimer"), "DNAM", 28, 'f' }, { TEXT("ExplosionObject"), "DNAM", 32, 'o' }, { TEXT("PlayedSound"), "DNAM", 36, 'o' },
				{ TEXT("MuzzleFlashDuration"), "DNAM", 40, 'f' }, { TEXT("FadeDuration"), "DNAM", 44, 'f' }, { TEXT("ImpactForce"), "DNAM", 48, 'f' }, { TEXT("CountdownSound"), "DNAM", 52, 'o' }, { TEXT("DisarmSound"), "DNAM", 56, 'o' },
				{ TEXT("SourceWeapon"), "DNAM", 60, 'o' }, { TEXT("ConeSpread"), "DNAM", 64, 'f' }, { TEXT("CollisionRadius"), "DNAM", 68, 'f' }, { TEXT("Lifetime"), "DNAM", 72, 'f' }, { TEXT("RelaunchInterval"), "DNAM", 76, 'f' },
				{ TEXT("Decal"), "DNAM", 80, 'o' }, { TEXT("Layer"), "DNAM", 84, 'o' }, { TEXT("TracerFrequency"), "DNAM", 88, 'b' }, { TEXT("VATSProjectile"), "DNAM", 92, 'o' }, { TEXT("SoundLevel"), "VNAM", 0, 'i' } } },
			{ TEXT("Spell"), "SPEL", { { TEXT("Flags"), "SPIT", 4, 'i' }, { TEXT("Type"), "SPIT", 8, 'i' }, { TEXT("ChargeTime"), "SPIT", 12, 'f' }, { TEXT("CastType"), "SPIT", 16, 'i' }, { TEXT("TargetType"), "SPIT", 20, 'i' },
				{ TEXT("CastDuration"), "SPIT", 24, 'f' }, { TEXT("Range"), "SPIT", 28, 'f' }, { TEXT("CastingPerk"), "SPIT", 32, 'o' } } },
		};
		return L;
	}
	const FPclLayout* PclLayoutOf(const FString& Class)
	{
		return PclLayouts().FindByPredicate([&](const FPclLayout& L) { return Class.Equals(L.Class, ESearchCase::IgnoreCase); });
	}
	uint32 PclDataSig(const char* S) { return S && S[0] ? uint32(uint8(S[0])) | uint32(uint8(S[1])) << 8 | uint32(uint8(S[2])) << 16 | uint32(uint8(S[3])) << 24 : 0; }

	TSharedPtr<CEScript::FScriptArray> PclDataArray(FName Type)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		return A;
	}

	/** A struct's copy (its arrays and structs copied too), so a kept one isn't changed through what a script got. */
	SV PclDataCopy(const SV& V, int32 Depth = 0)
	{
		if (Depth > 8) return V;
		if (V.Type == EType::Struct && V.Struct)
		{
			SV Out = V;
			Out.Struct = MakeShared<CEScript::FScriptStruct>(*V.Struct);
			for (SV& M : Out.Struct->Members) M = PclDataCopy(M, Depth + 1);
			return Out;
		}
		if (V.Type == EType::Array && V.Array)
		{
			SV Out = V;
			Out.Array = MakeShared<CEScript::FScriptArray>(*V.Array);
			for (SV& M : Out.Array->Items) M = PclDataCopy(M, Depth + 1);
			return Out;
		}
		return V;
	}
}

void UCEScriptSubsystem::RegisterPclDataNatives()
{
	FScriptVM& V = *VM;
	auto Set = [](SV& S, const TCHAR* Member, SV Value) { if (SV* M = FScriptVM::StructMember(S, Member)) *M = MoveTemp(Value); };
	// Kept SetData structs, by "<class>|<form>".
	TSharedRef<TMap<FString, SV>> Kept = MakeShared<TMap<FString, SV>>();
	auto KeyOf = [](const TCHAR* Class, const FFormKey& Form) { return FString::Printf(TEXT("%s|%s"), Class, *Form.ToString()); };

	// The effects list of SPEL / ENCH / ALCH (System:MagicItem#Entry).
	auto Effects = [this, Set](const FRecordData& R)
	{
		TSharedPtr<CEScript::FScriptArray> A = PclDataArray(TEXT("System:MagicItem#Entry"));
		FSpellInfo Info;
		CEData::DecodeSpell(R, Info);
		for (const FEffectItem& E : Info.Effects)
		{
			SV S = VM->NewStruct(TEXT("System:MagicItem#Entry"));
			Set(S, TEXT("Effect"), FormValue(E.Effect, TEXT("MagicEffect")));
			Set(S, TEXT("Magnitude"), SV::MakeFloat(E.Magnitude));
			Set(S, TEXT("Area"), SV::MakeInt(E.Area));
			Set(S, TEXT("Duration"), SV::MakeInt(E.Duration));
			A->Items.Add(S);
		}
		return SV::MakeArray(A);
	};

	auto Read = [this, Set, Effects](const FPclLayout& L, const FFormKey& Form, const FRecordData& R)
	{
		SV S = VM->NewStruct(FName(FString::Printf(TEXT("System:%s#Data"), L.Class)));
		if (S.IsNone()) return S;
		const TSharedPtr<const FCEGameData> Data = GameData();
		for (const FPclMember& M : L.Members)
		{
			const uint32 Sub = PclDataSig(M.Sub);
			switch (M.Kind)
			{
			case 'H': Set(S, M.Name, SV::MakeInt(int32(R.Flags))); break;
			case 'b': { uint8 X = 0; if (R.Read(Sub, M.Offset, X)) Set(S, M.Name, SV::MakeInt(X)); break; }
			case 'c': { int8 X = 0; if (R.Read(Sub, M.Offset, X)) Set(S, M.Name, SV::MakeInt(X)); break; }
			case 'B': { uint8 X = 0; if (R.Read(Sub, M.Offset, X)) Set(S, M.Name, SV::MakeBool(X != 0)); break; }
			case 'h': { uint16 X = 0; if (R.Read(Sub, M.Offset, X)) Set(S, M.Name, SV::MakeInt(X)); break; }
			case 'i': { int32 X = 0; if (R.Read(Sub, M.Offset, X)) Set(S, M.Name, SV::MakeInt(X)); break; }
			case 'f': { float X = 0.f; if (R.Read(Sub, M.Offset, X)) Set(S, M.Name, SV::MakeFloat(X)); break; }
			case 'o': { const FFormKey K = R.GetFormKey(Sub, M.Offset); if (!K.IsNull()) Set(S, M.Name, FormValue(K, TEXT("Form"))); break; }
			case 'z': Set(S, M.Name, SV::MakeString(R.GetString(Sub))); break;
			case 't': Set(S, M.Name, SV::MakeString(Data ? Data->GetText(R, Sub) : FString())); break;
			default: break;
			}
		}
		const FString Class = L.Class;
		if (Class == TEXT("Enchantment") || Class == TEXT("Potion") || Class == TEXT("Spell")) Set(S, TEXT("Effects"), Effects(R));
		if (Class == TEXT("Explosion"))
		{
			FVector3f At = FVector3f::ZeroVector;
			R.Read(Tag("DATA"), 64, At.X);
			R.Read(Tag("DATA"), 68, At.Y);
			R.Read(Tag("DATA"), 72, At.Z);
			SV P = VM->NewStruct(TEXT("System:Vectors#Vector3"));
			Set(P, TEXT("X"), SV::MakeFloat(At.X));
			Set(P, TEXT("Y"), SV::MakeFloat(At.Y));
			Set(P, TEXT("Z"), SV::MakeFloat(At.Z));
			Set(S, TEXT("SpawnPosition"), P);
		}
		if (Class == TEXT("Container"))
		{
			// CNTO (item, count), each followed by its COED (owner, ...) when it has one.
			TSharedPtr<CEScript::FScriptArray> A = PclDataArray(TEXT("System:Container#Entry"));
			for (const FRecordData::FField& F : R.Fields)
			{
				const uint8* B = R.Data.GetData() + F.Offset;
				if (F.Tag == Tag("CNTO") && F.Size >= 8)
				{
					uint32 Id = 0;
					int32 Count = 0;
					FMemory::Memcpy(&Id, B, 4);
					FMemory::Memcpy(&Count, B + 4, 4);
					SV E = VM->NewStruct(TEXT("System:Container#Entry"));
					Set(E, TEXT("Item"), FormValue(R.ResolveFormId(Id), TEXT("Form")));
					Set(E, TEXT("Count"), SV::MakeInt(Count));
					A->Items.Add(E);
				}
				else if (F.Tag == Tag("COED") && F.Size >= 4 && A->Items.Num())
				{
					uint32 Id = 0;
					FMemory::Memcpy(&Id, B, 4);
					if (Id) Set(A->Items.Last(), TEXT("Owner"), FormValue(R.ResolveFormId(Id), TEXT("Form")));
				}
			}
			Set(S, TEXT("Items"), SV::MakeArray(A));
		}
		if (Class == TEXT("Faction"))
		{
			TSharedPtr<CEScript::FScriptArray> A = PclDataArray(TEXT("System:Faction#Relation"));
			for (const FRecordData::FField& F : R.Fields)
			{
				if (F.Tag != Tag("XNAM") || F.Size < 12) continue;
				const uint8* B = R.Data.GetData() + F.Offset;
				uint32 Id = 0;
				int32 Modifier = 0, Reaction = 0;
				FMemory::Memcpy(&Id, B, 4);
				FMemory::Memcpy(&Modifier, B + 4, 4);
				FMemory::Memcpy(&Reaction, B + 8, 4);
				SV E = VM->NewStruct(TEXT("System:Faction#Relation"));
				Set(E, TEXT("Object"), FormValue(R.ResolveFormId(Id), TEXT("Faction")));
				Set(E, TEXT("Modifier"), SV::MakeInt(Modifier));
				Set(E, TEXT("CombatReaction"), SV::MakeInt(Reaction));
				A->Items.Add(E);
			}
			Set(S, TEXT("Relations"), SV::MakeArray(A));
		}
		if (Class == TEXT("FormList"))
		{
			// The record's entries, and those scripts added.
			TSharedPtr<CEScript::FScriptArray> Editor = PclDataArray(TEXT("Form")), Script = PclDataArray(TEXT("Form"));
			TSet<FFormKey> Own;
			for (const FRecordData::FField& F : R.Fields)
			{
				if (F.Tag != Tag("LNAM") || F.Size < 4) continue;
				uint32 Id = 0;
				FMemory::Memcpy(&Id, R.Data.GetData() + F.Offset, 4);
				const FFormKey K = R.ResolveFormId(Id);
				Own.Add(K);
				Editor->Items.Add(FormValue(K, TEXT("Form")));
			}
			for (const FFormKey& K : GetListContents(Form)) if (!Own.Contains(K)) Script->Items.Add(FormValue(K, TEXT("Form")));
			Set(S, TEXT("EditorForms"), SV::MakeArray(Editor));
			Set(S, TEXT("ScriptForms"), SV::MakeArray(Script));
		}
		if (Class == TEXT("MiscObject"))
		{
			// CVPA: (component, count) pairs.
			TSharedPtr<CEScript::FScriptArray> A = PclDataArray(TEXT("System:MiscObject#Entry"));
			for (const FRecordData::FField& F : R.Fields)
			{
				if (F.Tag != Tag("CVPA")) continue;
				const uint8* B = R.Data.GetData() + F.Offset;
				for (int64 o = 0; o + 8 <= int64(F.Size); o += 8)
				{
					uint32 Id = 0, Count = 0;
					FMemory::Memcpy(&Id, B + o, 4);
					FMemory::Memcpy(&Count, B + o + 4, 4);
					SV E = VM->NewStruct(TEXT("System:MiscObject#Entry"));
					Set(E, TEXT("Object"), FormValue(R.ResolveFormId(Id), TEXT("Component")));
					Set(E, TEXT("Count"), SV::MakeInt(int32(Count)));
					Set(E, TEXT("DisplayIndex"), SV::MakeInt(A->Items.Num()));
					A->Items.Add(E);
				}
			}
			Set(S, TEXT("Components"), SV::MakeArray(A));
		}
		if (Class == TEXT("MovementType"))
		{
			// SPED: per direction (left, right, forward, back, pitch, roll, yaw) standing / walking / running / sprinting.
			static const TCHAR* Directions[] = { TEXT("Left"), TEXT("Right"), TEXT("Forward"), TEXT("Backward"), TEXT("Pitch"), TEXT("Roll"), TEXT("Yaw") };
			for (int32 d = 0; d < 7; ++d)
			{
				SV E = VM->NewStruct(TEXT("System:MovementType#Entry"));
				static const TCHAR* Speeds[] = { TEXT("Standing"), TEXT("Walking"), TEXT("Running"), TEXT("Sprinting") };
				for (int32 s = 0; s < 4; ++s) { float X = 0.f; if (R.Read(Tag("SPED"), (d * 4 + s) * 4, X)) Set(E, Speeds[s], SV::MakeFloat(X)); }
				Set(S, Directions[d], E);
			}
		}
		if (Class == TEXT("Message"))
		{
			TSharedPtr<CEScript::FScriptArray> A = PclDataArray(TEXT("String"));
			const TSharedPtr<const FCEGameData> D = GameData();
			for (int32 i = 0; i < R.Fields.Num(); ++i) if (R.Fields[i].Tag == Tag("ITXT") && D) A->Items.Add(SV::MakeString(D->GetFieldText(R, i)));
			Set(S, TEXT("Buttons"), SV::MakeArray(A));
		}
		return S;
	};

	for (const FPclLayout& L : PclLayouts())
	{
		const FString Class = L.Class;
		const FName Script(*(TEXT("System:") + Class));
		const TCHAR* ClassName = L.Class;
		const FPclLayout* Layout = &L;
		V.RegisterNative(Script, TEXT("GetData"), [this, Kept, KeyOf, Read, ClassName, Layout](FNativeCall& C)
		{
			const FFormKey Form = ArgForm(C, 0);
			if (const SV* K = Kept->Find(KeyOf(ClassName, Form))) { C.Result = PclDataCopy(*K); return; }
			FRecordData R;
			C.Result = !Form.IsNull() && ReadRecord(Form, R) && R.Type == PclDataSig(Layout->Record) ? Read(*Layout, Form, R) : SV();
		});
		V.RegisterNative(Script, TEXT("SetData"), [this, Kept, KeyOf, ClassName](FNativeCall& C)
		{
			const FFormKey Form = ArgForm(C, 0);
			if (!Form.IsNull() && C.Args.IsValidIndex(1) && C.Args[1].Type == EType::Struct) Kept->Add(KeyOf(ClassName, Form), PclDataCopy(C.Args[1]));
		});
	}
	// MiscObject's components (CVPA) come with no layout members of their own.
	V.RegisterNative(TEXT("System:MiscObject"), TEXT("GetData"), [this, Kept, KeyOf, Read](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		if (const SV* K = Kept->Find(KeyOf(TEXT("MiscObject"), Form))) { C.Result = PclDataCopy(*K); return; }
		FRecordData R;
		static const FPclLayout Misc{ TEXT("MiscObject"), "MISC", {} };
		C.Result = !Form.IsNull() && ReadRecord(Form, R) && R.Type == Tag("MISC") ? Read(Misc, Form, R) : SV();
	});
	V.RegisterNative(TEXT("System:MiscObject"), TEXT("SetData"), [this, Kept, KeyOf](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		if (!Form.IsNull() && C.Args.IsValidIndex(1) && C.Args[1].Type == EType::Struct) Kept->Add(KeyOf(TEXT("MiscObject"), Form), PclDataCopy(C.Args[1]));
	});
	V.RegisterNative(TEXT("System:FormList"), TEXT("GetData"), [this, Kept, KeyOf, Read](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		if (const SV* K = Kept->Find(KeyOf(TEXT("FormList"), Form))) { C.Result = PclDataCopy(*K); return; }
		FRecordData R;
		static const FPclLayout List{ TEXT("FormList"), "FLST", {} };
		C.Result = !Form.IsNull() && ReadRecord(Form, R) && R.Type == Tag("FLST") ? Read(List, Form, R) : SV();
	});
	V.RegisterNative(TEXT("System:FormList"), TEXT("SetData"), [this, Kept, KeyOf](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		if (!Form.IsNull() && C.Args.IsValidIndex(1) && C.Args[1].Type == EType::Struct) Kept->Add(KeyOf(TEXT("FormList"), Form), PclDataCopy(C.Args[1]));
	});
	// An encounter zone's game data: when it was last attached and detached, its reset time and level (the level
	// it was set to by the player's when first visited; 0 until then).
	V.RegisterNative(TEXT("System:EncounterZone"), TEXT("GetGameData"), [this, Kept, KeyOf, Set](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		if (const SV* K = Kept->Find(KeyOf(TEXT("EncounterZoneGame"), Form))) { C.Result = PclDataCopy(*K); return; }
		SV S = VM->NewStruct(TEXT("System:EncounterZone#GameData"));
		FRecordData R;
		if (!Form.IsNull() && ReadRecord(Form, R) && R.Type == Tag("ECZN"))
		{
			int8 MinLevel = 0;
			R.Read(Tag("DATA"), 9, MinLevel);
			Set(S, TEXT("ZoneLevel"), SV::MakeInt(MinLevel));
			C.Result = S;
			return;
		}
		C.Result = SV();
	});
	V.RegisterNative(TEXT("System:EncounterZone"), TEXT("SetGameData"), [this, Kept, KeyOf](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		if (!Form.IsNull() && C.Args.IsValidIndex(1) && C.Args[1].Type == EType::Struct) Kept->Add(KeyOf(TEXT("EncounterZoneGame"), Form), PclDataCopy(C.Args[1]));
	});

	// ================================================================ Perk
	const FName Perk(TEXT("System:Perk"));
	// Entries (set ones kept by "<perk>|<index>|<what>").
	TSharedRef<TMap<FString, SV>> PerkSet = MakeShared<TMap<FString, SV>>();
	auto Entry = [this](const FNativeCall& C, FPerkRecord& Out) -> const FPerkRecord::FEffect*
	{
		FRecordData R;
		const int32 Index = C.Args.IsValidIndex(1) ? C.Args[1].AsInt() : -1;
		if (!ReadRecord(ArgForm(C, 0), R) || !CEData::DecodePerk(R, Out) || !Out.Effects.IsValidIndex(Index)) return nullptr;
		return &Out.Effects[Index];
	};
	auto PerkKey = [this](const FNativeCall& C, const TCHAR* What) { return FString::Printf(TEXT("%s|%d|%s"), *ArgForm(C, 0).ToString(), C.Args.IsValidIndex(1) ? C.Args[1].AsInt() : -1, What); };
	V.RegisterNative(Perk, TEXT("GetData"), [this, Kept, KeyOf, Set](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		if (const SV* K = Kept->Find(KeyOf(TEXT("Perk"), Form))) { C.Result = PclDataCopy(*K); return; }
		FRecordData R;
		FPerkRecord P;
		if (Form.IsNull() || !ReadRecord(Form, R) || !CEData::DecodePerk(R, P)) { C.Result = SV(); return; }
		SV S = VM->NewStruct(TEXT("System:Perk#Data"));
		TSharedPtr<CEScript::FScriptArray> A = PclDataArray(TEXT("System:Perk#Entry"));
		for (const FPerkRecord::FEffect& E : P.Effects)
		{
			SV X = VM->NewStruct(TEXT("System:Perk#Entry"));
			Set(X, TEXT("Rank"), SV::MakeInt(E.Rank));
			Set(X, TEXT("Priority"), SV::MakeInt(E.Priority));
			A->Items.Add(X);
		}
		Set(S, TEXT("Entries"), SV::MakeArray(A));
		Set(S, TEXT("NextPerk"), FormValue(P.Next, TEXT("Perk")));
		Set(S, TEXT("IsTrait"), SV::MakeBool(P.bTrait));
		Set(S, TEXT("IsHidden"), SV::MakeBool(P.bHidden));
		Set(S, TEXT("IsPlayable"), SV::MakeBool(P.bPlayable));
		Set(S, TEXT("Level"), SV::MakeInt(P.Level));
		Set(S, TEXT("RankCount"), SV::MakeInt(P.NumRanks));
		Set(S, TEXT("InterfaceFile"), SV::MakeString(P.Swf));
		Set(S, TEXT("PlayedSound"), FormValue(P.Sound, TEXT("Sound")));
		C.Result = S;
	});
	V.RegisterNative(Perk, TEXT("SetData"), [this, Kept, KeyOf](FNativeCall& C)
	{
		const FFormKey Form = ArgForm(C, 0);
		if (!Form.IsNull() && C.Args.IsValidIndex(1) && C.Args[1].Type == EType::Struct) Kept->Add(KeyOf(TEXT("Perk"), Form), PclDataCopy(C.Args[1]));
	});
	// The entry's type (PRKE: 0 quest stage, 1 ability, 2 entry point) and its entry point's function.
	V.RegisterNative(Perk, TEXT("GetNthEntryType"), [Entry](FNativeCall& C) { FPerkRecord P; const FPerkRecord::FEffect* E = Entry(C, P); C.Result = SV::MakeInt(E ? E->Type : -1); });
	V.RegisterNative(Perk, TEXT("GetNthEntryFunctionType"), [Entry](FNativeCall& C) { FPerkRecord P; const FPerkRecord::FEffect* E = Entry(C, P); C.Result = SV::MakeInt(E && E->Type == 2 ? E->Function : -1); });
	struct FPerkPart { const TCHAR* Name; const TCHAR* What; };
	// Values: the entry point's first value (EPFD float), the two values, the actor value and value, the spell, the
	// leveled list, the text, the quest stage.
	auto Getters = [this, PerkSet, PerkKey, Entry, Set](const TCHAR* What) -> FNativeFunction
	{
		const FString W = What;
		return [this, PerkSet, PerkKey, Entry, Set, W](FNativeCall& C)
		{
			if (const SV* K = PerkSet->Find(PerkKey(C, *W))) { C.Result = PclDataCopy(*K); return; }
			FPerkRecord P;
			const FPerkRecord::FEffect* E = Entry(C, P);
			if (!E) { C.Result = W == TEXT("Value") ? SV::MakeFloat(0.f) : W == TEXT("Text") ? SV::MakeString(FString()) : SV(); return; }
			if (W == TEXT("Value")) C.Result = SV::MakeFloat(E->Value);
			else if (W == TEXT("Spell")) C.Result = (E->Type == 1 || E->ParamType == 4 || E->ParamType == 5) && !E->Form.IsNull() ? FormValue(E->Type == 1 ? E->Form : E->ParamForm, TEXT("Spell")) : SV();
			else if (W == TEXT("LeveledList")) C.Result = E->ParamType == 3 ? FormValue(E->ParamForm, TEXT("LeveledItem")) : SV();
			else if (W == TEXT("Text"))
			{
				FRecordData R;
				const TSharedPtr<const FCEGameData> Data = GameData();
				C.Result = SV::MakeString(E->LabelField != INDEX_NONE && Data && ReadRecord(ArgForm(C, 0), R) ? Data->GetFieldText(R, E->LabelField) : FString());
			}
			else if (W == TEXT("Quest"))
			{
				SV S = VM->NewStruct(TEXT("System:Perk#QuestEntry"));
				if (E->Type == 0) { Set(S, TEXT("Object"), FormValue(E->Form, TEXT("Quest"))); Set(S, TEXT("Stage"), SV::MakeInt(E->Stage)); }
				C.Result = S;
			}
			else if (W == TEXT("ValueTwo"))
			{
				SV S = VM->NewStruct(TEXT("System:Perk#ValueTwoEntry"));
				Set(S, TEXT("Value01"), SV::MakeFloat(E->Value));
				Set(S, TEXT("Value02"), SV::MakeFloat(E->Value2));
				C.Result = S;
			}
			else if (W == TEXT("ActorValue"))
			{
				SV S = VM->NewStruct(TEXT("System:Perk#ActorValueEntry"));
				Set(S, TEXT("Object"), FormValue(E->ParamForm, TEXT("ActorValue")));
				Set(S, TEXT("value"), SV::MakeFloat(E->Value));
				C.Result = S;
			}
		};
	};
	auto Setters = [this, PerkSet, PerkKey, Entry](const TCHAR* What) -> FNativeFunction
	{
		const FString W = What;
		return [this, PerkSet, PerkKey, Entry, W](FNativeCall& C)
		{
			FPerkRecord P;
			if (!Entry(C, P) || !C.Args.IsValidIndex(2)) { C.Result = SV::MakeBool(false); return; }
			PerkSet->Add(PerkKey(C, *W), PclDataCopy(C.Args[2]));
			C.Result = SV::MakeBool(true);
		};
	};
	for (const FPerkPart& Part : { FPerkPart{ TEXT("NthEntryValue"), TEXT("Value") }, FPerkPart{ TEXT("NthEntrySpell"), TEXT("Spell") }, FPerkPart{ TEXT("NthEntryLeveledList"), TEXT("LeveledList") },
		FPerkPart{ TEXT("NthEntryText"), TEXT("Text") }, FPerkPart{ TEXT("NthQuestEntry"), TEXT("Quest") }, FPerkPart{ TEXT("NthValueTwoEntry"), TEXT("ValueTwo") }, FPerkPart{ TEXT("NthActorValueEntry"), TEXT("ActorValue") } })
	{
		V.RegisterNative(Perk, FName(FString(TEXT("Get")) + Part.Name), Getters(Part.What));
		V.RegisterNative(Perk, FName(FString(TEXT("Set")) + Part.Name), Setters(Part.What));
	}

	// ================================================================ Message.MessageBoxEx
	V.RegisterNative(TEXT("System:Message"), TEXT("MessageBoxEx"), [this](FNativeCall& C)
	{
		const SV Receiver = C.Args.IsValidIndex(0) ? C.Args[0] : SV();
		FCEMessageBox Box;
		Box.Text = C.Args.IsValidIndex(1) ? C.Args[1].AsString() : FString();
		if (C.Args.IsValidIndex(2) && C.Args[2].Type == EType::Array && C.Args[2].Array) for (const SV& B : C.Args[2].Array->Items) Box.Buttons.Add(B.AsString());
		if (Box.Buttons.IsEmpty()) Box.Buttons.Add(TEXT("OK"));
		const SV* Object = FScriptVM::StructMember(Receiver, TEXT("Object"));
		const SV* Name = FScriptVM::StructMember(Receiver, TEXT("ObjectName"));
		const SV* Function = FScriptVM::StructMember(Receiver, TEXT("FunctionName"));
		const TWeakPtr<FScriptInstance> Target = Object && Object->Type == EType::Object ? Object->Object : nullptr;
		const FString Script = Name ? Name->AsString() : FString(), Fn = Function ? Function->AsString() : FString();
		if (!ShowMessageBox) return;
		TWeakObjectPtr<UCEScriptSubsystem> Self(this);
		ShowMessageBox(Box, [Self, Target, Script, Fn](int32 Button)
		{
			if (!Self.IsValid() || Fn.IsEmpty() || !Self->VM) return;
			if (const TSharedPtr<FScriptInstance> T = Target.Pin()) Self->VM->Call(T, FName(*Fn), { SV::MakeInt(Button) });
			else if (!Script.IsEmpty()) Self->CallGlobalFunction(Script, Fn, { SV::MakeInt(Button) });
		});
	});

	// ================================================================ ScriptObject
	const FName SO(TEXT("System:ScriptObject"));
	auto ObjectArg = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) && C.Args[i].Type == EType::Object ? C.Args[i].Object : nullptr; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	V.RegisterNative(SO, TEXT("GetParentName"), [ObjectArg](FNativeCall& C)
	{
		const TSharedPtr<FScriptInstance> O = ObjectArg(C, 0);
		C.Result = SV::MakeString(O && O->Class && O->Class->Parent ? O->Class->Parent->Name.ToString() : FString());
	});
	V.RegisterNative(SO, TEXT("IsInstanceOf"), [ObjectArg, Str](FNativeCall& C)
	{
		const TSharedPtr<FScriptInstance> O = ObjectArg(C, 0);
		C.Result = SV::MakeBool(O && O->Class && O->Class->IsA(FName(*Str(C, 1))));
	});
	// Exists: a compiled script of that name is there; IsLoaded: it's been read (reading it now if it hasn't).
	auto Exists = [this, Str](FNativeCall& C)
	{
		const FString Name = Str(C, 0);
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FString Path = TEXT("scripts/") + Name.Replace(TEXT(":"), TEXT("/")).ToLower() + TEXT(".pex");
		C.Result = SV::MakeBool(!Name.IsEmpty() && Data && Data->GetVfs().Exists(Path));
	};
	V.RegisterNative(SO, TEXT("Exists"), Exists);
	V.RegisterNative(SO, TEXT("IsLoaded"), [this, Exists](FNativeCall& C)
	{
		Exists(C);
		if (C.Result.AsBool()) C.Result = SV::MakeBool(VM->GetClass(FName(*C.Args[0].AsString())) != nullptr);
	});
	auto Variable = [](const TSharedPtr<FScriptInstance>& O, const FString& Name) -> SV*
	{
		if (!O || !O->Class) return nullptr;
		for (const FScriptClass* K = O->Class; K; K = K->Parent)
		{
			for (const FString& N : { Name, TEXT("::") + Name + TEXT("_var") })
			{
				if (const int32* I = K->VariableIndex.Find(FName(*N)); I && O->Variables.IsValidIndex(*I)) return &O->Variables[*I];
			}
		}
		return nullptr;
	};
	auto AutoProperty = [](const TSharedPtr<FScriptInstance>& O, const FString& Name) -> SV*
	{
		const FScriptClass::FProperty* P = O && O->Class ? O->Class->FindProperty(FName(*Name)) : nullptr;
		return P && O->Variables.IsValidIndex(P->AutoVariable) ? &O->Variables[P->AutoVariable] : nullptr;
	};
	V.RegisterNative(SO, TEXT("GetVariableValue"), [ObjectArg, Str, Variable](FNativeCall& C) { const SV* X = Variable(ObjectArg(C, 0), Str(C, 1)); C.Result = X ? *X : SV(); });
	V.RegisterNative(SO, TEXT("SetVariableValue"), [ObjectArg, Str, Variable](FNativeCall& C)
	{
		SV* X = Variable(ObjectArg(C, 0), Str(C, 1));
		if (X && C.Args.IsValidIndex(2)) *X = C.Args[2];
		C.Result = SV::MakeBool(X != nullptr);
	});
	V.RegisterNative(SO, TEXT("GetAutoPropertyValue"), [ObjectArg, Str, AutoProperty](FNativeCall& C) { const SV* X = AutoProperty(ObjectArg(C, 0), Str(C, 1)); C.Result = X ? *X : SV(); });
	V.RegisterNative(SO, TEXT("SetAutoPropertyValue"), [ObjectArg, Str, AutoProperty](FNativeCall& C)
	{
		SV* X = AutoProperty(ObjectArg(C, 0), Str(C, 1));
		if (X && C.Args.IsValidIndex(2)) *X = C.Args[2];
		C.Result = SV::MakeBool(X != nullptr);
	});
	V.RegisterNative(SO, TEXT("IsRegisteredForRemoteEvent"), [this, ObjectArg, Str](FNativeCall& C)
	{
		const TSharedPtr<FScriptInstance> Listener = ObjectArg(C, 0), Sender = ObjectArg(C, 1);
		const TSharedPtr<FScriptGameObject> Source = Sender ? Sender->Owner.Pin() : nullptr;
		C.Result = SV::MakeBool(Listener && Source && VM->IsRegisteredForRemote(Listener, Source, FName(*Str(C, 2))));
	});
	// A copy: a script object of its own (no form), with the same variables (structs and arrays shared, as Papyrus
	// copies them) and state.
	V.RegisterNative(SO, TEXT("Copy"), [this, ObjectArg](FNativeCall& C)
	{
		const TSharedPtr<FScriptInstance> O = ObjectArg(C, 0);
		if (!O || !O->Class) { C.Result = SV(); return; }
		TSharedRef<FScriptGameObject> Owner = MakeShared<FScriptGameObject>();
		Owner->NativeClass = TEXT("ScriptObject");
		const TSharedPtr<FScriptInstance> Made = VM->Attach(Owner, O->Class->Name);
		if (!Made) { C.Result = SV(); return; }
		FreeScriptObjects.Add(Owner);
		Made->Variables = O->Variables;
		Made->State = O->State;
		C.Result = SV::MakeObject(Made);
	});

	// ================================================================ Events: everything a receiver has
	const FName Ev(TEXT("System:Events"));
	auto Matches = [this](const FNativeCall& C, const FPclRegistration& R) { return PclReceiverIs(C.Args.IsValidIndex(0) ? C.Args[0] : SV(), R); };
	V.RegisterNative(Ev, TEXT("IsRegisteredForAny"), [this, Matches](FNativeCall& C)
	{
		C.Result = SV::MakeBool(PclAnyRegistration([&](const FPclRegistration& R) { return Matches(C, R); }, false));
	});
	V.RegisterNative(Ev, TEXT("UnregisterForAny"), [this, Matches](FNativeCall& C)
	{
		C.Result = SV::MakeBool(PclAnyRegistration([&](const FPclRegistration& R) { return Matches(C, R); }, true));
	});
	// Every registration whose receiver is that script's.
	V.RegisterNative(Ev, TEXT("UnregisterForAll"), [this, Str](FNativeCall& C)
	{
		const FString Script = Str(C, 0);
		C.Result = SV::MakeBool(!Script.IsEmpty() && PclAnyRegistration([&](const FPclRegistration& R) { return PclRegistrationScript(R).Equals(Script, ESearchCase::IgnoreCase); }, true));
	});
}
