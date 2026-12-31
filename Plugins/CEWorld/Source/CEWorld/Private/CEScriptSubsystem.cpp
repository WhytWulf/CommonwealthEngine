// SPDX-License-Identifier: MIT
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEModCheck.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEBehaviorRuntime.h"
#include "CEScriptState.h"
#include "CEScriptTriggerShape.h"
#include "CEWorld/CECellActor.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/Conditions.h"
#include "CEData/DataVfs.h"
#include "CEData/NifFile.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEData/ScriptData.h"
#include "Async/ParallelFor.h"
#include "Misc/FileHelper.h"
#include "CEScript/ScriptSurvey.h"
#include "CEScript/ScriptVM.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "RenderTimer.h"

using namespace CEScript;

static TAutoConsoleVariable<bool> CVarScripts(TEXT("ce.Scripts"), true, TEXT("Run the game's Papyrus scripts."));
static TAutoConsoleVariable<bool> CVarOnLoadWhenEnabled(TEXT("ce.Scripts.OnLoadWhenEnabled"), true,
	TEXT("OnLoad as the game sends it: when a reference's 3D loads (a disabled one when it's enabled), also to its aliases' scripts. 0: to every scripted reference as its cell loads."));
static TAutoConsoleVariable<int32> CVarScriptBudget(TEXT("ce.Scripts.Budget"), 50000, TEXT("Papyrus instructions per frame at most."));
static TAutoConsoleVariable<bool> CVarScriptLogBind(TEXT("ce.Scripts.LogBind"), false, TEXT("Log each reference's scripts as they are attached."));
static TAutoConsoleVariable<FString> CVarScriptOpTrace(TEXT("ce.Scripts.TraceOps"), TEXT(""),
	TEXT("Log every instruction of script functions whose name contains this (debugging)."));
static TAutoConsoleVariable<FString> CVarScriptTrace(TEXT("ce.Scripts.Trace"), TEXT(""),
	TEXT("Log every script call whose Class.Function contains one of these +-separated texts, with arguments (and natives' results). Empty: off."));
static TAutoConsoleVariable<bool> CVarScriptLog(TEXT("ce.Scripts.Log"), true, TEXT("Log script traces and errors."));
/** Bumped each time ce.Scripts.Profile is set (each script subsystem acts on a request once). */
static uint32 GScriptProfileRequests = 0;
static void OnScriptProfileSet(IConsoleVariable*) { ++GScriptProfileRequests; }
static TAutoConsoleVariable<float> CVarScriptProfile(TEXT("ce.Scripts.Profile"), 0.f,
	TEXT("Profile the scripts for this many seconds, then log the script functions and natives that took the most game-thread ")
	TEXT("time (self time, calls). 0 = stop (and log what was measured so far). Set it again to profile again."),
	FConsoleVariableDelegate::CreateStatic(&OnScriptProfileSet));

namespace
{
	constexpr uint32 ScTag(const char (&S)[5]) { return uint32(S[0]) | uint32(S[1]) << 8 | uint32(S[2]) << 16 | uint32(S[3]) << 24; }

	const TMap<uint32, FName>& NativeClasses()
	{
		// The script class each record type is (its Papyrus native type).
		static const TMap<uint32, FName> Map = {
			{ ScTag("REFR"), TEXT("ObjectReference") }, { ScTag("ACHR"), TEXT("Actor") }, { ScTag("QUST"), TEXT("Quest") },
			{ ScTag("GLOB"), TEXT("GlobalVariable") }, { ScTag("KYWD"), TEXT("Keyword") }, { ScTag("FACT"), TEXT("Faction") },
			{ ScTag("MESG"), TEXT("Message") }, { ScTag("CELL"), TEXT("Cell") }, { ScTag("ACTI"), TEXT("Activator") },
			{ ScTag("DOOR"), TEXT("Door") }, { ScTag("CONT"), TEXT("Container") }, { ScTag("MISC"), TEXT("MiscObject") },
			{ ScTag("WEAP"), TEXT("Weapon") }, { ScTag("ARMO"), TEXT("Armor") }, { ScTag("NPC_"), TEXT("ActorBase") },
			{ ScTag("FLST"), TEXT("FormList") }, { ScTag("SNDR"), TEXT("Sound") }, { ScTag("LCTN"), TEXT("Location") },
			{ ScTag("WRLD"), TEXT("WorldSpace") }, { ScTag("SPEL"), TEXT("Spell") }, { ScTag("MGEF"), TEXT("MagicEffect") },
			{ ScTag("PERK"), TEXT("Perk") }, { ScTag("ALCH"), TEXT("Potion") }, { ScTag("BOOK"), TEXT("Book") },
			{ ScTag("KEYM"), TEXT("Key") }, { ScTag("AMMO"), TEXT("Ammo") }, { ScTag("IDLE"), TEXT("Idle") },
			{ ScTag("SCEN"), TEXT("Scene") }, { ScTag("TERM"), TEXT("Terminal") }, { ScTag("FURN"), TEXT("Furniture") },
			{ ScTag("LIGH"), TEXT("Light") }, { ScTag("STAT"), TEXT("Static") }, { ScTag("OTFT"), TEXT("Outfit") },
			{ ScTag("LVLI"), TEXT("LeveledItem") }, { ScTag("LVLN"), TEXT("LeveledActor") }, { ScTag("EXPL"), TEXT("Explosion") },
			{ ScTag("HAZD"), TEXT("Hazard") }, { ScTag("PROJ"), TEXT("Projectile") }, { ScTag("ECZN"), TEXT("EncounterZone") },
			{ ScTag("WTHR"), TEXT("Weather") }, { ScTag("IMAD"), TEXT("ImageSpaceModifier") }, { ScTag("RACE"), TEXT("Race") },
			{ ScTag("AVIF"), TEXT("ActorValue") }, { ScTag("CMPO"), TEXT("Component") }, { ScTag("OMOD"), TEXT("ObjectMod") },
			{ ScTag("HDPT"), TEXT("HeadPart") }, { ScTag("EFSH"), TEXT("EffectShader") }, { ScTag("ENCH"), TEXT("Enchantment") },
			{ ScTag("INGR"), TEXT("Ingredient") }, { ScTag("CLAS"), TEXT("Class") }, { ScTag("SCRL"), TEXT("Scroll") },
			{ ScTag("MUSC"), TEXT("MusicType") }, { ScTag("SOUN"), TEXT("Sound") }, { ScTag("TACT"), TEXT("TalkingActivator") },
			{ ScTag("INFO"), TEXT("TopicInfo") }, { ScTag("DIAL"), TEXT("Topic") }, { ScTag("PACK"), TEXT("Package") },
			{ ScTag("LCRT"), TEXT("LocationRefType") }, { ScTag("IDLM"), TEXT("IdleMarker") }, { ScTag("NOTE"), TEXT("Holotape") },
			{ ScTag("VTYP"), TEXT("VoiceType") }, { ScTag("CAMS"), TEXT("CameraShot") }, { ScTag("COBJ"), TEXT("ConstructibleObject") },
			{ ScTag("ARTO"), TEXT("VisualEffect") }, { ScTag("MSTT"), TEXT("MovableStatic") }, { ScTag("FLOR"), TEXT("Flora") },
			{ ScTag("LVSP"), TEXT("LeveledSpell") }, { ScTag("ASTP"), TEXT("AssociationType") }, { ScTag("SNCT"), TEXT("SoundCategory") },
			{ ScTag("INNR"), TEXT("InstanceNamingRules") }, { ScTag("AACT"), TEXT("Action") }, { ScTag("EQUP"), TEXT("EquipSlot") },
			{ ScTag("SPGD"), TEXT("ShaderParticleGeometry") }, { ScTag("WATR"), TEXT("WaterType") }, { ScTag("CPTH"), TEXT("CameraPath") },
			{ ScTag("SMQN"), TEXT("Form") }, { ScTag("TXST"), TEXT("TextureSet") }, { ScTag("GRAS"), TEXT("Form") },
			{ ScTag("SCOL"), TEXT("Static") }, { ScTag("BNDS"), TEXT("Form") }, { ScTag("DFOB"), TEXT("Form") },
			{ ScTag("PGRE"), TEXT("ObjectReference") }, { ScTag("PMIS"), TEXT("ObjectReference") }, { ScTag("PARW"), TEXT("ObjectReference") },
			{ ScTag("PBEA"), TEXT("ObjectReference") }, { ScTag("PFLA"), TEXT("ObjectReference") }, { ScTag("PCON"), TEXT("ObjectReference") },
			{ ScTag("PBAR"), TEXT("ObjectReference") }, { ScTag("PHZD"), TEXT("ObjectReference") },
			{ ScTag("SCSN"), TEXT("SoundCategorySnapshot") }, { ScTag("RFCT"), TEXT("VisualEffect") }, { ScTag("IPDS"), TEXT("ImpactDataSet") },
			{ ScTag("CSTY"), TEXT("CombatStyle") }, { ScTag("MSWP"), TEXT("MatSwap") }, { ScTag("SOPM"), TEXT("OutputModel") }, { ScTag("ARMA"), TEXT("ArmorAddon") },
		};
		return Map;
	}
}

UCEScriptSubsystem::UCEScriptSubsystem()
{
	// Only requests made from now on (a new world doesn't start a profile someone asked of an earlier one).
	ProfileWindow.SeenRequest = GScriptProfileRequests;
}
UCEScriptSubsystem::~UCEScriptSubsystem() = default;

FFormKey UCEScriptSubsystem::PlayerReference()
{
	// Made once: this is asked at the top of every reference lookup (an FName from text hashes it each time).
	static const FFormKey Player(FName(TEXT("Fallout4.esm")), 0x14);
	return Player;
}

static const FName PlayerPlugin(TEXT("<player>"));

FFormKey UCEScriptSubsystem::PlayerReferenceFor(uint32 PlayerId)
{
	return PlayerId <= 1 ? PlayerReference() : FFormKey(PlayerPlugin, PlayerId);
}

bool UCEScriptSubsystem::IsPlayerReference(const FFormKey& Reference)
{
	return Reference == PlayerReference() || (Reference.Plugin == PlayerPlugin && Reference.LocalId > 1);
}

uint32 UCEScriptSubsystem::PlayerIdOf(const FFormKey& Reference)
{
	return Reference.Plugin == PlayerPlugin && Reference.LocalId > 1 ? Reference.LocalId : 0;
}

FFormKey UCEScriptSubsystem::ActingPlayer() const
{
	return VM ? PlayerReferenceFor(uint32(VM->CurrentContext())) : PlayerReference();
}

UCEScriptSubsystem::FScopedActingPlayer::FScopedActingPlayer(UCEScriptSubsystem* InScripts, const FFormKey& Player) : Scripts(InScripts)
{
	if (Scripts && Scripts->VM) Was = Scripts->VM->SetAmbientContext(PlayerIdOf(Player));
}

UCEScriptSubsystem::FScopedActingPlayer::~FScopedActingPlayer()
{
	if (Scripts && Scripts->VM) Scripts->VM->SetAmbientContext(Was);
}

bool UCEScriptSubsystem::EnsureVM()
{
	if (VM) return true;
	if (!CVarScripts.GetValueOnGameThread()) return false;
	UCEWorldSubsystem* World = GetWorld() && GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return false;
	VM = MakeUnique<FScriptVM>();
	TWeakPtr<const FCEGameData> WeakData = Data;
	VM->SetLoader([WeakData](FName Name, TArray64<uint8>& Out)
	{
		const TSharedPtr<const FCEGameData> D = WeakData.Pin();
		FString Path = TEXT("scripts/") + Name.ToString().Replace(TEXT(":"), TEXT("/")).ToLower() + TEXT(".pex");
		FString Why;
		return D && D->GetVfs().ReadFile(Path, Out, Why);
	});
	VM->OnLog = [](const FString& Message)
	{
		if (CVarScriptLog.GetValueOnGameThread())
		{
			UE_LOG(LogCEWorld, Log, TEXT("Papyrus: %s"), *Message);
		}
	};
	VM->RegisterCoreNatives();
	// Players: PlayerRef read in a script another player set going is that player (see ActingPlayer).
	VM->SetContextAlias([this]() -> TSharedPtr<FScriptGameObject> { const TSharedPtr<FScriptGameObject>* Found = Objects.Find(PlayerReference()); return Found ? *Found : nullptr; },
		[this](uint64 Context) -> TSharedPtr<FScriptGameObject> { return Context > 1 ? GetObject(PlayerReferenceFor(uint32(Context))).ToSharedPtr() : nullptr; },
		[this](const FScriptGameObject& Object) -> uint64 { const FFormKey* Form = ObjectForms.Find(Object.HostId); return Form ? PlayerIdOf(*Form) : 0; });
	if (!State) State = MakeShared<FCEScriptState>();
	State->Data = Data;
	State->PushLeveledAdded();
	RegisterGameNatives();
	RegisterLooksMenuNatives();
	RegisterHighHeelsNatives();
	RegisterBakaPasNatives();
	RegisterGachaNatives();
	RegisterSafNatives();
	RegisterF4seFormNatives();
	RegisterApiNatives();
	RegisterNafNatives();
	RegisterFormNatives();
	RegisterQuestNatives();
	RegisterStoryNatives();
	RegisterReferenceNatives();
	RegisterCombatNatives();
	RegisterSoundNatives();
	RegisterSceneNatives();
	RegisterPlayerNatives();
	RegisterMoreNatives();
	RegisterQuestFlowNatives();
	RegisterLibraryNatives();
	RegisterExtraNatives();
	RegisterModMenuNatives();
	RegisterMagicNatives();
	// What the core classes declare native and nothing implements: each returns its type's default when called, which
	// silently breaks whatever script relies on it (Quest.SetCurrentStageID once did, for every quest stage).
	for (const TCHAR* Class : { TEXT("Quest"), TEXT("Scene"), TEXT("ReferenceAlias"), TEXT("RefCollectionAlias"), TEXT("ObjectReference"), TEXT("Actor"), TEXT("Game"), TEXT("Debug"), TEXT("Utility") })
	{
		const TArray<FName> Missing = VM->UnimplementedNatives(Class);
		if (Missing.IsEmpty()) continue;
		FString List;
		for (FName N : Missing) List += (List.IsEmpty() ? TEXT("") : TEXT(", ")) + N.ToString();
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: %d %s natives not implemented: %s"), Missing.Num(), Class, *List);
	}
	// What this build implements, for the mod check before a game data load (FCEModCheck) to read.
	FFileHelper::SaveStringToFile(FString::Join(VM->ImplementedNativeNames(), TEXT("\n")), *FCEModCheck::ImplementedNativesFile());
	return true;
}

FName UCEScriptSubsystem::NativeClassOf(const FFormKey& Form) const
{
	UCEWorldSubsystem* World = GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	const FFormDatabase::FLocation* Where = Data ? Data->GetDatabase().Find(Form) : nullptr;
	if (IsPlayerReference(Form)) return TEXT("Actor");
	if (const FFormKey* Base = State ? State->Created.Find(Form) : nullptr)
	{
		const FFormDatabase::FLocation* BaseWhere = Data ? Data->GetDatabase().Find(*Base) : nullptr;
		return BaseWhere && (BaseWhere->Type == ScTag("NPC_") || BaseWhere->Type == ScTag("LVLN")) ? FName(TEXT("Actor")) : FName(TEXT("ObjectReference"));
	}
	// Default objects: F4SE's DefaultObject script when it's there (its Get / Set), else plain forms.
	if (Where && Where->Type == ScTag("DFOB") && VM && VM->GetClass(TEXT("DefaultObject"))) return TEXT("DefaultObject");
	if (const FName* Class = Where ? NativeClasses().Find(Where->Type) : nullptr) return *Class;
	return TEXT("Form");
}

namespace
{
	bool IsPlacedReferenceType(uint32 Type)
	{
		return Type == ScTag("REFR") || Type == ScTag("ACHR") || Type == ScTag("PGRE") || Type == ScTag("PMIS") || Type == ScTag("PARW")
			|| Type == ScTag("PBAR") || Type == ScTag("PBEA") || Type == ScTag("PCON") || Type == ScTag("PFLA") || Type == ScTag("PHZD");
	}
}

TSharedRef<FScriptGameObject> UCEScriptSubsystem::GetObject(const FFormKey& Form)
{
	if (TSharedPtr<FScriptGameObject>* Found = Objects.Find(Form))
	{
		// (One from a save made before its record type had a script class: it has one now.)
		if ((*Found)->NativeClass == TEXT("Form")) (*Found)->NativeClass = NativeClassOf(Form);
		return Found->ToSharedRef();
	}
	TSharedRef<FScriptGameObject> Obj = MakeShared<FScriptGameObject>();
	Obj->HostId = NextHostId++;
	Obj->NativeClass = NativeClassOf(Form);
	Objects.Add(Form, Obj);
	ObjectForms.Add(Obj->HostId, Form);
	// A placed reference has its scripts (its base's and its own) from the start, loaded or not, as in the game: a
	// script that gets hold of one (Game.GetFormFromFile, a property, an alias) can cast it to them.
	if (VM && !Bound.Contains(Form) && Obj->NativeClass != TEXT("Form") && IsPlacedReferenceType(FormType(Form))) BindReference(Form);
	return Obj;
}

FFormKey UCEScriptSubsystem::FormOf(const TSharedPtr<FScriptInstance>& Instance) const
{
	const TSharedPtr<FScriptGameObject> Owner = Instance ? Instance->Owner.Pin() : nullptr;
	const FFormKey* Form = Owner ? ObjectForms.Find(Owner->HostId) : nullptr;
	return Form ? *Form : FFormKey();
}

FScriptValue UCEScriptSubsystem::ToValue(const FScriptPropertyValue& V, FName Type)
{
	using EPropType = FScriptPropertyValue::EType;
	switch (V.Type)
	{
	case EPropType::Object:
		if (V.Form.IsNull()) return FScriptValue();
		// A quest alias (Form is the quest).
		if (V.Alias >= 0 && State)
		{
			BindForm(V.Form);
			return FScriptValue::MakeObject(VM->InstanceAs(AliasObject(V.Form, V.Alias), Type.IsNone() ? FName(TEXT("Alias")) : Type));
		}
		if (V.Alias >= 0) return FScriptValue();
		{
			FScriptValue Out = FormValue(V.Form, Type);
			if (Out.IsNone())
			{
				// (A property naming a form that gives nothing: the mod's type mismatch or missing plugin, as in the game,
				// or an engine gap; once per form, for the mod audit.)
				static TSet<FFormKey> Told;
				if (!Told.Contains(V.Form))
				{
					Told.Add(V.Form);
					UE_LOG(LogCEWorld, Log, TEXT("Scripts: property form %s (as %s) gives None"), *V.Form.ToString(), *Type.ToString());
				}
			}
			return Out;
		}
	case EPropType::String: return FScriptValue::MakeString(V.String);
	case EPropType::Int: return FScriptValue::MakeInt(V.Int);
	case EPropType::Float: return FScriptValue::MakeFloat(V.Float);
	case EPropType::Bool: return FScriptValue::MakeBool(V.Bool);
	default: break;
	}
	if (V.Type == EPropType::Struct)
	{
		// A struct property (Script#Struct): a new struct with the record's members set over the script's defaults.
		FScriptValue St = VM ? VM->NewStruct(Type) : FScriptValue();
		if (!St.Struct || !St.Struct->Def) return FScriptValue();
		for (const FScriptProperty& M : V.Members)
		{
			const int32* Index = St.Struct->Def->MemberIndex.Find(FName(*M.Name));
			if (!Index || (M.Flags & 0x3) == 0x3) continue;
			const FName MemberType = St.Struct->Def->Pex->Members[*Index].Type;
			St.Struct->Members[*Index] = VM->ConvertTo(ToValue(M.Value, MemberType), MemberType);
		}
		return St;
	}
	if (FScriptPropertyValue::IsArray(V.Type) && V.Type != EPropType::VariableArray)
	{
		TSharedPtr<CEScript::FScriptArray> Array = MakeShared<CEScript::FScriptArray>();
		const FString TypeString = Type.ToString();
		Array->ElementType = TypeString.EndsWith(TEXT("[]")) ? FName(*TypeString.LeftChop(2)) : NAME_None;
		for (const FScriptPropertyValue& E : V.Elements) Array->Items.Add(ToValue(E, Array->ElementType));
		return FScriptValue::MakeArray(Array);
	}
	return FScriptValue(); // structs and Var values: not yet
}

void UCEScriptSubsystem::BindReference(const FFormKey& Reference)
{
	if (Bound.Contains(Reference)) return;
	UCEWorldSubsystem* World = GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	FRecordData Ref;
	if (!Data->GetDatabase().Read(Reference, Ref, Error)) return;
	Bound.Add(Reference);
	// The base object's scripts, then the reference's: a reference entry with the same name changes that script's
	// properties (or removes it); others are added.
	FScriptData BaseScripts, RefScripts;
	const FFormKey Base = Ref.GetFormKey(ScTag("NAME"));
	FRecordData BaseRecord;
	if (!Base.IsNull() && Data->GetDatabase().Read(Base, BaseRecord, Error)) CEData::DecodeScripts(BaseRecord, BaseScripts);
	CEData::DecodeScripts(Ref, RefScripts);
	TArray<FScriptAttachment> Scripts = BaseScripts.Scripts;
	for (const FScriptAttachment& R : RefScripts.Scripts)
	{
		FScriptAttachment* Existing = Scripts.FindByPredicate([&](const FScriptAttachment& S) { return S.ScriptName.Equals(R.ScriptName, ESearchCase::IgnoreCase); });
		if (!Existing) { Scripts.Add(R); continue; }
		for (const FScriptProperty& P : R.Properties)
		{
			FScriptProperty* Same = Existing->Properties.FindByPredicate([&](const FScriptProperty& Q) { return Q.Name.Equals(P.Name, ESearchCase::IgnoreCase); });
			if (Same) *Same = P; else Existing->Properties.Add(P);
		}
		Existing->Flags = R.Flags;
	}
	if (Scripts.IsEmpty()) return;
	if (CVarScriptLogBind.GetValueOnGameThread())
	{
		FString List;
		for (const FScriptAttachment& S : Scripts) List += (List.IsEmpty() ? TEXT("") : TEXT(", ")) + S.ScriptName + (S.IsRemoved() ? TEXT(" (removed)") : TEXT(""));
		UE_LOG(LogCEWorld, Log, TEXT("Scripts on %s (base %s): %s"), *Reference.ToString(), *Base.ToString(), *List);
	}
	const TSharedRef<FScriptGameObject> Obj = GetObject(Reference);
	for (const FScriptAttachment& S : Scripts)
	{
		if (S.IsRemoved()) continue;
		const TSharedPtr<FScriptInstance> Instance = VM->Attach(Obj, FName(*S.ScriptName));
		if (!Instance) continue;
		for (const FScriptProperty& P : S.Properties)
		{
			if (P.Flags == 3) continue; // removed: the script's default
			const FName Name(*P.Name);
			FName Type = NAME_None;
			for (const FScriptClass* C = Instance->Class; C && Type.IsNone(); C = C->Parent)
			{
				if (const FScriptClass::FProperty* Prop = C->Properties.Find(Name)) Type = Prop->Pex->Type;
			}
			VM->SetPropertyInitial(Instance, Name, ToValue(P.Value, Type));
		}
	}
}

void UCEScriptSubsystem::OnCellLoaded(ACECellActor* Cell)
{
	if (!Cell || !EnsureVM()) return;
	UCEWorldSubsystem* World = GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return;
	const double Start = FPlatformTime::Seconds();
	TArray<FFormKey>& Scripted = CellScripted.FindOrAdd(Cell);
	Scripted.Reset();
	int32 NumTriggers = 0;
	TArray<FFormKey> References(Data->GetDatabase().GetCellReferences(Cell->GetCell()));
	References.Append(Cell->GetPersistentReferences());
	if (State) State->LoadedCells.Add(Cell->GetCell(), References);
	NotifyPclEvent(EPclEvent::CellAttach, Cell->GetCell(), FFormKey(), FFormKey(), 1);
	// Garden of Eden: OnCellAttachDetachEvent(cell id, post attach, post detach, pre attach, pre detach).
	SendGoEEvent(TEXT("CellAttachDetach"), TEXT("OnCellAttachDetachEvent"), { CEScript::FScriptValue::MakeInt(FullFormIdOf(FormValue(Cell->GetCell(), TEXT("Cell")))),
		CEScript::FScriptValue::MakeBool(true), CEScript::FScriptValue::MakeBool(false), CEScript::FScriptValue::MakeBool(false), CEScript::FScriptValue::MakeBool(false) });
	for (const FFormKey& Ref : References)
	{
		BindReference(Ref);
		{
			FRecordData Record;
			FPlacedReference Placed;
			if (Data->GetDatabase().Read(Ref, Record, Error) && CEData::DecodeReference(Record, Placed))
			{
				for (const FFormKey& Parent : Placed.ActivateParents) ActivateChildren.FindOrAdd(Parent).AddUnique(Ref);
				if (!Placed.EnableParent.IsNull()) EnableChildren.FindOrAdd(Placed.EnableParent).AddUnique(Ref);
			}
		}
		if (const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Ref); Obj && (*Obj)->Scripts.Num())
		{
			Scripted.Add(Ref);
			// A scripted box primitive is a trigger volume.
			FRecordData Record;
			FPlacedReference Placed;
			// (Disabled ones too: a script may enable them; their events wait until it does.)
			// (A script moved it elsewhere: there instead; within this cell: where it put it.)
			const bool bMovedAway = (MovedCells.Contains(Ref) || MovedWorlds.Contains(Ref)) && CurrentCellOf(Ref) != Cell->GetCell();
			if (!bMovedAway && Data->GetDatabase().Read(Ref, Record, Error) && CEData::DecodeReference(Record, Placed) && Placed.PrimitiveType == 1
				&& !Placed.bDeleted)
			{
				const FPlacement* Moved = State ? State->Moved.Find(Ref) : nullptr;
				Cell->AddTriggerVolume(Ref, Moved ? *Moved : Placed.Placement, Placed.PrimitiveExtents);
				++NumTriggers;
			}
			// OnLoad is the reference's 3D loading: a disabled one hears it when a script enables it (SetEnabled).
			if (!IsDisabled(Ref) || !CVarOnLoadWhenEnabled.GetValueOnGameThread()) SendRefEvent(Ref, TEXT("OnLoad"));
			SendRefEvent(Ref, TEXT("OnCellLoad"));
		}
		else if (CVarOnLoadWhenEnabled.GetValueOnGameThread() && State && State->Quests && !State->Quests->AliasesHolding(Ref).IsEmpty() && !IsDisabled(Ref))
		{
			// Only its aliases' scripts listen (Vault 111's klaxon lights start spinning from their alias's OnLoad).
			SendRefEvent(Ref, TEXT("OnLoad"));
		}
	}
	// Triggers a script moved here from another cell (a start mod's markers at the chosen start).
	if (State)
	{
		TArray<FFormKey> Arrived;
		for (const TMap<FFormKey, FFormKey>* Map : { &MovedCells, &MovedWorlds })
		{
			for (const TPair<FFormKey, FFormKey>& Moved : *Map)
			{
				if (!References.Contains(Moved.Key) && CurrentCellOf(Moved.Key) == Cell->GetCell()) Arrived.AddUnique(Moved.Key);
			}
		}
		for (const FFormKey& Ref : Arrived)
		{
			const FPlacement* At = State->Moved.Find(Ref);
			const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Ref);
			if (!At || !Obj || !(*Obj)->Scripts.Num()) continue;
			MoveTriggerIfAny(Ref, *At);
			++NumTriggers;
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: cell %s has %d scripted references, %d trigger volumes (bound in %.1f ms)"), *Cell->GetCell().ToString(), Scripted.Num(), NumTriggers,
		(FPlatformTime::Seconds() - Start) * 1000.0);
}

bool UCEScriptSubsystem::GetMovedActors(TArray<FFormKey>& Out, int32& Count, bool bAnyway) const
{
	const int32 Num = State ? State->Moved.Num() : 0;
	if (Num == Count && !bAnyway) return false;
	Count = Num;
	Out.Reset();
	if (!State) return true;
	for (const TPair<FFormKey, FPlacement>& Moved : State->Moved)
	{
		if (FormType(Moved.Key) == CEData::MakeTag("ACHR") && !IsPlayerReference(Moved.Key)) Out.Add(Moved.Key);
	}
	return true;
}

namespace
{
	/** The trigger box of a model (mesh space, game units; see CEScriptTrigger::BoxOfModel), cached by model path. */
	bool ModelTriggerBox(const FCEGameData& Data, const FString& Model, FVector3f& OutCenter, FVector3f& OutHalf)
	{
		if (Model.IsEmpty()) return false;
		struct FKnown { bool bHas = false; FVector3f Center = FVector3f::ZeroVector, Half = FVector3f::ZeroVector; };
		static TMap<FString, FKnown> Known; // (game thread only)
		const FString Key = Model.ToLower();
		FKnown* Found = Known.Find(Key);
		if (!Found)
		{
			FKnown K;
			TArray64<uint8> Bytes;
			FNifMesh Nif;
			FString Error;
			if (Data.GetVfs().ReadFile(CEData::MeshDataPath(Model), Bytes, Error) && CEData::ReadNif(Bytes, Nif, Error))
			{
				K.bHas = CEScriptTrigger::BoxOfModel(Nif, K.Center, K.Half);
			}
			Found = &Known.Add(Key, K);
		}
		if (!Found->bHas) return false;
		OutCenter = Found->Center;
		OutHalf = Found->Half;
		return true;
	}
}

void UCEScriptSubsystem::MoveTriggerIfAny(const FFormKey& Reference, const FPlacement& To)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	FRecordData Record;
	FPlacedReference Placed;
	FString Error;
	FVector3f Extents;
	FPlacement Box = To;
	if (const FFormKey* CreatedBase = State ? State->Created.Find(Reference) : nullptr)
	{
		// Made by a script (PlaceAtMe of a collider activator that follows a creature about): a trigger when its scripts
		// listen for one. The game's is the model's trigger-layer collision: a box round that (else the base's bounds).
		bool bListens = false;
		if (const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Reference))
		{
			for (const TSharedPtr<FScriptInstance>& I : (*Obj)->Scripts)
			{
				// Its own handler (not the empty event every ObjectReference declares).
				for (const TCHAR* Event : { TEXT("OnTriggerEnter"), TEXT("OnTriggerLeave") })
				{
					const CEScript::FScriptFunction* F = I && I->Class ? I->Class->FindFunction(Event, I->State) : nullptr;
					const FName Owner = F && F->Class ? F->Class->Name : NAME_None;
					bListens |= F && !F->IsNative() && Owner != TEXT("ObjectReference") && Owner != TEXT("Actor") && Owner != TEXT("ScriptObject") && Owner != TEXT("Form");
				}
			}
		}
		FRecordData Base;
		if (!bListens || !Data || !Data->GetDatabase().Read(*CreatedBase, Base, Error)) return;
		const float Scale = To.Scale > 0.f ? To.Scale : 1.f;
		FVector3f Center, Half;
		if (ModelTriggerBox(*Data, Base.GetString(CEData::MakeTag("MODL")), Center, Half))
		{
			Box = CEScriptTrigger::PlacementOfBox(To, Center);
			Extents = FVector3f(FMath::Max(1.f, Half.X * Scale), FMath::Max(1.f, Half.Y * Scale), FMath::Max(1.f, Half.Z * Scale));
		}
		else
		{
			int16 B[6] = {};
			for (int32 i = 0; i < 6; ++i) Base.Read(CEData::MakeTag("OBND"), i * 2, B[i]);
			Box = CEScriptTrigger::PlacementOfBox(To, FVector3f((B[0] + B[3]) * 0.5f, (B[1] + B[4]) * 0.5f, (B[2] + B[5]) * 0.5f));
			Extents = FVector3f(FMath::Max(20.f, (B[3] - B[0]) * 0.5f * Scale), FMath::Max(20.f, (B[4] - B[1]) * 0.5f * Scale), FMath::Max(20.f, (B[5] - B[2]) * 0.5f * Scale));
		}
	}
	else
	{
		if (!Data || !Data->GetDatabase().Read(Reference, Record, Error) || !CEData::DecodeReference(Record, Placed) || Placed.PrimitiveType != 1) return;
		BindReference(Reference);
		Extents = Placed.PrimitiveExtents;
	}
	// Any loaded cell holds the box (it's placed in world space): the nearest, so it goes when that part unloads.
	ACECellActor* Best = nullptr;
	double BestDist = TNumericLimits<double>::Max();
	const FVector At = ToUnrealAt(Reference, To.Position);
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (It->GetAreaSlot() != CEWorld::AreaSlotAt(At)) continue; // (another area)
		const double D = FVector::DistSquared(It->GetActorLocation() + It->GetOrigin(), At);
		if (!Best || D < BestDist) { Best = *It; BestDist = D; }
	}
	if (!Best) return;
	Best->MoveTriggerVolume(Reference, Box, Extents);
	// (A trigger that follows its owner about moves every few seconds: its size once.)
	static TSet<FFormKey> Sized;
	bool bSizedBefore = false;
	Sized.Add(Reference, &bSizedBefore);
	if (bSizedBefore)
	{
		UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: trigger %s moved to %s"), *Reference.ToString(), *To.Position.ToString());
	}
	else
	{
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: trigger %s moved to %s, box centre %s, half extents %s game units"), *Reference.ToString(), *To.Position.ToString(),
			*Box.Position.ToString(), *Extents.ToString());
	}
}

void UCEScriptSubsystem::OnCellUnloaded(ACECellActor* Cell)
{
	if (State && Cell) State->LoadedCells.Remove(Cell->GetCell());
	if (Cell) NotifyPclEvent(EPclEvent::CellAttach, Cell->GetCell(), FFormKey(), FFormKey(), 0);
	if (Cell)
	{
		SendGoEEvent(TEXT("CellAttachDetach"), TEXT("OnCellAttachDetachEvent"), { CEScript::FScriptValue::MakeInt(FullFormIdOf(FormValue(Cell->GetCell(), TEXT("Cell")))),
			CEScript::FScriptValue::MakeBool(false), CEScript::FScriptValue::MakeBool(true), CEScript::FScriptValue::MakeBool(false), CEScript::FScriptValue::MakeBool(false) });
	}
	TArray<FFormKey> Scripted;
	if (!VM || !CellScripted.RemoveAndCopyValue(Cell, Scripted)) return;
	for (const FFormKey& Ref : Scripted)
	{
		SendRefEvent(Ref, TEXT("OnUnload"));
	}
}

bool UCEScriptSubsystem::HasScripts(const FFormKey& Reference) const
{
	const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Reference);
	return Obj && (*Obj)->Scripts.Num() > 0;
}

void UCEScriptSubsystem::OnActivated(const FFormKey& Reference, const FFormKey& ActivatedBy)
{
	NotifyPclEvent(EPclEvent::Activate, Reference, ActivatedBy);
	if (!EnsureVM()) return;
	if (!bGameQuestsStarted) { HeldEvents.Add([this, Reference, ActivatedBy] { OnActivated(Reference, ActivatedBy); }); return; }
	LastActivatedBy.Add(Reference, { ActivatedBy, Clock });
	// Perk activate choices marked "run immediately" (flag 1): no prompt, run as well as the default activation (Beast
	// Master's tamed creatures fill their recruit scene's alias this way before they're talked to).
	if (ActivationDepth == 0)
	{
		for (const FPerkActivateChoice& Choice : GetPerkActivateChoices(ActivatedBy, Reference))
		{
			if ((Choice.Flags & 1) && !(Choice.Flags & 2)) RunPerkActivateChoice(ActivatedBy, Reference, Choice.Perk, Choice.EntryId);
		}
	}
	// Its scripts, its aliases' scripts and remote listeners.
	SendRefEvent(Reference, TEXT("OnActivate"), { FScriptValue::MakeObject(VM->InstanceAs(GetObject(ActivatedBy), TEXT("ObjectReference"))) });
	// Garden of Eden's OnActivateGlobal(akActivatedRef, akActionRef), for scripts registered for anyone's or this one's.
	SendGoEEvent(TEXT("ActivateGlobal"), TEXT("OnActivateGlobal"), { FormValue(Reference, TEXT("ObjectReference")), FormValue(ActivatedBy, TEXT("ObjectReference")) }, ActivatedBy);
	// Activate parents: what this one works activates too (bounded: data can make loops).
	if (const TArray<FFormKey>* Children = ActivateChildren.Find(Reference); Children && ActivationDepth < 8)
	{
		++ActivationDepth;
		for (const FFormKey& Child : TArray<FFormKey>(*Children))
		{
			if (IsDisabled(Child)) continue;
			UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s activates %s (activate parent)"), *Reference.ToString(), *Child.ToString());
			if (!(Objects.Contains(Child) && HasScripts(Child) && IsActivationBlocked(Child))) DefaultActivate(Child);
			OnActivated(Child, ActivatedBy);
		}
		--ActivationDepth;
	}
}

void UCEScriptSubsystem::OnOpenChanged(const FFormKey& Reference, bool bOpen)
{
	NotifyPclEvent(EPclEvent::OpenClose, Reference, FFormKey(), FFormKey(), bOpen ? 1 : 0);
	if (Reference.IsNull()) return;
	PendingOpenEvents.Emplace(Reference, bOpen);
}

void UCEScriptSubsystem::SendOpenEvents()
{
	if (PendingOpenEvents.IsEmpty() || !bGameQuestsStarted || !EnsureVM()) return;
	TArray<TPair<FFormKey, bool>> Pending = MoveTemp(PendingOpenEvents);
	for (const TPair<FFormKey, bool>& P : Pending)
	{
		// Who opened it: whoever activated it just now (the player at the door), else nobody (a script's SetOpen).
		FFormKey By;
		if (const TPair<FFormKey, double>* Last = LastActivatedBy.Find(P.Key); Last && Clock - Last->Value < 1.0) By = Last->Key;
		SendRefEvent(P.Key, P.Value ? TEXT("OnOpen") : TEXT("OnClose"), { FScriptValue::MakeObject(By.IsNull() ? nullptr : VM->InstanceAs(GetObject(By), TEXT("ObjectReference"))) });
	}
	if (LastActivatedBy.Num() > 256) LastActivatedBy.Reset();
}

bool UCEScriptSubsystem::TerminalConditionsHold(TConstArrayView<FCondition> Conditions, const FFormKey& Reference)
{
	return Conditions.IsEmpty() || !EnsureVM() || ScriptConditions(Conditions, Reference, FFormKey(), true);
}

void UCEScriptSubsystem::OnTerminalItem(const FFormKey& Terminal, int32 ItemId, const FFormKey& Reference)
{
	if (!EnsureVM()) return;
	FRecordData R;
	FScriptData Scripts;
	if (!ReadRecord(Terminal, R) || !CEData::DecodeScripts(R, Scripts)) return;
	BindForm(Terminal);
	const FScriptValue Ref = FScriptValue::MakeObject(VM->InstanceAs(GetObject(Reference), TEXT("ObjectReference")));
	for (const FScriptFragment& F : Scripts.Fragments)
	{
		if (F.Index != ItemId) continue;
		const FString Script = F.ScriptName.IsEmpty() ? Scripts.FragmentScript.ScriptName : F.ScriptName;
		UE_LOG(LogCEWorld, Log, TEXT("Terminal %s item %d: %s.%s"), *Terminal.ToString(), ItemId, *Script, *F.Function);
		if (const TSharedPtr<FScriptInstance> I = VM->InstanceAs(GetObject(Terminal), FName(*Script))) VM->Call(I, FName(*F.Function), { Ref });
	}
	VM->SendEvent(GetObject(Terminal), TEXT("OnMenuItemRun"), { FScriptValue::MakeInt(ItemId), Ref });
}

void UCEScriptSubsystem::OnTriggerEnter(const FFormKey& Trigger, const FFormKey& Actor)
{
	NotifyPclEvent(EPclEvent::Trigger, Trigger, Actor, FFormKey(), 1);
	NoteTriggerOccupant(Trigger, Actor, true);
	if (!EnsureVM() || IsDisabled(Trigger)) return;
	if (!bGameQuestsStarted) { HeldEvents.Add([this, Trigger, Actor] { OnTriggerEnter(Trigger, Actor); }); return; }
	if (UE_LOG_ACTIVE(LogCEWorld, Log))
	{
		FString Names;
		if (const TSharedPtr<FScriptGameObject>* Obj = Objects.Find(Trigger))
		{
			for (const TSharedPtr<FScriptInstance>& S : (*Obj)->Scripts) Names += (Names.IsEmpty() ? TEXT("") : TEXT(", ")) + (S->Class ? S->Class->Name.ToString() : FString(TEXT("?")));
		}
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s enters trigger %s (%s)"), *Actor.ToString(), *Trigger.ToString(), Names.IsEmpty() ? TEXT("no scripts") : *Names);
		if (CVarScriptLogBind.GetValueOnGameThread()) for (const FString& Line : DescribeScripts(Trigger)) UE_LOG(LogCEWorld, Log, TEXT("Scripts:   %s"), *Line);
	}
	SendRefEvent(Trigger, TEXT("OnTriggerEnter"), { FScriptValue::MakeObject(VM->InstanceAs(GetObject(Actor), TEXT("ObjectReference"))) });
}

void UCEScriptSubsystem::OnTriggerLeave(const FFormKey& Trigger, const FFormKey& Actor)
{
	NotifyPclEvent(EPclEvent::Trigger, Trigger, Actor, FFormKey(), 0);
	NoteTriggerOccupant(Trigger, Actor, false);
	if (!VM || IsDisabled(Trigger)) return;
	if (!bGameQuestsStarted) { HeldEvents.Add([this, Trigger, Actor] { OnTriggerLeave(Trigger, Actor); }); return; }
	SendRefEvent(Trigger, TEXT("OnTriggerLeave"), { FScriptValue::MakeObject(VM->InstanceAs(GetObject(Actor), TEXT("ObjectReference"))) });
}

bool UCEScriptSubsystem::WantsAnimationEvents(const FFormKey& Reference) const
{
	for (const FAnimationWait& W : AnimationWaits)
	{
		if (W.Reference == Reference) return true;
	}
	for (const TPair<TPair<FFormKey, FString>, TArray<TWeakPtr<FScriptInstance>>>& L : AnimationListeners)
	{
		if (L.Key.Key == Reference && L.Value.Num()) return true;
	}
	return false;
}

void UCEScriptSubsystem::OnAnimationEvent(const FFormKey& Reference, const FString& Event)
{
	NotifyPclEvent(EPclEvent::Animation, Reference, FFormKey(), FFormKey(), 0, 0, Event);
	if (!VM) return;
	const FString Lower = Event.ToLower();
	for (int32 i = AnimationWaits.Num() - 1; i >= 0; --i)
	{
		if (AnimationWaits[i].Reference == Reference && AnimationWaits[i].Event == Lower)
		{
			const uint64 Stack = AnimationWaits[i].StackId;
			AnimationWaits.RemoveAt(i);
			VM->Resume(Stack, FScriptValue::MakeBool(true));
		}
	}
	if (TArray<TWeakPtr<FScriptInstance>>* Listeners = AnimationListeners.Find({ Reference, Lower }))
	{
		const TSharedPtr<FScriptInstance> Source = VM->InstanceAs(GetObject(Reference), TEXT("ObjectReference"));
		for (const TWeakPtr<FScriptInstance>& Weak : *Listeners)
		{
			if (const TSharedPtr<FScriptInstance> Listener = Weak.Pin())
			{
				VM->Call(Listener, TEXT("OnAnimationEvent"), { FScriptValue::MakeObject(Source), FScriptValue::MakeString(Event) });
			}
		}
	}
}

void UCEScriptSubsystem::OnAnimationFinished(const FFormKey& Reference, const FString& Sequence)
{
	if (!VM) return;
	// Waits whose event never came (the NIF has no such text key): the animation is over, carry on.
	for (int32 i = AnimationWaits.Num() - 1; i >= 0; --i)
	{
		if (AnimationWaits[i].Reference == Reference)
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: %s finished %s without event '%s'"), *Reference.ToString(), *Sequence, *AnimationWaits[i].Event);
			const uint64 Stack = AnimationWaits[i].StackId;
			AnimationWaits.RemoveAt(i);
			VM->Resume(Stack, FScriptValue::MakeBool(true));
		}
	}
}

bool UCEScriptSubsystem::PlayAnimationOn(const FFormKey& Reference, const FString& Name, bool bLogMissing)
{
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (It->HasAnimated(Reference))
		{
			if (It->PlayAnimation(Reference, Name)) return true;
			if (bLogMissing) UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s has no animation '%s'"), *Reference.ToString(), *Name);
			return false;
		}
	}
	// Placed by a script (or built): drawn by the workshop.
	if (UCEWorkshopSubsystem* Workshop = GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr; Workshop && Workshop->HasAnimated(Reference))
	{
		if (Workshop->PlayAnimation(Reference, Name)) return true;
		if (bLogMissing) UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s has no animation '%s'"), *Reference.ToString(), *Name);
	}
	return false;
}

void UCEScriptSubsystem::NoteEnableChildren(const ACECellActor& Cell)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data) return;
	FString Error;
	TArray<FFormKey> References(Data->GetDatabase().GetCellReferences(Cell.GetCell()));
	References.Append(Cell.GetPersistentReferences());
	for (const FFormKey& Ref : References)
	{
		FRecordData Record;
		FPlacedReference Placed;
		if (Data->GetDatabase().Read(Ref, Record, Error) && CEData::DecodeReference(Record, Placed) && !Placed.EnableParent.IsNull())
		{
			EnableChildren.FindOrAdd(Placed.EnableParent).AddUnique(Ref);
		}
	}
}

void UCEScriptSubsystem::ApplyHostAnimations(ACECellActor& Cell) const
{
	const double Now = HostClock ? HostClock() : 0.0;
	for (const TPair<FFormKey, FHostAnimation>& A : HostAnimations)
	{
		// The host's doors are posed as they were left by the game state's doors (opened or shut since by a player).
		if (Cell.GetNetMode() != NM_Client && (A.Value.Sequence.Equals(TEXT("Open"), ESearchCase::IgnoreCase) || A.Value.Sequence.Equals(TEXT("Close"), ESearchCase::IgnoreCase))) continue;
		if (Cell.HasAnimated(A.Key)) Cell.PlayAnimation(A.Key, A.Value.Sequence, float(FMath::Max(Now - A.Value.Start, 0.0)) + KINDA_SMALL_NUMBER);
	}
}

ACECellActor* UCEScriptSubsystem::FindCellActor(const FFormKey& Reference) const
{
	for (TActorIterator<ACECellActor> It(GetWorld()); It; ++It)
	{
		if (It->IsDoorOpen(Reference).IsSet()) return *It;
	}
	return nullptr;
}

bool UCEScriptSubsystem::DefaultActivate(const FFormKey& Reference, bool bByPlayer)
{
	// A container: its menu, for the player.
	if (bByPlayer && OpenContainerForPlayer && FormType(ReferenceBase(Reference)) == ScTag("CONT"))
	{
		return OpenContainerForPlayer(Reference, ReferenceBase(Reference));
	}
	ACECellActor* Cell = FindCellActor(Reference);
	FFormKey TeleportDoor;
	FPlacement Arrival;
	if (!Cell)
	{
		// A load door somewhere not loaded (Start Me Up's stage 770 moves the player to Vault 111, then has them go
		// through its door to the memory, in one go): through it, from its record.
		FString Error;
		UCEWorldSubsystem* Worlds = GetWorld() && GetWorld()->GetGameInstance() ? GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		const TSharedPtr<const FCEGameData> Data = Worlds ? Worlds->GetGameData(Error) : nullptr;
		FRecordData Record;
		FPlacedReference Placed;
		if (bByPlayer && TravelThrough && Data && Data->GetDatabase().Read(Reference, Record, Error) && CEData::DecodeReference(Record, Placed) && Placed.bHasTeleport)
		{
			TravelThrough(Reference, Placed.TeleportDoor, Placed.TeleportPlacement);
			return true;
		}
		return false;
	}
	if (Cell->GetDoorTeleport(Reference, TeleportDoor, Arrival))
	{
		if (!bByPlayer || !TravelThrough) return false;
		TravelThrough(Reference, TeleportDoor, Arrival);
		return true;
	}
	const TOptional<bool> Open = Cell->IsDoorOpen(Reference);
	return Cell->SetDoorOpen(Reference, !Open.Get(false), true);
}

void UCEScriptSubsystem::Flush()
{
	// Only what's ready now: skipping waits by moving the clock would spin a mod's wait-and-retry loop (Stop, Wait 0.03,
	// Start) thousands of times in one frame.
	if (VM) VM->RunReady(200000);
}

void UCEScriptSubsystem::TickProfile()
{
	FScriptProfileWindow& W = ProfileWindow;
	if (W.SeenRequest != GScriptProfileRequests)
	{
		W.SeenRequest = GScriptProfileRequests;
		const float Seconds = CVarScriptProfile.GetValueOnGameThread();
		if (W.bOn) ReportProfile(); // a new request ends the window running
		if (Seconds > 0.f)
		{
			W = FScriptProfileWindow{ true, W.SeenRequest, double(Seconds), FPlatformTime::Seconds() };
			if (VM) VM->SetProfiling(true);
			UE_LOG(LogCEWorld, Log, TEXT("Scripts profile: measuring for %.0f s"), Seconds);
		}
		return;
	}
	if (!W.bOn) return;
	// (Without a VM, scripts off or not started, the window still runs out and reports what it has.)
	if (VM && !VM->IsProfiling())
	{
		// A new VM (a save was loaded): measure on it for the rest of the window.
		VM->SetProfiling(true);
		UE_LOG(LogCEWorld, Log, TEXT("Scripts profile: window restarted after a load (%.0f s left)"), FMath::Max(0.0, W.Seconds - (FPlatformTime::Seconds() - W.StartedAt)));
	}
	// (The frame before this one's game thread time; summed over the window it's the game thread's time in it.)
	W.GameThreadMs += FPlatformTime::ToMilliseconds(GGameThreadTime);
	++W.Frames;
	if (FPlatformTime::Seconds() - W.StartedAt >= W.Seconds) ReportProfile();
}

void UCEScriptSubsystem::ReportProfile(bool bLoad)
{
	FScriptProfileWindow& W = ProfileWindow;
	if (!W.bOn) return;
	W.bOn = false;
	TArray<FScriptVM::FProfileEntry> Scripts, Natives;
	int64 Instructions = 0;
	if (VM)
	{
		VM->TakeProfile(Scripts, Natives, Instructions);
		VM->SetProfiling(false);
	}
	const double Wall = FPlatformTime::Seconds() - W.StartedAt;
	ON_SCOPE_EXIT
	{
		if (!bLoad) return;
		// Goes on after the load for the time it had left, counted from zero (TickProfile turns the new VM's profiling on).
		const FScriptProfileWindow Was = W;
		W = FScriptProfileWindow{ true, Was.SeenRequest, FMath::Max(1.0, Was.Seconds - Wall), FPlatformTime::Seconds() };
	};
	if (bLoad) UE_LOG(LogCEWorld, Log, TEXT("Scripts profile: a save is loading; what was measured until now:"));
	const double GameMs = FMath::Max(W.GameThreadMs, 0.001);
	double ScriptMs = 0.0, NativeMs = 0.0;
	for (const FScriptVM::FProfileEntry& E : Scripts) ScriptMs += E.Ms;
	for (const FScriptVM::FProfileEntry& E : Natives) NativeMs += E.Ms;
	const double ScriptTicksMs = W.VMTickMs + W.OtherTickMs;
	UE_LOG(LogCEWorld, Log, TEXT("Scripts profile: %.1f s, %d frames, game thread %.0f ms (%.1f ms a frame); script ticks %.0f ms = %.1f%% of the game thread ")
		TEXT("(VM %.0f ms: script functions %.0f, natives %.0f; other script ticks %.0f ms); %lld instructions (%.0f a frame)"),
		Wall, W.Frames, W.GameThreadMs, W.GameThreadMs / FMath::Max(W.Frames, 1), ScriptTicksMs, 100.0 * ScriptTicksMs / GameMs,
		W.VMTickMs, ScriptMs, NativeMs, W.OtherTickMs, Instructions, double(Instructions) / FMath::Max(W.Frames, 1));
	auto Top = [&](const TCHAR* What, const TArray<FScriptVM::FProfileEntry>& List)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Scripts profile: top %s by self time (of %d): ms, %% of game thread, calls, us a call, ms a frame"), What, List.Num());
		for (int32 i = 0; i < List.Num() && i < 25; ++i)
		{
			const FScriptVM::FProfileEntry& E = List[i];
			UE_LOG(LogCEWorld, Log, TEXT("Scripts profile: %2d. %9.1f ms %5.1f%% %10lld calls %9.2f us %7.3f ms/frame  %s"), i + 1, E.Ms, 100.0 * E.Ms / GameMs,
				E.Calls, E.Calls ? 1000.0 * E.Ms / double(E.Calls) : 0.0, E.Ms / FMath::Max(W.Frames, 1), *E.Name);
		}
	};
	Top(TEXT("natives"), Natives);
	Top(TEXT("script functions"), Scripts);
}

void UCEScriptSubsystem::Deinitialize()
{
	// Loading a save (or any travel) makes a new world and a new script subsystem, which doesn't take an old window over:
	// report what this one measured rather than lose it.
	if (ProfileWindow.bOn)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Scripts profile: the world is closing (a save loading?); what was measured until now (set ce.Scripts.Profile again to measure after it):"));
		ReportProfile();
	}
	Super::Deinitialize();
}

void UCEScriptSubsystem::Tick(float DeltaTime)
{
	TickProfile();
	if (!VM || !CVarScripts.GetValueOnGameThread()) return;
	const bool bProfiling = ProfileWindow.bOn;
	const uint64 TickStart = bProfiling ? FPlatformTime::Cycles64() : 0;
	ON_SCOPE_EXIT
	{
		if (bProfiling) ProfileWindow.OtherTickMs += FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - TickStart);
	};
	VM->SetTraceFilter(CVarScriptTrace.GetValueOnGameThread());
	VM->SetOpTraceFilter(CVarScriptOpTrace.GetValueOnGameThread());
	// After a load, scripts wait (their clock too) until the player is back in the world, as the game's loading screen
	// holds them: a saved timer firing before that saw the player nowhere (Settlement Tidy Bot took the prewar morning
	// for over and stopped MQ101).
	// Start game enabled quests that never ran (a plugin added since the save, a required alias that found nothing then),
	// once, under the loading screen: their first alias searches build the world's indexes (seconds in a big load order).
	if (bStartQuestsAfterLoad)
	{
		bStartQuestsAfterLoad = false;
		StartGameEnabledQuests(true);
	}
	if (bPlayerLoadGamePending && (!bPlayerCharacterRestored || !State || State->LoadedCells.IsEmpty()) && (LoadHoldSeconds += DeltaTime) < 30.f)
	{
		return;
	}
	Clock += DeltaTime;
	if (QuestSweep) TickQuestSweep();
	// Game time runs at the game's default timescale (20) until the world clock drives it.
	VM->SetGameHours(VM->GetGameHours() + DeltaTime * 20.0 / 3600.0);
	if (!bGameQuestsStarted)
	{
		StartGameQuests();
		TArray<TFunction<void()>> Held = MoveTemp(HeldEvents);
		for (TFunction<void()>& Event : Held) Event();
	}
	if (bPlayerLoadGamePending && (bPlayerCharacterRestored || Clock - PlayerLoadGameSince > 30.0 || LoadHoldSeconds >= 30.f))
	{
		bPlayerLoadGamePending = false;
		if (LoadHoldSeconds > 0.f) UE_LOG(LogCEWorld, Log, TEXT("Scripts: held %.1f s after the load until the player was in the world"), LoadHoldSeconds);
		LoadHoldSeconds = 0.f;
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: OnPlayerLoadGame (%.1f s after the load)"), Clock - PlayerLoadGameSince);
		SendRefEvent(PlayerReference(), TEXT("OnPlayerLoadGame"));
	}
	if (!bPlayerLoadGamePending) TickPlayerLocation();
	// Papyrus Common Library's runners, once the game (new or loaded) has settled for a moment.
	if (bPclStartupPending && bGameQuestsStarted && !bPlayerLoadGamePending && (PclStartupWait += DeltaTime) > 2.f) RunPclStartup();
	for (int32 i = AnimationWaits.Num() - 1; i >= 0; --i)
	{
		if (AnimationWaits[i].Deadline > 0.0 && Clock > AnimationWaits[i].Deadline)
		{
			UE_LOG(LogCEWorld, Log, TEXT("Scripts: no '%s' from %s in time; waiting stops"), *AnimationWaits[i].Event, *AnimationWaits[i].Reference.ToString());
			const uint64 Stack = AnimationWaits[i].StackId;
			AnimationWaits.RemoveAt(i);
			VM->Resume(Stack, FScriptValue::MakeBool(false));
		}
	}
	const uint64 VMStart = bProfiling ? FPlatformTime::Cycles64() : 0;
	VM->Tick(Clock, FMath::Max(1000, CVarScriptBudget.GetValueOnGameThread()));
	if (bProfiling)
	{
		// (Counted apart from the rest of the tick: the scope exit adds the whole tick, less this, to OtherTickMs.)
		const double VMMs = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - VMStart);
		ProfileWindow.VMTickMs += VMMs;
		ProfileWindow.OtherTickMs -= VMMs;
	}
	TickObjectGraphs(DeltaTime);
	SendOpenEvents();
	TickPlayerNatives();
	TickMoreNatives(DeltaTime);
	TickPclEvents();
	TickMagic(DeltaTime);
	TickLines();
	TickScenes();
	TickNaf();
}

void UCEScriptSubsystem::RegisterGameNatives()
{
	FScriptVM& V = *VM;
	using SV = FScriptValue;
	const FName Game(TEXT("Game")), Form(TEXT("Form")), Ref(TEXT("ObjectReference"));
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };

	// FadeOutGame(abFadingOut, abBlackFade, afSecsBeforeFade, afFadeDuration, abStayFaded): every player's view.
	V.RegisterNative(Game, TEXT("FadeOutGame"), [this](FNativeCall& C)
	{
		const bool bOut = C.Args.Num() > 0 && C.Args[0].AsBool();
		const float Delay = C.Args.Num() > 2 ? C.Args[2].AsFloat() : 0.f;
		const float Duration = FMath::Max(0.01f, C.Args.Num() > 3 ? C.Args[3].AsFloat() : 1.f);
		const bool bStay = C.Args.Num() > 4 && C.Args[4].AsBool();
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: FadeOutGame(%s, delay %.1f s, %.1f s%s)"), bOut ? TEXT("out") : TEXT("in"), Delay, Duration, bStay ? TEXT(", stays") : TEXT(""));
		auto Fade = [World = GetWorld(), bOut, Duration, bStay]()
		{
			if (!World) return;
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				APlayerCameraManager* Camera = It->IsValid() ? (*It)->PlayerCameraManager : nullptr;
				if (!Camera) continue;
				if (bOut) Camera->StartCameraFade(0.f, 1.f, Duration, FLinearColor::Black, false, true);
				else Camera->StartCameraFade(1.f, 0.f, Duration, FLinearColor::Black, false, false);
			}
			if (bOut && !bStay)
			{
				FTimerHandle Back;
				World->GetTimerManager().SetTimer(Back, FTimerDelegate::CreateWeakLambda(World, [World, Duration]()
				{
					for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
					{
						if (APlayerCameraManager* Camera = It->IsValid() ? (*It)->PlayerCameraManager : nullptr) Camera->StartCameraFade(1.f, 0.f, Duration, FLinearColor::Black);
					}
				}), Duration, false);
			}
		};
		if (Delay > 0.f && GetWorld())
		{
			FTimerHandle Wait;
			GetWorld()->GetTimerManager().SetTimer(Wait, FTimerDelegate::CreateWeakLambda(this, Fade), Delay, false);
		}
		else
		{
			Fade();
		}
	});
	V.RegisterNative(Game, TEXT("GetPlayer"), [this](FNativeCall& C) { C.Result = SV::MakeObject(VM->InstanceAs(GetObject(ActingPlayer()), TEXT("Actor"))); });
	V.RegisterNative(Form, TEXT("GetFormID"), [Self](FNativeCall& C) { C.Result = SV::MakeInt(int32(Self(C).LocalId)); /* Fallout4.esm forms (load index 0) match the game; other plugins need their load index */ });

	// Activation and doors.
	V.RegisterNative(Ref, TEXT("Activate"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		const bool bDefaultOnly = C.Args.Num() > 1 && C.Args[1].AsBool();
		const FFormKey Activator = FormOf(C.Args.Num() ? C.Args[0].Object : nullptr);
		// An actor activating furniture sits in it (MQ101 puts the player in the cryopod so). Default processing only
		// goes past a block (Start Me Up blocks the memory's pod, then activates it so for the player).
		const bool bBlocked = Blocked.Contains(Me) && !bDefaultOnly;
		if (!bBlocked && !Activator.IsNull() && UseFurniture && FormType(ReferenceBase(Me)) == ScTag("FURN"))
		{
			if (!GetUpFrom || !GetUpFrom(Activator, Me)) UseFurniture(Activator, Me, false);
		}
		else if (!bBlocked) DefaultActivate(Me, Activator.IsNull() || IsPlayerReference(Activator));
		if (!bDefaultOnly) OnActivated(Me, FormOf(C.Args.Num() ? C.Args[0].Object : nullptr));
		C.Result = SV::MakeBool(true);
	});
	// Straight into furniture, no walking there (the Kellogg memory's spouse and the player's double in their pods).
	V.RegisterNative(TEXT("Actor"), TEXT("SnapIntoInteraction"), [this, Self](FNativeCall& C)
	{
		const FFormKey Target = FormOf(C.Args.Num() ? C.Args[0].Object : nullptr);
		const bool bIn = !Target.IsNull() && UseFurniture && UseFurniture(Self(C), Target, true);
		if (!bIn && !Target.IsNull() && UseFurniture)
		{
			// Moved there by the script a moment ago (a cell still loading): in it once it and the furniture are there.
			PendingSnaps.RemoveAll([&](const FPendingSnap& P) { return P.Actor == Self(C); });
			PendingSnaps.Add({ Self(C), Target });
		}
		C.Result = SV::MakeBool(bIn);
	});
	V.RegisterNative(Ref, TEXT("BlockActivation"), [this, Self](FNativeCall& C)
	{
		BlockActivation(Self(C), C.Args.Num() == 0 || C.Args[0].AsBool(), C.Args.Num() > 1 && C.Args[1].AsBool());
	});
	V.RegisterNative(Ref, TEXT("IsActivationBlocked"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(Blocked.Contains(Self(C))); });
	V.RegisterNative(Ref, TEXT("SetOpen"), [this, Self](FNativeCall& C)
	{
		if (ACECellActor* Cell = FindCellActor(Self(C))) Cell->SetDoorOpen(Self(C), C.Args.Num() == 0 || C.Args[0].AsBool(), true);
	});
	// 0 none, 1 open, 2 opening, 3 closed, 4 closing (we report the end state).
	V.RegisterNative(Ref, TEXT("GetOpenState"), [this, Self](FNativeCall& C)
	{
		const ACECellActor* Cell = FindCellActor(Self(C));
		const TOptional<bool> Open = Cell ? Cell->IsDoorOpen(Self(C)) : TOptional<bool>();
		C.Result = SV::MakeInt(!Open.IsSet() ? 0 : Open.GetValue() ? 1 : 3);
	});
	V.RegisterNative(Ref, TEXT("Is3DLoaded"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		bool bLoaded = false;
		for (const TPair<TObjectKey<ACECellActor>, TArray<FFormKey>>& P : CellScripted) bLoaded |= P.Value.Contains(Me);
		// Actors with a body drawn (the player too: placed by no cell, they were never "loaded" here, and scripts that
		// check first gave up on them: AAF Turn The Light On's lamp at the player's scene).
		FVector3f Unused;
		if (!bLoaded && ActorVector && !Me.IsNull()) bLoaded = ActorVector(Me, TEXT("OnGround"), Unused);
		// Built in a settlement or placed by a script, drawn near a player (a machine checks before it starts).
		if (const UCEWorkshopSubsystem* Ws = !bLoaded && GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr) bLoaded = Ws->IsItemLoaded(Me);
		C.Result = SV::MakeBool(bLoaded);
	});
	// Enable / disable: tracked (scripts read it back); hiding the object isn't wired to the renderer yet.
	V.RegisterNative(Ref, TEXT("Enable"), [this, Self](FNativeCall& C) { SetEnabled(Self(C), true); });
	V.RegisterNative(Ref, TEXT("Disable"), [this, Self](FNativeCall& C) { SetEnabled(Self(C), false); });
	// (A reference in a container is out of the world but not disabled.)
	V.RegisterNative(Ref, TEXT("IsDisabled"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(IsDisabled(Self(C)) && !State->InContainer.Contains(Self(C))); });
	V.RegisterNative(Ref, TEXT("IsEnabled"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(!IsDisabled(Self(C)) || State->InContainer.Contains(Self(C))); });

	// Animation (NIF sequences by name; behaviour graph events with the same name as a sequence).
	// A character's (or furniture in use's) behaviour graph takes it as an event; anything else plays its NIF sequence.
	auto Play = [this](const FFormKey& Ref, const FString& Name)
	{
		// Furniture in use: its user's graphs and its own both take it (they run in step).
		const bool bCharacter = PlayGraphEvent && PlayGraphEvent(Ref, Name);
		if (bCharacter)
		{
			SendObjectGraphEvent(Ref, Name);
			return true;
		}
		// An object with its own graph: the graph decides what plays (its states' sequences); the NIF sequence of that
		// name directly only if the graph didn't move to one.
		if (PlayOnObjectGraph(Ref, Name))
		{
			UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: PlayAnimation %s on %s: its graph, now %s"), *Name, *Ref.ToString(), *ObjectGraph(Ref)->GetActiveAnimation());
			return true;
		}
		const bool bGraph = HasObjectGraph(Ref);
		// Taken by a graph that plays Havok clips (baby Shaun's moods): no NIF sequence to look for.
		const bool bKnown = bGraph && ObjectGraph(Ref)->KnowsEvent(FName(*Name));
		if (bKnown && !ObjectGraph(Ref)->GetActiveAnimation().StartsWith(TEXT("nif:"))) return true;
		// An event the graph lists but no state takes from where it is (the TV's IndianHeadBeep, EndOfTheWorldEnd):
		// nothing changes, as in the game; a sequence of that name still plays if the model has one.
		const bool bPlayed = PlayAnimationOn(Ref, Name, !bKnown);
		if (!bPlayed) UE_LOG(LogCEWorld, Log, TEXT("Scripts: PlayAnimation %s on %s: %s"), *Name, *Ref.ToString(),
			bGraph ? *FString::Printf(TEXT("its graph doesn't take it (in %s)"), *ObjectGraph(Ref)->GetActiveAnimation()) : TEXT("no graph, no sequence of that name played"));
		return bPlayed || bGraph;
	};
	V.RegisterNative(Ref, TEXT("PlayAnimation"), [Self, Play](FNativeCall& C)
	{
		C.Result = SV::MakeBool(C.Args.Num() && Play(Self(C), C.Args[0].AsString()));
	});
	V.RegisterNative(Ref, TEXT("PlayGamebryoAnimation"), [this, Self](FNativeCall& C)
	{
		C.Result = SV::MakeBool(C.Args.Num() && PlayAnimationOn(Self(C), C.Args[0].AsString()));
	});
	V.RegisterNative(Ref, TEXT("PlayAnimationAndWait"), [this, Self, Play](FNativeCall& C)
	{
		if (C.Args.Num() < 2 || !Play(Self(C), C.Args[0].AsString()))
		{
			C.Result = SV::MakeBool(false);
			return;
		}
		AnimationWaits.Add({ Self(C), C.Args[1].AsString().ToLower(), C.StackId });
		C.bPending = true;
	});
	// WaitForAnimationEvent: an event from whatever it's playing now; given up on after 10 s (an event that never
	// comes would otherwise hold the script for good).
	V.RegisterNative(Ref, TEXT("WaitForAnimationEvent"), [this, Self](FNativeCall& C)
	{
		if (!C.Args.Num()) { C.Result = SV::MakeBool(false); return; }
		ObjectGraph(Self(C));
		AnimationWaits.Add({ Self(C), C.Args[0].AsString().ToLower(), C.StackId, Clock + 10.0 });
		C.bPending = true;
	});
	V.RegisterNative(TEXT("ScriptObject"), TEXT("RegisterForAnimationEvent"), [this](FNativeCall& C)
	{
		if (C.Args.Num() < 2 || !C.Args[0].Object) { C.Result = SV::MakeBool(false); return; }
		AnimationListeners.FindOrAdd({ FormOf(C.Args[0].Object), C.Args[1].AsString().ToLower() }).AddUnique(C.Self);
		ObjectGraph(FormOf(C.Args[0].Object)); // an object's events come from its graph, if it has one
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(TEXT("ScriptObject"), TEXT("UnregisterForAnimationEvent"), [this](FNativeCall& C)
	{
		if (C.Args.Num() < 2 || !C.Args[0].Object) return;
		if (TArray<TWeakPtr<FScriptInstance>>* L = AnimationListeners.Find({ FormOf(C.Args[0].Object), C.Args[1].AsString().ToLower() }))
		{
			L->RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
		}
	});
	// Behaviour graph variables: into the reference's graph (a character's, on every machine; an object's, here), and
	// kept (saved) for scripts to read back. Reading gives the graph's value as it is now, as the game's does.
	for (const uint8 TypeIndex : { uint8(0), uint8(1), uint8(2) })
	{
		const TCHAR* Type = TypeIndex == 0 ? TEXT("Float") : TypeIndex == 1 ? TEXT("Int") : TEXT("Bool");
		auto Typed = [TypeIndex](double Value)
		{
			return TypeIndex == 0 ? SV::MakeFloat(float(Value)) : TypeIndex == 1 ? SV::MakeInt(FMath::RoundToInt(Value)) : SV::MakeBool(Value != 0.0);
		};
		V.RegisterNative(Ref, FName(FString(TEXT("SetAnimationVariable")) + Type), [this, Self, TypeIndex, Typed](FNativeCall& C)
		{
			if (C.Args.Num() < 2) return;
			const FFormKey Me = Self(C);
			const FName Name(*C.Args[0].AsString());
			const float Value = TypeIndex == 0 ? C.Args[1].AsFloat() : TypeIndex == 1 ? float(C.Args[1].AsInt()) : (C.Args[1].AsBool() ? 1.f : 0.f);
			AnimationVariables.Add({ Me, Name }, Typed(Value)); // (by the setter's type: a load gives it back to the graph as that)
			if (SetActorGraphVariable && SetActorGraphVariable(Me, Name, TypeIndex, Value)) return;
			if (FCEBehaviorRuntime* Graph = ObjectGraph(Me))
			{
				if (TypeIndex == 0) Graph->SetFloat(Name, Value);
				else if (TypeIndex == 1) Graph->SetInt(Name, int32(Value));
				else Graph->SetBool(Name, Value != 0.f);
			}
		});
		V.RegisterNative(Ref, FName(FString(TEXT("GetAnimationVariable")) + Type), [this, Self, Typed](FNativeCall& C)
		{
			if (C.Args.IsEmpty()) { C.Result = Typed(0.0); return; }
			const FFormKey Me = Self(C);
			const FName Name(*C.Args[0].AsString());
			if (const TOptional<float> Live = GetActorGraphVariable ? GetActorGraphVariable(Me, Name) : TOptional<float>()) { C.Result = Typed(*Live); return; }
			if (const TSharedPtr<FCEBehaviorRuntime>* Graph = ObjectGraphs.Find(Me); Graph && Graph->IsValid() && (*Graph)->Has(Name)) { C.Result = Typed((*Graph)->Get(Name)); return; }
			const SV* Found = AnimationVariables.Find({ Me, Name });
			C.Result = Typed(Found ? (Found->Type == SV::EType::Float ? double(Found->AsFloat()) : Found->Type == SV::EType::Bool ? (Found->AsBool() ? 1.0 : 0.0) : double(Found->AsInt())) : 0.0);
		});
	}
	V.RegisterNative(Ref, TEXT("WaitFor3DLoad"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	// Teleports: our MoveTo loads where it goes itself (behind the loading screen), so the far side is always "ready".
	// Scripts poll this before moving the player (a trap's "while !IsTeleportAreaLoaded() Wait(0.1)"): false held them
	// faded to black for ever.
	V.RegisterNative(Ref, TEXT("PreloadTargetArea"), [](FNativeCall&) {});
	V.RegisterNative(Ref, TEXT("IsTeleportAreaLoaded"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });

	// From the reference's record.
	auto ReadRef = [this](const FFormKey& Form, FRecordData& Out)
	{
		UCEWorldSubsystem* World = GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		return Data && Data->GetDatabase().Read(Form, Out, Error);
	};
	V.RegisterNative(Ref, TEXT("GetBaseObject"), [this, Self, ReadRef](FNativeCall& C)
	{
		FRecordData R;
		const FFormKey Base = ReadRef(Self(C), R) ? R.GetFormKey(ScTag("NAME")) : FFormKey();
		C.Result = Base.IsNull() ? SV() : SV::MakeObject(VM->InstanceAs(GetObject(Base), TEXT("Form")));
	});
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		static const TCHAR* Names[3] = { TEXT("GetPositionX"), TEXT("GetPositionY"), TEXT("GetPositionZ") };
		V.RegisterNative(Ref, Names[Axis], [Self, ReadRef, Axis](FNativeCall& C)
		{
			FRecordData R;
			float Value = 0.f;
			if (ReadRef(Self(C), R)) R.Read(ScTag("DATA"), Axis * 4, Value);
			C.Result = SV::MakeFloat(Value);
		});
	}
	// Linked references (LNKR: keyword, reference pairs); no keyword = the unkeyworded link.
	V.RegisterNative(Ref, TEXT("GetLinkedRef"), [this, Self, ReadRef](FNativeCall& C)
	{
		FRecordData R;
		C.Result = SV();
		if (!ReadRef(Self(C), R)) return;
		const FFormKey Keyword = C.Args.Num() ? FormOf(C.Args[0].Object) : FFormKey();
		// FO4 references keep them in XLKR (LNKR elsewhere).
		const uint32 LinkTag = R.Count(ScTag("XLKR")) > 0 ? ScTag("XLKR") : ScTag("LNKR");
		for (int32 i = 0; i < R.Count(LinkTag); ++i)
		{
			const TConstArrayView<uint8> B = R.Get(LinkTag, i);
			if (B.Num() < 8) continue;
			uint32 K = 0, Target = 0;
			FMemory::Memcpy(&K, B.GetData(), 4);
			FMemory::Memcpy(&Target, B.GetData() + 4, 4);
			const FFormKey LinkKeyword = K ? R.ResolveFormId(K) : FFormKey();
			if (LinkKeyword == Keyword && Target)
			{
				C.Result = SV::MakeObject(VM->InstanceAs(GetObject(R.ResolveFormId(Target)), TEXT("ObjectReference")));
				return;
			}
		}
	});
}

FString UCEScriptSubsystem::SurveyNatives(const FString& Path)
{
	if (!EnsureVM()) return TEXT("scripts aren't running (no game data, or ce.Scripts 0)");
	UCEWorldSubsystem* World = GetWorld()->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>();
	FString Error;
	const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
	if (!Data) return Error;
	const double Begin = FPlatformTime::Seconds();
	const TArray<FString> Paths = Data->GetVfs().FindPaths(TEXT("scripts/"), TEXT(".pex"));
	TArray<TUniquePtr<CEScript::FPexFile>> Files;
	Files.SetNum(Paths.Num());
	ParallelFor(Paths.Num(), [&](int32 i)
	{
		TArray64<uint8> Bytes;
		FString E;
		TUniquePtr<CEScript::FPexFile> File = MakeUnique<CEScript::FPexFile>();
		if (Data->GetVfs().ReadFile(Paths[i], Bytes, E) && Bytes.Num() < MAX_int32
			&& CEScript::ParsePex(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), *File, E))
		{
			Files[i] = MoveTemp(File);
		}
	});
	TArray<const CEScript::FPexFile*> Parsed;
	for (const TUniquePtr<CEScript::FPexFile>& F : Files) if (F) Parsed.Add(F.Get());
	const CEScript::FScriptNativeSurvey Survey = CEScript::FScriptNativeSurvey::Build(Parsed,
		[this](FName Class, FName Function) { return VM->HasNative(Class, Function); });
	const FString Report = Survey.Report();
	FFileHelper::SaveStringToFile(Report, *Path);
	FString Summary;
	Report.Split(TEXT("\n\n"), &Summary, nullptr);
	return FString::Printf(TEXT("%s\n(%d of %d files parsed in %.1f s; report in %s)"), *Summary, Parsed.Num(), Paths.Num(),
		FPlatformTime::Seconds() - Begin, *Path);
}

FString UCEScriptSubsystem::DescribeMissingNatives() const
{
	if (!VM) return TEXT("scripts aren't running");
	TArray<TPair<FName, int32>> Missing = VM->GetMissingNatives().Array();
	Missing.Sort([](const TPair<FName, int32>& A, const TPair<FName, int32>& B) { return A.Value > B.Value; });
	FString Out = FString::Printf(TEXT("%d natives implemented; %d called without one:"), VM->NumNatives(), Missing.Num());
	for (const TPair<FName, int32>& M : Missing) Out += FString::Printf(TEXT("\n%8d  %s"), M.Value, *M.Key.ToString());
	return Out;
}

void UCEScriptSubsystem::SendGoEEvent(FName Event, FName Handler, const TArray<CEScript::FScriptValue>& Args, const FFormKey& Subject)
{
	const TSet<FName>* Scripts = State ? State->GoEEventScripts.Find(Event) : nullptr;
	if (!Scripts || Scripts->IsEmpty() || !EnsureVM()) return;
	for (const FName& Script : TArray<FName>(Scripts->Array()))
	{
		// Registered for one actor or reference only (RefFlags "GoE <event> <script>": those it's for).
		if (const TSet<FFormKey>* Only = State->RefFlags.Find(FName(*FString::Printf(TEXT("GoE %s %s"), *Event.ToString(), *Script.ToString())));
			Only && !Only->IsEmpty() && !Only->Contains(Subject))
		{
			continue;
		}
		const CEScript::FScriptClass* Class = VM->GetClass(Script);
		if (!Class || !Class->FindFunction(Handler, NAME_None)) continue;
		UE_LOG(LogCEWorld, Verbose, TEXT("Garden of Eden event %s: %s.%s"), *Event.ToString(), *Script.ToString(), *Handler.ToString());
		VM->Call(nullptr, Handler, Args, Script);
	}
}

void UCEScriptSubsystem::NotifyPerkPointsGained(int32 Points)
{
	NotifyPclEvent(EPclEvent::PerkPoints, FFormKey(), FFormKey(), FFormKey(), Points);
	SendGoEEvent(TEXT("PerkPointIncrease"), TEXT("OnPerkPointIncrease"), { CEScript::FScriptValue::MakeInt(Points) });
}

void UCEScriptSubsystem::NotifyPipboyLight(bool bOn)
{
	NotifyPclEvent(EPclEvent::PipBoyLight, FFormKey(), FFormKey(), FFormKey(), bOn ? 1 : 0);
	SendGoEEvent(TEXT("PipboyLight"), TEXT("OnPipBoyLightChange"), { CEScript::FScriptValue::MakeBool(bOn) });
}

static TAutoConsoleVariable<bool> CVarLocationChange(TEXT("ce.Scripts.LocationChange"), true, TEXT("The player's scripts, aliases and listeners get OnLocationChange when the player's location changes."));

void UCEScriptSubsystem::TickPlayerLocation()
{
	if (!CVarLocationChange.GetValueOnGameThread() || Clock < NextLocationCheck || !State || State->LoadedCells.IsEmpty()) return;
	NextLocationCheck = Clock + 0.5;
	const FFormKey Now = ReferenceLocation(PlayerReference());
	// (The first look after a start or a load only takes note: the game sends no change for where a load puts you.)
	if (!bPlayerLocationKnown || Now == LastPlayerLocation)
	{
		LastPlayerLocation = Now;
		bPlayerLocationKnown = true;
		return;
	}
	const FFormKey Old = LastPlayerLocation;
	LastPlayerLocation = Now;
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: OnLocationChange %s -> %s"), *Old.ToString(), *Now.ToString());
	SendRefEvent(PlayerReference(), TEXT("OnLocationChange"), { FormValue(Old, TEXT("Location")), FormValue(Now, TEXT("Location")) });
	NotifyPclEvent(EPclEvent::Location, PlayerReference(), Old, Now);
}

void UCEScriptSubsystem::GetAnimationVariables(const FFormKey& Reference, TArray<TTuple<FName, uint8, float>>& Out) const
{
	using SV = CEScript::FScriptValue;
	for (const TPair<TPair<FFormKey, FName>, SV>& V : AnimationVariables)
	{
		if (V.Key.Key != Reference) continue;
		const SV& Value = V.Value;
		if (Value.Type == SV::EType::Float) Out.Emplace(V.Key.Value, uint8(0), Value.AsFloat());
		else if (Value.Type == SV::EType::Bool) Out.Emplace(V.Key.Value, uint8(2), Value.AsBool() ? 1.f : 0.f);
		else Out.Emplace(V.Key.Value, uint8(1), float(Value.AsInt()));
	}
}

FFormKey UCEScriptSubsystem::GetScriptRace(const FFormKey& Actor) const
{
	const TMap<FFormKey, FFormKey>* Set = State.IsValid() ? State->RefForms.Find(TEXT("Race")) : nullptr;
	const FFormKey* Race = Set ? Set->Find(Actor) : nullptr;
	return Race ? *Race : FFormKey();
}

void UCEScriptSubsystem::SetScriptRace(const FFormKey& Actor, const FFormKey& Race)
{
	if (!State.IsValid()) return;
	TMap<FFormKey, FFormKey>& Set = State->RefForms.FindOrAdd(TEXT("Race"));
	if (Race.IsNull()) Set.Remove(Actor);
	else Set.Add(Actor, Race);
}
