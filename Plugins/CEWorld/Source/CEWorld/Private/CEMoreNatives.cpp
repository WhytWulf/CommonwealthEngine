// SPDX-License-Identifier: MIT
// Natives the mod audit found missing that are state, a question for the character, or an event: faction relations,
// actor flags, link chains, loaded cells, cleared locations, tracked stats, distance and teleport events.
#include "CEScriptState.h"
#include "CEWorld/CEDamage.h"
#include "CEWorld/CEAppearance.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEInputCodes.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;

	TSharedPtr<CEScript::FScriptArray> MakeTypedArray(FName Type)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		return A;
	}
}

FFormKey UCEScriptSubsystem::LinkedReference(const FFormKey& Reference, const FFormKey& Keyword)
{
	if (const FFormKey* Set = State ? State->Links.Find({ Reference, Keyword }) : nullptr) return *Set;
	FRecordData R;
	if (!ReadRecord(Reference, R)) return FFormKey();
	const uint32 LinkTag = R.Count(Tag("XLKR")) > 0 ? Tag("XLKR") : Tag("LNKR");
	for (int32 i = 0; i < R.Count(LinkTag); ++i)
	{
		uint32 K = 0, Target = 0;
		if (!R.Read(LinkTag, 0, K, i) || !R.Read(LinkTag, 4, Target, i)) continue;
		if ((K ? R.ResolveFormId(K) : FFormKey()) == Keyword && Target) return R.ResolveFormId(Target);
	}
	return FFormKey();
}

FFormKey UCEScriptSubsystem::CurrentCellOf(const FFormKey& Reference)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !State || Reference.IsNull()) return FFormKey();
	const FFormDatabase& Db = Data->GetDatabase();
	// Characters are where they stand now (the player has no placed record at all): the loaded interior they're in, or
	// the exterior cell under them.
	FPlacement At;
	const bool bCharacter = IsPlayerReference(Reference) || FormType(Reference) == Tag("ACHR") || FormType(ReferenceBase(Reference)) == Tag("NPC_");
	if (bCharacter && LocateCharacter && LocateCharacter(Reference, At))
	{
		FFormKey Interior, World;
		for (const TPair<FFormKey, TArray<FFormKey>>& Loaded : State->LoadedCells)
		{
			const FFormKey W = Db.GetCellWorld(Loaded.Key);
			if (W.IsNull()) Interior = Loaded.Key;
			else World = W;
		}
		if (!World.IsNull())
		{
			const FIntPoint Grid(FMath::FloorToInt(At.Position.X / 4096.f), FMath::FloorToInt(At.Position.Y / 4096.f));
			const FFormKey Cell = Db.FindExteriorCell(World, Grid);
			if (!Cell.IsNull()) return Cell;
		}
		if (!Interior.IsNull()) return Interior;
	}
	// Moved by a script (MoveTo): where it went, not where its record puts it.
	if (const FFormKey* Interior = MovedCells.Find(Reference)) return *Interior;
	if (const FFormKey* World = MovedWorlds.Find(Reference))
	{
		const FPlacement* Moved = State->Moved.Find(Reference);
		const FFormKey Cell = Moved ? Db.FindExteriorCell(*World, FIntPoint(FMath::FloorToInt(Moved->Position.X / 4096.f), FMath::FloorToInt(Moved->Position.Y / 4096.f))) : FFormKey();
		if (!Cell.IsNull()) return Cell;
	}
	// Made by a script or built: the space it was noted in (a worldspace: the cell under it there), else a built
	// thing's workbench's (built before spaces were noted) - so what a machine places is in the machine's cell.
	{
		FFormKey Space;
		if (const FFormKey* In = State->PlacedIn.Find(Reference)) Space = *In;
		else if (const FFormKey* Bench = State->WorkshopPlaced.Find(Reference); Bench && !Bench->IsNull())
		{
			const FFormKey BenchCell = Db.GetReferenceCell(*Bench);
			const FFormKey BenchWorld = BenchCell.IsNull() ? FFormKey() : Db.GetCellWorld(BenchCell);
			Space = BenchWorld.IsNull() ? BenchCell : BenchWorld;
		}
		if (!Space.IsNull())
		{
			if (FormType(Space) != Tag("WRLD")) return Space;
			if (const FPlacement* Moved = State->Moved.Find(Reference))
			{
				const FFormKey Cell = Db.FindExteriorCell(Space, FIntPoint(FMath::FloorToInt(Moved->Position.X / 4096.f), FMath::FloorToInt(Moved->Position.Y / 4096.f)));
				if (!Cell.IsNull()) return Cell;
			}
		}
	}
	const FFormKey* Created = State->CreatedAt.Find(Reference);
	return Db.GetReferenceCell(Created ? *Created : Reference);
}

bool UCEScriptSubsystem::ChangeHeadPartOf(FCEAppearance& Look, const FFormKey& Part, bool bRemove) const
{
	if (Part.IsNull()) return false;
	if (bRemove) return Look.HeadParts.Remove(FCEFormRef(Part)) > 0;
	if (Look.HeadParts.Contains(FCEFormRef(Part))) return false;
	FRecordData R;
	FHeadPartInfo Info;
	if (!ReadRecord(Part, R) || !CEData::DecodeHeadPart(R, Info)) return false;
	// One face, one hair...: the new part takes the place of the one of its kind (misc parts just add).
	if (Info.Type != EHeadPartType::Misc)
	{
		Look.HeadParts.RemoveAll([this, &Info](const FCEFormRef& Old)
		{
			FRecordData OR;
			FHeadPartInfo OldInfo;
			return ReadRecord(Old.ToKey(), OR) && CEData::DecodeHeadPart(OR, OldInfo) && OldInfo.Type == Info.Type;
		});
	}
	Look.HeadParts.Add(FCEFormRef(Part));
	return true;
}

bool UCEScriptSubsystem::ApplyScriptLook(const FFormKey& Reference, FCEAppearance& Look) const
{
	if (!State) return false;
	bool bChanged = false;
	if (const TArray<FFormKey>* Removed = State->HeadPartsRemoved.Find(Reference))
	{
		for (const FFormKey& Part : *Removed) bChanged |= ChangeHeadPartOf(Look, Part, true);
	}
	if (const TArray<FFormKey>* Added = State->HeadPartsAdded.Find(Reference))
	{
		for (const FFormKey& Part : *Added) bChanged |= ChangeHeadPartOf(Look, Part, false);
	}
	bChanged |= ApplyShownOutfit(Reference, Look);
	// Morphs scripts set before it was ever here.
	if (TMap<FString, float> Morphs; State->UnloadedMorphs.RemoveAndCopyValue(Reference, Morphs))
	{
		for (const TPair<FString, float>& M : Morphs)
		{
			FString Name, Keyword;
			if (!M.Key.Split(TEXT("\n"), &Name, &Keyword)) Name = M.Key;
			Look.SetBodyMorph(Name, M.Value, Keyword.IsEmpty() ? FCEFormRef() : FCEFormRef(CEData::ParseFormKey(Keyword)));
		}
		bChanged = true;
	}
	return bChanged;
}

FFormKey UCEScriptSubsystem::ScriptOutfitOf(const FFormKey& Reference) const
{
	const FFormKey* Outfit = State ? State->Outfits.Find(Reference) : nullptr;
	if (Outfit) return *Outfit;
	// Everyone of its base's (ActorBase.SetOutfit).
	const TMap<FFormKey, FFormKey>* ByBase = State ? State->RefForms.Find(TEXT("BaseOutfit")) : nullptr;
	if (!ByBase || ByBase->IsEmpty()) return FFormKey();
	const FFormKey* Made = State->Created.Find(Reference);
	const FFormKey* Given = ByBase->Find(Made ? *Made : ReferenceBase(Reference));
	return Given ? *Given : FFormKey();
}

FFormKey UCEScriptSubsystem::AnimFlavorOf(const FFormKey& Reference) const
{
	const FFormKey* Flavor = State ? State->AnimFlavors.Find(Reference) : nullptr;
	return Flavor ? *Flavor : FFormKey();
}

int32 UCEScriptSubsystem::GetFactionReactionOverride(const FFormKey& Faction, const FFormKey& Other) const
{
	const int32* Found = State ? State->FactionReactions.Find({ Faction, Other }) : nullptr;
	return Found ? *Found : -1;
}

void UCEScriptSubsystem::SendGameEvent(FName Registration, FName Event, const TArray<FScriptValue>& Args)
{
	TArray<TWeakPtr<FScriptInstance>>* Listeners = GameEventListeners.Find(Registration);
	if (!Listeners || !VM) return;
	Listeners->RemoveAll([](const TWeakPtr<FScriptInstance>& W) { return !W.IsValid(); });
	for (const TWeakPtr<FScriptInstance>& W : TArray<TWeakPtr<FScriptInstance>>(*Listeners))
	{
		if (const TSharedPtr<FScriptInstance> L = W.Pin()) VM->Call(L, Event, Args);
	}
}

void UCEScriptSubsystem::NotifyCameraState(int32 OldState, int32 NewState)
{
	SendGameEvent(TEXT("CameraState"), TEXT("OnPlayerCameraState"), { CEScript::FScriptValue::MakeInt(OldState), CEScript::FScriptValue::MakeInt(NewState) });
}

void UCEScriptSubsystem::NotifyPlayerTeleport()
{
	SendGameEvent(TEXT("PlayerTeleport"), TEXT("OnPlayerTeleport"), {});
}

void UCEScriptSubsystem::NotifyPlayerRest(bool bStart, bool bSleep, double Hours, bool bInterrupted, const FFormKey& Bed)
{
	if (!VM) return;
	// (Game time in days, as GetCurrentGameTime gives it.)
	const double Now = VM->GetGameHours() / 24.0;
	if (bStart)
	{
		if (bSleep) SendGameEvent(TEXT("PlayerSleep"), TEXT("OnPlayerSleepStart"), { SV::MakeFloat(float(Now)), SV::MakeFloat(float(Now + Hours / 24.0)), FormValue(Bed, TEXT("ObjectReference")) });
		else SendGameEvent(TEXT("PlayerWait"), TEXT("OnPlayerWaitStart"), { SV::MakeFloat(float(Now)), SV::MakeFloat(float(Now + Hours / 24.0)) });
		return;
	}
	VM->SetGameHours(VM->GetGameHours() + FMath::Max(Hours, 0.0));
	if (bSleep) SendGameEvent(TEXT("PlayerSleep"), TEXT("OnPlayerSleepStop"), { SV::MakeBool(bInterrupted), FormValue(Bed, TEXT("ObjectReference")) });
	else SendGameEvent(TEXT("PlayerWait"), TEXT("OnPlayerWaitStop"), { SV::MakeBool(bInterrupted) });
}

static TAutoConsoleVariable<bool> CVarLogKeys(TEXT("ce.Input.LogKeys"), false, TEXT("Log the keys scripts hear (codes as the game's)."));

void UCEScriptSubsystem::OnPlayerKey(int32 ScanCode, bool bDown)
{
	NotifyPclEvent(EPclEvent::Button, FFormKey(), FFormKey(), FFormKey(), ScanCode, bDown ? 1 : 0);
	if (CVarLogKeys.GetValueOnGameThread()) UE_LOG(LogCEWorld, Log, TEXT("Input: key %d %s%s"), ScanCode, bDown ? TEXT("down") : TEXT("up"), VM ? TEXT("") : TEXT(" (no scripts yet)"));
	if (!VM || ScanCode <= 0) return;
	const double Now = FPlatformTime::Seconds();
	float Held = 0.f;
	if (bDown) KeysDown.Add(ScanCode, Now);
	else if (const double* Since = KeysDown.Find(ScanCode)) { Held = float(Now - *Since); KeysDown.Remove(ScanCode); }
	auto Deliver = [this](TArray<TWeakPtr<FScriptInstance>>* Listeners, FName Event, const TArray<FScriptValue>& Args)
	{
		if (!Listeners) return;
		Listeners->RemoveAll([](const TWeakPtr<FScriptInstance>& W) { return !W.IsValid(); });
		for (const TWeakPtr<FScriptInstance>& W : TArray<TWeakPtr<FScriptInstance>>(*Listeners)) if (const TSharedPtr<FScriptInstance> L = W.Pin()) VM->Call(L, Event, Args);
	};
	Deliver(KeyListeners.Find(ScanCode), bDown ? TEXT("OnKeyDown") : TEXT("OnKeyUp"),
		bDown ? TArray<FScriptValue>{ SV::MakeInt(ScanCode) } : TArray<FScriptValue>{ SV::MakeInt(ScanCode), SV::MakeFloat(Held) });
	const FString Control = CEWorld::ControlOfKey(ScanCode);
	if (!Control.IsEmpty())
	{
		Deliver(ControlListeners.Find(Control.ToLower()), bDown ? TEXT("OnControlDown") : TEXT("OnControlUp"),
			bDown ? TArray<FScriptValue>{ SV::MakeString(Control) } : TArray<FScriptValue>{ SV::MakeString(Control), SV::MakeFloat(Held) });
	}
	McmHotkeyKey(ScanCode, bDown, Held);
}

void UCEScriptSubsystem::RegisterMoreNatives()
{
	FScriptVM& V = *VM;
	const FName Faction(TEXT("Faction")), Actor(TEXT("Actor")), Ref(TEXT("ObjectReference")), Cell(TEXT("Cell")), Location(TEXT("Location")),
		Game(TEXT("Game")), Script(TEXT("ScriptObject"));
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Int = [](const FNativeCall& C, int32 i, int32 Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Float = [](const FNativeCall& C, int32 i, float Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };

	// ---------------------------------------------------------------- faction relations (both ways, as the game sets them)
	// SetEnemy(akOther, abSelfIsNeutralToOther, abOtherIsNeutralToSelf); SetAlly(akOther, abSelfIsFriendToOther, abOtherIsFriendToSelf).
	V.RegisterNative(Faction, TEXT("SetEnemy"), [this, Self, Bool](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Other = ArgForm(C, 0);
		if (Me.IsNull() || Other.IsNull()) return;
		State->FactionReactions.Add({ Me, Other }, Bool(C, 1, false) ? 0 : 1);
		State->FactionReactions.Add({ Other, Me }, Bool(C, 2, false) ? 0 : 1);
	});
	V.RegisterNative(Faction, TEXT("SetAlly"), [this, Self, Bool](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Other = ArgForm(C, 0);
		if (Me.IsNull() || Other.IsNull()) return;
		State->FactionReactions.Add({ Me, Other }, Bool(C, 1, false) ? 3 : 2);
		State->FactionReactions.Add({ Other, Me }, Bool(C, 2, false) ? 3 : 2);
	});

	// ---------------------------------------------------------------- actor flags and questions for the character
	auto Flag = [this, Self, Bool](TSet<FFormKey> FCEScriptState::* Set)
	{
		return [this, Self, Bool, Set](FNativeCall& C) { if (Bool(C, 0, true)) (State.Get()->*Set).Add(Self(C)); else (State.Get()->*Set).Remove(Self(C)); };
	};
	auto Has = [this, Self](TSet<FFormKey> FCEScriptState::* Set) { return [this, Self, Set](FNativeCall& C) { C.Result = SV::MakeBool((State.Get()->*Set).Contains(Self(C))); }; };
	V.RegisterNative(Actor, TEXT("SetGhost"), Flag(&FCEScriptState::Ghosts));
	V.RegisterNative(Actor, TEXT("IsGhost"), Has(&FCEScriptState::Ghosts));
	V.RegisterNative(Actor, TEXT("SetRestrained"), Flag(&FCEScriptState::Restrained));
	V.RegisterNative(Actor, TEXT("SetUnconscious"), Flag(&FCEScriptState::Unconscious));
	V.RegisterNative(Actor, TEXT("IsUnconscious"), Has(&FCEScriptState::Unconscious));
	V.RegisterNative(Ref, TEXT("IgnoreFriendlyHits"), Flag(&FCEScriptState::IgnoringFriendlyHits));
	V.RegisterNative(Ref, TEXT("IsIgnoringFriendlyHits"), Has(&FCEScriptState::IgnoringFriendlyHits));
	V.RegisterNative(Actor, TEXT("SetCrimeFaction"), [this, Self](FNativeCall& C) { State->CrimeFactions.Add(Self(C), ArgForm(C, 0)); });
	V.RegisterNative(Actor, TEXT("GetCrimeFaction"), [this, Self](FNativeCall& C)
	{
		if (const FFormKey* Set = State->CrimeFactions.Find(Self(C))) { C.Result = FormValue(*Set, TEXT("Faction")); return; }
		FRecordData R;
		const FFormKey Base = ReferenceBase(Self(C));
		C.Result = !Base.IsNull() && ReadRecord(Base, R) ? FormValue(R.GetFormKey(Tag("CRIF")), TEXT("Faction")) : SV();
	});

	auto Ask = [this, Self](FName Query) { return [this, Self, Query](FNativeCall& C) { C.Result = SV::MakeBool(ActorQuery && ActorQuery(Self(C), Query, ArgForm(C, 0))); }; };
	V.RegisterNative(Actor, TEXT("IsWeaponDrawn"), Ask(TEXT("WeaponDrawn")));
	V.RegisterNative(Actor, TEXT("IsSprinting"), Ask(TEXT("Sprinting")));
	V.RegisterNative(Actor, TEXT("IsRunning"), Ask(TEXT("Running")));
	V.RegisterNative(Actor, TEXT("IsTalking"), Ask(TEXT("Talking")));
	V.RegisterNative(Actor, TEXT("IsEquipped"), Ask(TEXT("Equipped")));
	V.RegisterNative(Actor, TEXT("IsHostileToActor"), Ask(TEXT("Hostile")));
	V.RegisterNative(Actor, TEXT("GetEquippedWeapon"), [this, Self](FNativeCall& C) { C.Result = FormValue(ActorForm ? ActorForm(Self(C), TEXT("EquippedWeapon")) : FFormKey(), TEXT("Weapon")); });
	V.RegisterNative(Actor, TEXT("GetFurnitureReference"), [this, Self](FNativeCall& C) { C.Result = FormValue(ActorForm ? ActorForm(Self(C), TEXT("Furniture")) : FFormKey(), TEXT("ObjectReference")); });
	auto Tell = [this, Self](FName Command) { return [this, Self, Command](FNativeCall& C) { if (ActorCommand) ActorCommand(Self(C), Command, ArgForm(C, 0)); }; };
	V.RegisterNative(Actor, TEXT("DrawWeapon"), Tell(TEXT("DrawWeapon")));
	V.RegisterNative(Actor, TEXT("UnequipAll"), Tell(TEXT("UnequipAll")));
	// Dismember(asBodyPart, abForceExplode, abForceDismember, abForceBloodyMess): the part cut off, or burst if forced.
	V.RegisterNative(Actor, TEXT("Dismember"), [this, Self](FNativeCall& C)
	{
		if (!ActorCommand || C.Args.IsEmpty()) return;
		const bool bExplode = (C.Args.Num() > 1 && C.Args[1].AsBool()) || (C.Args.Num() > 3 && C.Args[3].AsBool());
		ActorCommand(Self(C), FName(*FString::Printf(TEXT("Dismember %s %d"), *C.Args[0].AsString().Replace(TEXT(" "), TEXT("")), bExplode ? 1 : 0)), FFormKey());
	});
	// OpenInventory(abForceOpen): a teammate's trade (any actor's if forced), as companions' and settlers' Trade topics open it.
	V.RegisterNative(Actor, TEXT("OpenInventory"), [this, Self, Bool](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		if (!ActorCommand || (!Bool(C, 0, false) && !IsPlayerTeammate(Me))) return;
		ActorCommand(Me, FName(TEXT("OpenInventory")), FFormKey());
	});
	V.RegisterNative(Actor, TEXT("SetOutfit"), [this, Self](FNativeCall& C)
	{
		// SetOutfit(akOutfit, abSleepOutfit): the sleep outfit isn't worn in bed here, so only the day outfit changes clothes.
		const FFormKey Me = Self(C), Outfit = ArgForm(C, 0);
		if (C.Args.IsValidIndex(1) && C.Args[1].AsBool()) return;
		State->Outfits.Add(Me, Outfit);
		if (ActorCommand) ActorCommand(Me, TEXT("SetOutfit"), Outfit);
	});
	V.RegisterNative(Actor, TEXT("GetFactionReaction"), [this, Self](FNativeCall& C)
	{
		// Of this actor towards another: their factions' relations (0 neutral, 1 enemy, 2 ally, 3 friend), the worst.
		C.Result = SV::MakeInt(ActorQuery && ActorQuery(Self(C), TEXT("Hostile"), ArgForm(C, 0)) ? 1 : 0);
	});

	// ---------------------------------------------------------------- references
	V.RegisterNative(Ref, TEXT("SetMotionType"), [this, Self, Int](FNativeCall& C) { State->MotionTypes.Add(Self(C), Int(C, 0, 0)); });
	V.RegisterNative(Ref, TEXT("IsCreated"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->Created.Contains(Self(C))); });
	V.RegisterNative(Ref, TEXT("GetWorldSpace"), [this, Self](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return;
		C.Result = FormValue(Data->GetDatabase().GetCellWorld(CurrentCellOf(Self(C))), TEXT("WorldSpace"));
	});
	// EnableLinkChain / DisableLinkChain(apKeyword = None): every reference down the chain (not this one).
	for (const bool bEnable : { true, false })
	{
		V.RegisterNative(Ref, bEnable ? TEXT("EnableLinkChain") : TEXT("DisableLinkChain"), [this, Self, bEnable](FNativeCall& C)
		{
			const FFormKey Keyword = ArgForm(C, 0);
			TArray<FFormKey> Seen{ Self(C) };
			for (FFormKey At = LinkedReference(Self(C), Keyword); !At.IsNull() && !Seen.Contains(At) && Seen.Num() < 1000; At = LinkedReference(At, Keyword))
			{
				Seen.Add(At);
				SetEnabled(At, bEnable);
			}
		});
	}

	V.RegisterNative(Ref, TEXT("AddTextReplacementData"), [this](FNativeCall& C)
	{
		if (C.Args.Num() >= 2) State->TextTokens.Add(C.Args[0].AsString().ToLower(), ArgForm(C, 1));
	});

	// ApplyToRef / RemoveFromRef(akRef): the alias's packages (while its quest runs) without the reference filling it.
	V.RegisterNative(TEXT("ReferenceAlias"), TEXT("ApplyToRef"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> Alias = AliasOf(C.Self);
		const FFormKey Target = ArgForm(C, 0);
		if (Target.IsNull() || Alias.Key.IsNull()) return;
		State->AppliedAliases.FindOrAdd(Target).AddUnique(Alias);
		if (EvaluatePackage) EvaluatePackage(Target);
	});
	V.RegisterNative(TEXT("ReferenceAlias"), TEXT("RemoveFromRef"), [this](FNativeCall& C)
	{
		const TPair<FFormKey, int32> Alias = AliasOf(C.Self);
		const FFormKey Target = ArgForm(C, 0);
		if (TArray<TPair<FFormKey, int32>>* Applied = State->AppliedAliases.Find(Target))
		{
			Applied->Remove(Alias);
			if (Applied->IsEmpty()) State->AppliedAliases.Remove(Target);
			if (EvaluatePackage) EvaluatePackage(Target);
		}
	});

	// Object mods on placed references (a weapon left on a table with a scope): kept for scripts that ask; the
	// reference's model doesn't show them yet.
	// A carried item's: fitted on what its holder has.
	auto CarriedMod = [this](const FFormKey& Item, const FFormKey& Mod, bool bAttach)
	{
		const FFormKey* Holder = State->InContainer.Find(Item);
		return Holder && !Mod.IsNull() && CarriedItemMod && CarriedItemMod(*Holder, ReferenceBase(Item), Mod, bAttach);
	};
	V.RegisterNative(Ref, TEXT("AttachMod"), [this, Self, CarriedMod](FNativeCall& C)
	{
		if (!ArgForm(C, 0).IsNull()) State->ReferenceMods.FindOrAdd(Self(C)).AddUnique(ArgForm(C, 0));
		const bool bCarried = CarriedMod(Self(C), ArgForm(C, 0), true);
		UE_LOG(LogCEWorld, Verbose, TEXT("Scripts: mod %s fitted to %s%s"), *ArgForm(C, 0).ToString(), *Self(C).ToString(), bCarried ? TEXT(" (carried)") : TEXT(""));
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(Ref, TEXT("RemoveMod"), [this, Self, CarriedMod](FNativeCall& C)
	{
		if (CarriedMod(Self(C), ArgForm(C, 0), false)) { if (TArray<FFormKey>* M = State->ReferenceMods.Find(Self(C))) M->Remove(ArgForm(C, 0)); C.Result = SV::MakeBool(true); return; }
		TArray<FFormKey>* Mods = State->ReferenceMods.Find(Self(C));
		C.Result = SV::MakeBool(Mods && Mods->Remove(ArgForm(C, 0)) > 0);
	});
	// Mods on items someone carries (a legendary's: the legendary quest fits one to an actor's weapon or armour).
	V.RegisterNative(Ref, TEXT("AttachModToInventoryItem"), [this, Self](FNativeCall& C)
	{
		const FFormKey Item = ArgForm(C, 0), Mod = ArgForm(C, 1);
		C.Result = SV::MakeBool(!Item.IsNull() && !Mod.IsNull());
		if (Item.IsNull() || Mod.IsNull()) return;
		AttachHeldItemMod(Self(C), Item, Mod);
	});
	V.RegisterNative(Ref, TEXT("RemoveModFromInventoryItem"), [this, Self](FNativeCall& C)
	{
		TMap<FFormKey, TArray<FFormKey>>* Held = State->ItemMods.Find(Self(C));
		TArray<FFormKey>* Mods = Held ? Held->Find(ArgForm(C, 0)) : nullptr;
		C.Result = SV::MakeBool(Mods && Mods->Remove(ArgForm(C, 1)) > 0);
		++ItemModsRevision;
	});
	V.RegisterNative(Ref, TEXT("RemoveAllMods"), [this, Self](FNativeCall& C) { State->ReferenceMods.Remove(Self(C)); });
	V.RegisterNative(Ref, TEXT("GetAllMods"), [this, Self](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeTypedArray(TEXT("ObjectMod"));
		if (const TArray<FFormKey>* Mods = State->ReferenceMods.Find(Self(C))) for (const FFormKey& M : *Mods) A->Items.Add(FormValue(M, TEXT("ObjectMod")));
		C.Result = SV::MakeArray(A);
	});

	// References linked to this one by a keyword (None: any): those loaded, placed in settlements or created by scripts
	// (a settlement's objects link to its workbench; the rest of the world isn't searched).
	auto LinkedToMe = [this](const FFormKey& Me, const FFormKey& Keyword, bool bAnyKeyword)
	{
		TSet<FFormKey> Candidates;
		for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells) Candidates.Append(Cell.Value);
		for (const TPair<TPair<FFormKey, FFormKey>, FFormKey>& L : State->Links) if (L.Value == Me) Candidates.Add(L.Key.Key);
		for (const TPair<FFormKey, FFormKey>& Created : State->Created) Candidates.Add(Created.Key);
		// Persistent ones linked to it, loaded or not (the game always has them).
		EnsurePersistentIndex();
		if (const TArray<FFormKey>* Children = State->PersistentLinkedTo.Find(Me)) Candidates.Append(*Children);
		TArray<FFormKey> Out;
		for (const FFormKey& R : Candidates)
		{
			if (R == Me || IsDisabled(R)) continue;
			if (!bAnyKeyword) { if (LinkedReference(R, Keyword) == Me) Out.Add(R); continue; }
			bool bLinked = false;
			for (const TPair<TPair<FFormKey, FFormKey>, FFormKey>& L : State->Links) bLinked |= L.Key.Key == R && L.Value == Me;
			FRecordData Rec;
			if (!bLinked && ReadRecord(R, Rec))
			{
				const uint32 LinkTag = Rec.Count(Tag("XLKR")) > 0 ? Tag("XLKR") : Tag("LNKR");
				for (int32 i = 0; i < Rec.Count(LinkTag) && !bLinked; ++i)
				{
					uint32 Target = 0;
					bLinked = Rec.Read(LinkTag, 4, Target, i) && Target && Rec.ResolveFormId(Target) == Me;
				}
			}
			if (bLinked) Out.Add(R);
		}
		return Out;
	};
	V.RegisterNative(Ref, TEXT("GetRefsLinkedToMe"), [this, Self, LinkedToMe](FNativeCall& C)
	{
		// GetRefsLinkedToMe(apLinkKeyword = None, apExcludeKeyword = None).
		TSharedPtr<CEScript::FScriptArray> A = MakeTypedArray(TEXT("ObjectReference"));
		const FFormKey Keyword = ArgForm(C, 0);
		for (const FFormKey& R : LinkedToMe(Self(C), Keyword, Keyword.IsNull())) A->Items.Add(FormValue(R, TEXT("ObjectReference")));
		C.Result = SV::MakeArray(A);
	});
	// GetActorsLinkedToMe(apLinkKeyword, apExcludeKeyword) / CountActorsLinkedToMe: the characters among them.
	auto ActorsLinked = [this, LinkedToMe](const FFormKey& Me, const FFormKey& Keyword)
	{
		TArray<FFormKey> Out;
		for (const FFormKey& R : LinkedToMe(Me, Keyword, Keyword.IsNull()))
		{
			const FFormKey* Made = State->Created.Find(R);
			if (FormType(R) == Tag("ACHR") || (Made && FormType(*Made) == Tag("NPC_"))) Out.Add(R);
		}
		return Out;
	};
	V.RegisterNative(Ref, TEXT("GetActorsLinkedToMe"), [this, Self, ActorsLinked](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeTypedArray(TEXT("Actor"));
		for (const FFormKey& R : ActorsLinked(Self(C), ArgForm(C, 0))) A->Items.Add(FormValue(R, TEXT("Actor")));
		C.Result = SV::MakeArray(A);
	});
	V.RegisterNative(Ref, TEXT("CountActorsLinkedToMe"), [this, Self, ActorsLinked](FNativeCall& C) { C.Result = SV::MakeInt(ActorsLinked(Self(C), ArgForm(C, 0)).Num()); });
	V.RegisterNative(Ref, TEXT("CountRefsLinkedToMe"), [Self, LinkedToMe](FNativeCall& C)
	{
		C.Result = SV::MakeInt(LinkedToMe(Self(C), FFormKey(), true).Num());
	});
	// GetWorkshopResourceObjects(akAV = None, aiOption = 0): the workbench's objects with that resource (any: with
	// one of the workshop ratings' values); option 1 only damaged ones (none are, here), 2 only undamaged.
	V.RegisterNative(Ref, TEXT("GetWorkshopResourceObjects"), [this, Self, Int, LinkedToMe](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeTypedArray(TEXT("ObjectReference"));
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Kw = Data ? Data->GetDatabase().FindByEditorId(Tag("KYWD"), TEXT("WorkshopItemKeyword")) : FFormKey();
		const FFormKey Value = ArgForm(C, 0);
		if (Int(C, 1, 0) != 1 && !Kw.IsNull())
		{
			for (const FFormKey& R : LinkedToMe(Self(C), Kw, false))
			{
				bool bHas = false;
				if (!Value.IsNull()) bHas = GetActorValue(R, Value) > 0.f;
				else
				{
					// Any workshop resource value on the base (PRPS entries naming a WorkshopRating* actor value).
					FRecordData Base;
					const FFormKey BaseForm = ReferenceBase(R);
					if (!BaseForm.IsNull() && ReadRecord(BaseForm, Base))
					{
						const TConstArrayView<uint8> Props = Base.Get(Tag("PRPS"));
						for (int32 At = 0; At + 8 <= Props.Num() && !bHas; At += 8)
						{
							uint32 Id = 0;
							FMemory::Memcpy(&Id, Props.GetData() + At, 4);
							FRecordData Av;
							bHas = ReadRecord(Base.ResolveFormId(Id), Av) && Av.GetString(Tag("EDID")).StartsWith(TEXT("WorkshopRating"));
						}
					}
				}
				if (bHas) A->Items.Add(FormValue(R, TEXT("ObjectReference")));
			}
		}
		C.Result = SV::MakeArray(A);
	});

	// ---------------------------------------------------------------- finding references nearby (the loaded area, as in the game)
	// A keyword or a form list of them / a base object or a form list of them.
	auto Expand = [this](const FFormKey& FormOrList)
	{
		TArray<FFormKey> Out;
		if (FormType(FormOrList) == Tag("FLST")) Out = GetListContents(FormOrList);
		else if (!FormOrList.IsNull()) Out.Add(FormOrList);
		return Out;
	};
	auto HasKeyword = [this](const FFormKey& Reference, const FFormKey& Keyword)
	{
		if (const TSet<FFormKey>* Removed = State->KeywordsRemoved.Find(Reference); Removed && Removed->Contains(Keyword)) return false;
		if (const TSet<FFormKey>* Added = State->KeywordsAdded.Find(Reference); Added && Added->Contains(Keyword)) return true;
		for (const FFormKey& Form : { Reference, ReferenceBase(Reference) })
		{
			FRecordData R;
			if (!ReadRecord(Form, R)) continue;
			const TConstArrayView<uint8> K = R.Get(Tag("KWDA"));
			for (int32 o = 0; o + 4 <= K.Num(); o += 4)
			{
				uint32 Id;
				FMemory::Memcpy(&Id, K.GetData() + o, 4);
				if (R.ResolveFormId(Id) == Keyword) return true;
			}
		}
		return false;
	};
	// Enabled references within Radius (game units) of a point, those Match accepts. Mods call these in loops every
	// frame over all the loaded references: each is located once, the enable state asked only of those in range, and
	// the candidate set's memory is kept between calls (a call made while another runs gets its own).
	struct FNearScratch { TSet<FFormKey> Candidates; bool bBusy = false; };
	const TSharedRef<FNearScratch> NearScratch = MakeShared<FNearScratch>();
	auto Near = [this, NearScratch](const FVector3f& Center, float Radius, TFunctionRef<bool(const FFormKey&)> Match)
	{
		TArray<TPair<float, FFormKey>> Out;
		TSet<FFormKey> Own;
		const bool bShared = !NearScratch->bBusy;
		TSet<FFormKey>& Candidates = bShared ? NearScratch->Candidates : Own;
		Candidates.Reset();
		if (bShared) NearScratch->bBusy = true;
		ON_SCOPE_EXIT { if (bShared) { NearScratch->bBusy = false; NearScratch->Candidates.Reset(); } };
		for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells) Candidates.Append(Cell.Value);
		for (const TPair<FFormKey, FFormKey>& Created : State->Created) Candidates.Add(Created.Key);
		Candidates.Add(ActingPlayer());
		for (const FFormKey& R : Candidates)
		{
			FPlacement P;
			if (!LocateReference(R, P)) continue;
			const float D = FVector3f::Dist(P.Position, Center);
			if (D <= Radius && !IsDisabled(R) && Match(R)) Out.Emplace(D, R);
		}
		Out.Sort([](const TPair<float, FFormKey>& A, const TPair<float, FFormKey>& B) { return A.Key < B.Key; });
		return Out;
	};
	auto ToArray = [this](const TArray<TPair<float, FFormKey>>& Found, FName Type)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeTypedArray(Type);
		for (const TPair<float, FFormKey>& F : Found) A->Items.Add(FormValue(F.Value, Type));
		return SV::MakeArray(A);
	};
	auto OfBase = [this, Expand](const FFormKey& FormOrList) { const TArray<FFormKey> Bases = Expand(FormOrList); return [this, Bases](const FFormKey& R) { return Bases.Contains(ReferenceBase(R)); }; };
	auto IsActorRef = [this](const FFormKey& R) { return IsPlayerReference(R) || FormType(R) == Tag("ACHR") || FormType(ReferenceBase(R)) == Tag("NPC_"); };
	// Garden of Eden's FindActors(must-have keywords, exclude keywords, must-have mode, exclude mode, origin, distance,
	// life state, 3D loaded, hostile, sex, min level, max level, combat target, its keyword, name, return mode, order,
	// process mode). Its documentation isn't published; read from how mods call it: modes 1 = all of them (else any);
	// states -1 any, 1 alive / loaded / hostile to the player, 0 not; sex -1 any; levels -1 no bound; nearest first.
	V.RegisterNative(TEXT("GardenOfEden"), TEXT("FindActors"), [this, Float, HasKeyword, Near, ToArray, IsActorRef](FNativeCall& C)
	{
		auto IntArg = [&C](int32 i, int32 Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
		auto Keywords = [&C, this](int32 i)
		{
			TArray<FFormKey> Out;
			if (C.Args.IsValidIndex(i) && C.Args[i].Type == FScriptValue::EType::Array && C.Args[i].Array)
			{
				for (const SV& K : C.Args[i].Array->Items) if (const FFormKey F = FormOf(K.Object); !F.IsNull()) Out.Add(F);
			}
			return Out;
		};
		const TArray<FFormKey> Must = Keywords(0), Exclude = Keywords(1);
		const bool bMustAll = IntArg(2, 0) == 1, bExcludeAll = IntArg(3, 0) == 1;
		FPlacement Origin;
		const FFormKey OriginRef = ArgForm(C, 4);
		if (!LocateReference(OriginRef.IsNull() ? ActingPlayer() : OriginRef, Origin)) { C.Result = ToArray({}, TEXT("Actor")); return; }
		float Distance = Float(C, 5, 0.f);
		if (Distance <= 0.f) Distance = 1.0e9f;
		const int32 Life = IntArg(6, -1), Loaded = IntArg(7, -1), Hostile = IntArg(8, -1), Sex = IntArg(9, -1), MinLevel = IntArg(10, -1), MaxLevel = IntArg(11, -1);
		if (!ArgForm(C, 12).IsNull() || (C.Args.IsValidIndex(14) && !C.Args[14].AsString().IsEmpty()))
		{
			static bool bLogged = false;
			if (!bLogged) { bLogged = true; UE_LOG(LogCEWorld, Log, TEXT("Scripts: GardenOfEden.FindActors: the combat target and name filters aren't done (ignored)")); }
		}
		TSet<FFormKey> Shown;
		for (const TPair<TObjectKey<ACECellActor>, TArray<FFormKey>>& P : CellScripted) Shown.Append(P.Value);
		auto Matches = [&](const FFormKey& R)
		{
			if (!IsActorRef(R)) return false;
			auto Has = [&](const TArray<FFormKey>& List, bool bAll)
			{
				int32 Count = 0;
				for (const FFormKey& K : List) Count += HasKeyword(R, K) ? 1 : 0;
				return bAll ? Count == List.Num() : Count > 0;
			};
			if (Must.Num() && !Has(Must, bMustAll)) return false;
			if (Exclude.Num() && Has(Exclude, bExcludeAll)) return false;
			if (Life >= 0 && (Life == 1) == IsActorDead(R)) return false;
			if (Loaded >= 0 && (Loaded == 1) != (IsPlayerReference(R) || Shown.Contains(R))) return false;
			if (Hostile >= 0 && (Hostile == 1) != (ActorQuery && ActorQuery(R, TEXT("Hostile"), ActingPlayer()))) return false;
			if (Sex >= 0 && SexOf(IsPlayerReference(R) ? R : ReferenceBase(R)) != Sex) return false;
			if (MinLevel >= 0 || MaxLevel >= 0)
			{
				int32 Level = IsPlayerReference(R) && GetPlayerLevel ? GetPlayerLevel(R) : GetActorLevel ? GetActorLevel(R) : 0;
				if (Level <= 0)
				{
					FRecordData Rec;
					int16 Base = 1;
					if (ReadRecord(ReferenceBase(R), Rec)) Rec.Read(Tag("ACBS"), 6, Base);
					Level = FMath::Max<int32>(1, Base);
				}
				if ((MinLevel >= 0 && Level < MinLevel) || (MaxLevel >= 0 && Level > MaxLevel)) return false;
			}
			return true;
		};
		C.Result = ToArray(Near(Origin.Position, Distance, Matches), TEXT("Actor"));
	});
	V.RegisterNative(Ref, TEXT("FindAllReferencesWithKeyword"), [this, Self, Float, Expand, HasKeyword, Near, ToArray](FNativeCall& C)
	{
		FPlacement Me;
		if (!LocateReference(Self(C), Me)) { C.Result = ToArray({}, TEXT("ObjectReference")); return; }
		const TArray<FFormKey> Keywords = Expand(ArgForm(C, 0));
		const FFormKey MeKey = Self(C);
		C.Result = ToArray(Near(Me.Position, Float(C, 1, 0.f), [&](const FFormKey& R)
		{
			if (R == MeKey) return false;
			for (const FFormKey& K : Keywords) if (HasKeyword(R, K)) return true;
			return false;
		}), TEXT("ObjectReference"));
	});
	V.RegisterNative(Ref, TEXT("FindAllReferencesOfType"), [this, Self, Float, OfBase, Near, ToArray](FNativeCall& C)
	{
		FPlacement Me;
		if (!LocateReference(Self(C), Me)) { C.Result = ToArray({}, TEXT("ObjectReference")); return; }
		const auto Match = OfBase(ArgForm(C, 0));
		const FFormKey MeKey = Self(C);
		C.Result = ToArray(Near(Me.Position, Float(C, 1, 0.f), [&](const FFormKey& R) { return R != MeKey && Match(R); }), TEXT("ObjectReference"));
	});
	// Game.FindClosest/RandomReferenceOfType(akBase, afX, afY, afZ, afRadius), ...OfAnyTypeInList(akList, ...), ...Actor(afX, afY, afZ, afRadius).
	auto Point = [Float](const FNativeCall& C, int32 First) { return FVector3f(Float(C, First, 0.f), Float(C, First + 1, 0.f), Float(C, First + 2, 0.f)); };
	for (const bool bClosest : { true, false })
	{
		auto Pick = [bClosest](const TArray<TPair<float, FFormKey>>& Found) { return Found.IsEmpty() ? FFormKey() : bClosest ? Found[0].Value : Found[FMath::RandRange(0, Found.Num() - 1)].Value; };
		const FString Which = bClosest ? TEXT("Closest") : TEXT("Random");
		for (const TCHAR* Kind : { TEXT("ReferenceOfType"), TEXT("ReferenceOfAnyTypeInList") })
		{
			V.RegisterNative(Game, FName(TEXT("Find") + Which + Kind), [this, Float, OfBase, Near, Point, Pick](FNativeCall& C)
			{
				const auto Match = OfBase(ArgForm(C, 0));
				C.Result = FormValue(Pick(Near(Point(C, 1), Float(C, 4, 0.f), Match)), TEXT("ObjectReference"));
			});
		}
		V.RegisterNative(Game, FName(TEXT("Find") + Which + TEXT("Actor")), [this, Float, Near, Point, Pick, IsActorRef](FNativeCall& C)
		{
			C.Result = FormValue(Pick(Near(Point(C, 0), Float(C, 3, 0.f), [&](const FFormKey& R) { return IsActorRef(R) && !IsActorDead(R); })), TEXT("Actor"));
		});
	}
	// Item names: naming rules merged by scripts (UFO4P's version tracking) don't change names here yet; nothing to do.
	V.RegisterNative(TEXT("InstanceNamingRules"), TEXT("MergeWith"), [](FNativeCall&) {});

	// ---------------------------------------------------------------- cells and locations
	// Interior: the CELL's DATA flag 1 (a cell outside any worldspace counts too).
	V.RegisterNative(Cell, TEXT("IsInterior"), [this, Self](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		FRecordData R;
		uint8 Flags = 0;
		const bool bRead = ReadRecord(Self(C), R) && R.Read(Tag("DATA"), 0, Flags);
		C.Result = SV::MakeBool((bRead && (Flags & 1)) || (Data && !Self(C).IsNull() && Data->GetDatabase().GetCellWorld(Self(C)).IsNull()));
	});
	// Owner (XOWN): an actor base or a faction.
	auto CellOwner = [this, Self](const FNativeCall& C, const uint32 Want)
	{
		FRecordData R;
		const FFormKey Owner = ReadRecord(Self(C), R) ? R.GetFormKey(Tag("XOWN")) : FFormKey();
		return !Owner.IsNull() && FormType(Owner) == Want ? Owner : FFormKey();
	};
	V.RegisterNative(Cell, TEXT("GetActorOwner"), [this, CellOwner](FNativeCall& C) { C.Result = FormValue(CellOwner(C, Tag("NPC_")), TEXT("ActorBase")); });
	V.RegisterNative(Cell, TEXT("GetFactionOwner"), [this, CellOwner](FNativeCall& C) { C.Result = FormValue(CellOwner(C, Tag("FACT")), TEXT("Faction")); });
	V.RegisterNative(Cell, TEXT("IsLoaded"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->LoadedCells.Contains(Self(C))); });
	V.RegisterNative(Cell, TEXT("IsAttached"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->LoadedCells.Contains(Self(C))); });
	// (A parent Location.SetParent gave is laid over the record too; asked first here in case the record isn't there.)
	auto ParentOf = [this](const FFormKey& Loc)
	{
		if (const FFormKey* Set = State->RecordEdits.LocationParents.Find(Loc)) return *Set;
		FRecordData R;
		return ReadRecord(Loc, R) ? R.GetFormKey(Tag("PNAM")) : FFormKey();
	};
	V.RegisterNative(Location, TEXT("GetParent"), [this, Self, ParentOf](FNativeCall& C) { C.Result = FormValue(ParentOf(Self(C)), TEXT("Location")); });
	V.RegisterNative(Location, TEXT("IsChild"), [this, Self, ParentOf](FNativeCall& C)
	{
		// IsChild(akOther): this location is inside akOther (at any depth).
		const FFormKey Other = ArgForm(C, 0);
		FFormKey At = ParentOf(Self(C));
		for (int32 Depth = 0; !At.IsNull() && Depth < 16; ++Depth, At = ParentOf(At))
		{
			if (At == Other) { C.Result = SV::MakeBool(true); return; }
		}
		C.Result = SV::MakeBool(false);
	});
	V.RegisterNative(Location, TEXT("SetKeywordData"), [this, Self, Float](FNativeCall& C) { State->LocationKeywordData.Add({ Self(C), ArgForm(C, 0) }, Float(C, 1, 0.f)); });
	V.RegisterNative(Location, TEXT("GetKeywordData"), [this, Self](FNativeCall& C) { C.Result = SV::MakeFloat(State->LocationKeywordData.FindRef({ Self(C), ArgForm(C, 0) })); });
	V.RegisterNative(Location, TEXT("IsCleared"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->ClearedLocations.Contains(Self(C))); });
	V.RegisterNative(Location, TEXT("HasEverBeenCleared"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(State->EverClearedLocations.Contains(Self(C))); });
	V.RegisterNative(Location, TEXT("SetCleared"), [this, Self, Bool](FNativeCall& C)
	{
		if (Bool(C, 0, true)) { State->ClearedLocations.Add(Self(C)); State->EverClearedLocations.Add(Self(C)); }
		else State->ClearedLocations.Remove(Self(C));
	});
	V.RegisterNative(Location, TEXT("IsLoaded"), [this, Self](FNativeCall& C)
	{
		// A loaded cell is in it (or in a location inside it).
		const FFormKey Want = Self(C);
		for (const TPair<FFormKey, TArray<FFormKey>>& Loaded : State->LoadedCells)
		{
			FRecordData R;
			for (FFormKey At = ReadRecord(Loaded.Key, R) ? R.GetFormKey(Tag("XLCN")) : FFormKey(), Next; !At.IsNull(); At = Next)
			{
				if (At == Want) { C.Result = SV::MakeBool(true); return; }
				FRecordData L;
				Next = ReadRecord(At, L) ? L.GetFormKey(Tag("PNAM")) : FFormKey();
				if (Next == At) break;
			}
		}
		C.Result = SV::MakeBool(false);
	});

	// ---------------------------------------------------------------- the game
	V.RegisterNative(Game, TEXT("GetPlayerFollowers"), [this](FNativeCall& C)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeTypedArray(TEXT("Actor"));
		for (const FFormKey& T : State->Teammates) if (!IsActorDead(T)) A->Items.Add(FormValue(T, TEXT("Actor")));
		C.Result = SV::MakeArray(A);
	});
	// The actor value forms scripts fetch by name (Fallout4.esm's AVIFs).
	for (const TCHAR* Name : { TEXT("Aggression"), TEXT("Confidence"), TEXT("Health"), TEXT("Suspicious"), TEXT("Strength"), TEXT("Perception"),
		TEXT("Endurance"), TEXT("Charisma"), TEXT("Intelligence"), TEXT("Agility"), TEXT("Luck") })
	{
		const FString Value(Name);
		V.RegisterNative(Game, FName(*FString::Printf(TEXT("Get%sAV"), Name)), [this, Value](FNativeCall& C)
		{
			const TSharedPtr<const FCEGameData> Data = GameData();
			C.Result = Data ? FormValue(Data->GetDatabase().FindByEditorId(Tag("AVIF"), Value), TEXT("ActorValue")) : SV();
		});
	}
	auto ControlEnabled = [this](uint32 Flag) { return [this, Flag](FNativeCall& C) { C.Result = SV::MakeBool(!InputDisabled.Has(Flag)); }; };
	V.RegisterNative(Game, TEXT("IsMovementControlsEnabled"), ControlEnabled(FCEInputDisabled::Movement));
	V.RegisterNative(Game, TEXT("IsFightingControlsEnabled"), ControlEnabled(FCEInputDisabled::Fighting));
	V.RegisterNative(Game, TEXT("IsCamSwitchControlsEnabled"), ControlEnabled(FCEInputDisabled::CamSwitch));
	V.RegisterNative(Game, TEXT("IsLookingControlsEnabled"), ControlEnabled(FCEInputDisabled::Looking));
	V.RegisterNative(Game, TEXT("IsSneakingControlsEnabled"), ControlEnabled(FCEInputDisabled::Sneaking));
	V.RegisterNative(Game, TEXT("IsMenuControlsEnabled"), ControlEnabled(FCEInputDisabled::Menu));
	V.RegisterNative(Game, TEXT("IsActivateControlsEnabled"), ControlEnabled(FCEInputDisabled::Activate));
	V.RegisterNative(Game, TEXT("IsJournalControlsEnabled"), ControlEnabled(FCEInputDisabled::Journal));
	V.RegisterNative(Game, TEXT("IsVATSControlsEnabled"), ControlEnabled(FCEInputDisabled::VATS));
	// No VATS here (multiplayer decision): its slow-motion playback never runs.
	V.RegisterNative(Game, TEXT("IsVATSPlaybackActive"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	V.RegisterNative(Game, TEXT("IsFavoritesControlsEnabled"), ControlEnabled(FCEInputDisabled::Favorites));
	V.RegisterNative(Game, TEXT("IsJumpingControlsEnabled"), ControlEnabled(FCEInputDisabled::Jumping));
	V.RegisterNative(Game, TEXT("IsFastTravelControlsEnabled"), ControlEnabled(FCEInputDisabled::FastTravel));
	// Normal difficulty (the game's 2) until there's a difficulty setting.
	V.RegisterNative(Game, TEXT("GetDifficulty"), [](FNativeCall& C) { C.Result = SV::MakeInt(CEWorld::GetDifficulty()); });
	// The model refreshes itself when what it wears or looks like changes.
	V.RegisterNative(Game, TEXT("UpdateThirdPerson"), [](FNativeCall&) {});
	// No achievements outside the platform's game.
	V.RegisterNative(Game, TEXT("AddAchievement"), [](FNativeCall&) {});

	// Tracked stats: IncrementStat(asStat, aiModAmount = 1), QueryStat(asStat); OnTrackedStatsEvent(asStat, aiValue) at a threshold.
	V.RegisterNative(Game, TEXT("IncrementStat"), [this, Int](FNativeCall& C)
	{
		if (!C.Args.Num()) return;
		const FString Stat = C.Args[0].AsString();
		int32& Value = State->Stats.FindOrAdd(Stat.ToLower());
		const int32 Before = Value;
		Value += Int(C, 1, 1);
		for (int32 i = StatWatches.Num() - 1; i >= 0; --i)
		{
			const FStatWatch& W = StatWatches[i];
			const TSharedPtr<FScriptInstance> L = W.Listener.Pin();
			if (!L) { StatWatches.RemoveAt(i); continue; }
			if (!W.Stat.Equals(Stat, ESearchCase::IgnoreCase) || Before >= W.Threshold || Value < W.Threshold) continue;
			VM->Call(L, TEXT("OnTrackedStatsEvent"), { SV::MakeString(Stat), SV::MakeInt(Value) });
		}
	});
	V.RegisterNative(Game, TEXT("QueryStat"), [this](FNativeCall& C) { C.Result = SV::MakeInt(C.Args.Num() ? State->Stats.FindRef(C.Args[0].AsString().ToLower()) : 0); });
	V.RegisterNative(Script, TEXT("RegisterForTrackedStatsEvent"), [this, Int](FNativeCall& C)
	{
		if (C.Self && C.Args.Num()) StatWatches.Add({ C.Self, C.Args[0].AsString(), Int(C, 1, 0) });
	});
	V.RegisterNative(Script, TEXT("UnregisterForTrackedStatsEvent"), [this](FNativeCall& C)
	{
		const FString Stat = C.Args.Num() ? C.Args[0].AsString() : FString();
		StatWatches.RemoveAll([&](const FStatWatch& W) { return W.Listener.Pin() == C.Self && W.Stat.Equals(Stat, ESearchCase::IgnoreCase); });
	});

	// ---------------------------------------------------------------- game events by registration
	// Teleports fire (NotifyPlayerTeleport), sleeping and waiting (NotifyPlayerRest); tutorials, camera states and
	// radiation damage don't happen here yet, so those registrations wait for events that don't come.
	// Baka Wait Anywhere (BakaWaitAnywhere.dll): its hotkey's global Wait() opens the wait menu, its MCM globals say where.
	if (const TSharedPtr<const FCEGameData> Baka = GameData(); Baka && Baka->HasF4sePlugin(TEXT("BakaWaitAnywhere.dll")))
	{
		V.RegisterNative(TEXT("BakaWaitAnywhere"), TEXT("Wait"), [this](FNativeCall&) { if (WaitAnywhere) WaitAnywhere(); });
	}
	// Baka Fullscreen Pip-Boy (BakaFullscreenPipboy.dll): its Quick-Boy hotkey's global; its settings are read as used.
	if (const TSharedPtr<const FCEGameData> Baka = GameData(); Baka && Baka->HasF4sePlugin(TEXT("BakaFullscreenPipboy.dll")))
	{
		V.RegisterNative(TEXT("BakaFullscreenPipboy"), TEXT("ToggleQuickBoy"), [this](FNativeCall&) { if (ToggleQuickBoy) ToggleQuickBoy(); });
		V.RegisterNative(TEXT("BakaFullscreenPipboy"), TEXT("UpdateSettings"), [](FNativeCall&) {});
	}
	for (const TCHAR* Name : { TEXT("PlayerTeleport"), TEXT("PlayerSleep"), TEXT("PlayerWait"), TEXT("TutorialEvent"), TEXT("CameraState"),
		TEXT("RadiationDamageEvent"), TEXT("MagicEffectApplyEvent") })
	{
		const FName Registration(Name);
		V.RegisterNative(Script, FName(*FString::Printf(TEXT("RegisterFor%s"), Name)), [this, Registration](FNativeCall& C)
		{
			if (C.Self) GameEventListeners.FindOrAdd(Registration).AddUnique(C.Self);
		});
		V.RegisterNative(Script, FName(*FString::Printf(TEXT("UnregisterFor%s"), Name)), [this, Registration](FNativeCall& C)
		{
			if (TArray<TWeakPtr<FScriptInstance>>* L = GameEventListeners.Find(Registration)) L->RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
		});
	}
	V.RegisterNative(Script, TEXT("UnregisterForAllTutorialEvents"), [this](FNativeCall& C)
	{
		if (TArray<TWeakPtr<FScriptInstance>>* L = GameEventListeners.Find(TEXT("TutorialEvent"))) L->RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
	});
	// Keys and controls (the script extender's): RegisterForKey(aiKeyCode), RegisterForControl(asControl), Input.GetMappedKey.
	V.RegisterNative(Script, TEXT("RegisterForKey"), [this, Int](FNativeCall& C) { if (C.Self) KeyListeners.FindOrAdd(Int(C, 0, 0)).AddUnique(C.Self); });
	V.RegisterNative(Script, TEXT("UnregisterForKey"), [this, Int](FNativeCall& C)
	{
		if (TArray<TWeakPtr<FScriptInstance>>* L = KeyListeners.Find(Int(C, 0, 0))) L->RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
	});
	V.RegisterNative(Script, TEXT("UnregisterForAllKeys"), [this](FNativeCall& C)
	{
		for (TPair<int32, TArray<TWeakPtr<FScriptInstance>>>& L : KeyListeners) L.Value.RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
	});
	V.RegisterNative(Script, TEXT("RegisterForControl"), [this](FNativeCall& C) { if (C.Self && C.Args.Num()) ControlListeners.FindOrAdd(C.Args[0].AsString().ToLower()).AddUnique(C.Self); });
	V.RegisterNative(Script, TEXT("UnregisterForControl"), [this](FNativeCall& C)
	{
		if (TArray<TWeakPtr<FScriptInstance>>* L = C.Args.Num() ? ControlListeners.Find(C.Args[0].AsString().ToLower()) : nullptr) L->RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
	});
	V.RegisterNative(Script, TEXT("UnregisterForAllControls"), [this](FNativeCall& C)
	{
		for (TPair<FString, TArray<TWeakPtr<FScriptInstance>>>& L : ControlListeners) L.Value.RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
	});
	// GetMappedKey(asControl, aiDevice = 0xFF): the control's key (keyboard and mouse: the game's defaults); 0xFF if none.
	V.RegisterNative(TEXT("Input"), TEXT("GetMappedKey"), [](FNativeCall& C)
	{
		const int32 Key = C.Args.Num() ? CEWorld::DefaultControlKey(C.Args[0].AsString()) : 0;
		C.Result = SV::MakeInt(Key ? Key : 0xFF);
	});
	V.RegisterNative(TEXT("Input"), TEXT("GetMappedControl"), [Int](FNativeCall& C) { C.Result = SV::MakeString(CEWorld::ControlOfKey(Int(C, 0, 0))); });

	// Distance events: RegisterForDistanceLessThanEvent(akObj1, akObj2, afDistance) (game units), one-shot.
	for (const bool bLess : { true, false })
	{
		V.RegisterNative(Script, bLess ? TEXT("RegisterForDistanceLessThanEvent") : TEXT("RegisterForDistanceGreaterThanEvent"), [this, Float, bLess](FNativeCall& C)
		{
			if (!C.Self) return;
			const FWatchEnd A = WatchEndOf(C, 0), B = WatchEndOf(C, 1);
			DistanceWatches.RemoveAll([&](const FDistanceWatch& W) { return W.Listener.Pin() == C.Self && W.A == A && W.B == B; });
			DistanceWatches.Add({ C.Self, A, B, Float(C, 2, 0.f), bLess });
		});
	}
	// Line of sight events (viewer, target[, viewer node, target node]), one-shot.
	for (const bool bGain : { true, false })
	{
		for (const bool bDetection : { true, false })
		{
			const FString Name = FString::Printf(TEXT("RegisterFor%sLOS%s"), bDetection ? TEXT("Detection") : TEXT("Direct"), bGain ? TEXT("Gain") : TEXT("Lost"));
			V.RegisterNative(Script, FName(*Name), [this, bGain, bDetection](FNativeCall& C)
			{
				if (!C.Self) return;
				const FFormKey Viewer = ArgForm(C, 0), Target = ArgForm(C, 1);
				if (Viewer.IsNull() || Target.IsNull()) return;
				LosWatches.RemoveAll([&](const FLosWatch& W) { return W.Listener.Pin() == C.Self && W.Viewer == Viewer && W.Target == Target && W.bGain == bGain; });
				LosWatches.Add({ C.Self, Viewer, Target, bGain, bDetection });
			});
		}
	}
	V.RegisterNative(Script, TEXT("UnregisterForLOS"), [this](FNativeCall& C)
	{
		const FFormKey Viewer = ArgForm(C, 0), Target = ArgForm(C, 1);
		LosWatches.RemoveAll([&](const FLosWatch& W) { return W.Listener.Pin() == C.Self && W.Viewer == Viewer && W.Target == Target; });
	});
	V.RegisterNative(TEXT("Actor"), TEXT("HasDetectionLOS"), [this](FNativeCall& C) { C.Result = SV::MakeBool(HasLineOfSight(FormOf(C.Self), ArgForm(C, 0), true)); });
	V.RegisterNative(TEXT("ObjectReference"), TEXT("HasDirectLOS"), [this](FNativeCall& C) { C.Result = SV::MakeBool(HasLineOfSight(FormOf(C.Self), ArgForm(C, 0), false)); });
	V.RegisterNative(Script, TEXT("UnregisterForDistanceEvents"), [this](FNativeCall& C)
	{
		const FWatchEnd A = WatchEndOf(C, 0), B = WatchEndOf(C, 1);
		DistanceWatches.RemoveAll([&](const FDistanceWatch& W) { return W.Listener.Pin() == C.Self && ((W.A == A && W.B == B) || (W.A == B && W.B == A)); });
	});

	// ---------------------------------------------------------------- weather (the game state's sky; an override stops the climate changing it)
	const FName Weather(TEXT("Weather")), ActorBase(TEXT("ActorBase"));
	// ForceActive(abOverride): at once. SetActive(abOverride, abAccelerate): fading in (accelerated = at once).
	V.RegisterNative(Weather, TEXT("ForceActive"), [this, Self, Bool](FNativeCall& C) { if (SetWeather) SetWeather(Self(C), true, Bool(C, 0, false)); });
	V.RegisterNative(Weather, TEXT("SetActive"), [this, Self, Bool](FNativeCall& C) { if (SetWeather) SetWeather(Self(C), Bool(C, 1, false), Bool(C, 0, false)); });
	V.RegisterNative(Weather, TEXT("ReleaseOverride"), [this](FNativeCall& C) { if (SetWeather) SetWeather(FFormKey(), false, false); });
	V.RegisterNative(Weather, TEXT("GetCurrentWeather"), [this](FNativeCall& C) { C.Result = FormValue(GetWeather ? GetWeather() : FFormKey(), TEXT("Weather")); });
	V.RegisterNative(Weather, TEXT("GetOutgoingWeather"), [this](FNativeCall& C) { const FFormKey W = GetOutgoingWeather ? GetOutgoingWeather() : FFormKey(); C.Result = W.IsNull() ? SV() : FormValue(W, TEXT("Weather")); });
	V.RegisterNative(Weather, TEXT("GetCurrentWeatherTransition"), [this](FNativeCall& C) { C.Result = SV::MakeFloat(GetWeatherTransition ? GetWeatherTransition() : 1.f); });
	V.RegisterNative(TEXT("Game"), TEXT("ShakeCamera"), [this](FNativeCall& C)
	{
		// ShakeCamera(akSource = None, afStrength = 0.5, afDuration = 0.0)
		const float Strength = C.Args.Num() > 1 ? C.Args[1].AsFloat() : 0.5f;
		const float Seconds = C.Args.Num() > 2 ? C.Args[2].AsFloat() : 0.f;
		if (ShakeCamera) ShakeCamera(ArgForm(C, 0), FMath::Clamp(Strength, 0.f, 1.f), Seconds);
	});
	V.RegisterNative(Ref, TEXT("CreateDetectionEvent"), [this, Self](FNativeCall& C)
	{
		// CreateDetectionEvent(akOwner, aiSoundLevel = 0)
		if (DetectionEvent) DetectionEvent(Self(C), ArgForm(C, 0), C.Args.Num() > 1 ? C.Args[1].AsInt() : 0);
	});

	// ---------------------------------------------------------------- what the actor is doing
	V.RegisterNative(Actor, TEXT("IsInScene"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(!SceneOfActor(Self(C)).IsNull()); });
	V.RegisterNative(Ref, TEXT("GetCurrentScene"), [this, Self](FNativeCall& C) { C.Result = FormValue(SceneOfActor(Self(C)), TEXT("Scene")); });
	V.RegisterNative(Actor, TEXT("GetCurrentPackage"), [this, Self](FNativeCall& C) { C.Result = FormValue(ActorForm ? ActorForm(Self(C), TEXT("CurrentPackage")) : FFormKey(), TEXT("Package")); });
	V.RegisterNative(Actor, TEXT("IsInIronSights"), [this, Self](FNativeCall& C) { C.Result = SV::MakeBool(ActorQuery && ActorQuery(Self(C), TEXT("IronSights"), FFormKey())); });
	// An event for the actor's weapon subgraph (see-through scopes' hold-breath and aim idles): the character's graph
	// carries its subgraphs, so it goes there.
	V.RegisterNative(Actor, TEXT("PlaySubGraphAnimation"), [this, Self](FNativeCall& C)
	{
		if (C.Args.Num() && PlayGraphEvent) PlayGraphEvent(Self(C), C.Args[0].AsString());
	});
	// Who it's talking to: an NPC in conversation talks to the player (the only one who starts conversations).
	V.RegisterNative(Actor, TEXT("GetDialogueTarget"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C);
		const bool bTalking = !IsPlayerReference(Me) && ActorQuery && ActorQuery(Me, TEXT("Talking"), FFormKey());
		C.Result = FormValue(bTalking ? ActingPlayer() : FFormKey(), TEXT("Actor"));
	});

	// ---------------------------------------------------------------- flags kept for systems not built yet (stealth meter, combat styles, anim flavors)
	V.RegisterNative(Actor, TEXT("SetNotShowOnStealthMeter"), Flag(&FCEScriptState::HiddenFromStealthMeter));
	V.RegisterNative(Actor, TEXT("AllowPCDialogue"), [this, Self, Bool](FNativeCall& C) { State->AllowPCDialogue.Add(Self(C), Bool(C, 0, true)); });
	V.RegisterNative(Actor, TEXT("SetCombatStyle"), [this, Self](FNativeCall& C) { State->CombatStyles.Add(Self(C), ArgForm(C, 0)); });
	V.RegisterNative(Actor, TEXT("GetCombatStyle"), [this, Self](FNativeCall& C)
	{
		const FFormKey* Set = State->CombatStyles.Find(Self(C));
		FFormKey Style = Set ? *Set : FFormKey();
		FRecordData R;
		if (Style.IsNull() && ReadRecord(ReferenceBase(Self(C)), R)) Style = R.GetFormKey(Tag("ZNAM"));
		C.Result = FormValue(Style, TEXT("CombatStyle"));
	});
	// ChangeAnimFlavor(keyword): the actor's animations by that flavor (AnimFlavorHoldingBaby: the spouse carrying Shaun,
	// MQ101 stage 270); None goes back to its own.
	V.RegisterNative(Actor, TEXT("ChangeAnimFlavor"), [this, Self](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Flavor = ArgForm(C, 0);
		if (Flavor.IsNull()) State->AnimFlavors.Remove(Me);
		else State->AnimFlavors.Add(Me, Flavor);
		if (ActorCommand) ActorCommand(Me, TEXT("AnimFlavor"), Flavor);
	});

	// ---------------------------------------------------------------- magic effects: from the spells and abilities scripts gave the actor
	// (there's no running magic system yet, so effects from hits and potions aren't seen).
	auto EffectsOf = [this](const FFormKey& Actor)
	{
		TArray<FFormKey> Effects;
		const TSet<FFormKey>* Spells = State->Spells.Find(Actor);
		if (!Spells) return Effects;
		for (const FFormKey& Spell : *Spells)
		{
			FRecordData R;
			if (!ReadRecord(Spell, R)) continue;
			for (int32 i = 0, n = R.Count(Tag("EFID")); i < n; ++i)
			{
				uint32 Id = 0;
				if (R.Read(Tag("EFID"), 0, Id, i) && Id) Effects.AddUnique(R.ResolveFormId(Id));
			}
		}
		return Effects;
	};
	V.RegisterNative(Actor, TEXT("HasMagicEffect"), [this, Self, EffectsOf](FNativeCall& C) { C.Result = SV::MakeBool(EffectsOf(Self(C)).Contains(ArgForm(C, 0))); });
	V.RegisterNative(Actor, TEXT("HasMagicEffectWithKeyword"), [this, Self, EffectsOf](FNativeCall& C)
	{
		const FFormKey Keyword = ArgForm(C, 0);
		bool bHas = false;
		for (const FFormKey& Effect : EffectsOf(Self(C)))
		{
			FRecordData R;
			if (bHas || Keyword.IsNull() || !ReadRecord(Effect, R)) continue;
			const TConstArrayView<uint8> K = R.Get(Tag("KWDA"));
			for (int32 o = 0; o + 4 <= K.Num() && !bHas; o += 4)
			{
				uint32 Id;
				FMemory::Memcpy(&Id, K.GetData() + o, 4);
				bHas = R.ResolveFormId(Id) == Keyword;
			}
		}
		C.Result = SV::MakeBool(bHas);
	});

	// ---------------------------------------------------------------- actor bases
	V.RegisterNative(ActorBase, TEXT("GetUniqueActor"), [this, Self](FNativeCall& C)
	{
		const FFormKey Base = Self(C);
		FFormKey Found;
		if (Base == ReferenceBase(ActingPlayer())) Found = ActingPlayer();
		else if (const TConstArrayView<FFormKey> Placed = PlacedActorsOf(Base); Placed.Num() > 0) Found = Placed[0];
		C.Result = FormValue(Found, TEXT("Actor"));
	});
	// GetOutfit(abSleepOutfit): the record's default (DOFT) or sleep outfit (SOFT).
	V.RegisterNative(ActorBase, TEXT("GetOutfit"), [this, Self, Bool](FNativeCall& C)
	{
		FRecordData R;
		C.Result = FormValue(ReadRecord(Self(C), R) ? R.GetFormKey(Bool(C, 0, false) ? Tag("SOFT") : Tag("DOFT")) : FFormKey(), TEXT("Outfit"));
	});

	// ---------------------------------------------------------------- what an actor wears and looks like (F4SE)
	// GetWornItem(aiSlotIndex, abFirstPerson): the item covering biped slot 30 + index (the skin where nothing does), the
	// addon (ARMA) the actor's race wears of it and that addon's model for the actor's sex and view.
	// UnequipItemSlot(aiSlot): what's worn on that biped slot (0-31) comes off.
	V.RegisterNative(Actor, TEXT("UnequipItemSlot"), [this, Self, Int](FNativeCall& C)
	{
		const int32 Slot = Int(C, 0, -1);
		const FFormKey Me = Self(C);
		FCEAppearance Look;
		if (Slot < 0 || Slot > 31 || !ReadAppearance || !EquipCharacterItem || !ReadAppearance(Me, Look)) return;
		for (const FCEFormRef& Worn : Look.Worn)
		{
			FRecordData R;
			FArmorInfo Armor;
			if (ReadRecord(Worn.ToKey(), R) && CEData::DecodeArmor(R, Armor) && (Armor.Slots & (1u << Slot))) EquipCharacterItem(Me, Worn.ToKey(), false);
		}
	});
	V.RegisterNative(Actor, TEXT("GetWornItem"), [this, Self, Int, Bool](FNativeCall& C)
	{
		C.Result = VM->NewStruct(FName(TEXT("Actor#WornItem")));
		const int32 Slot = Int(C, 0, -1);
		FCEAppearance Look;
		const FFormKey Me = Self(C);
		if (Slot < 0 || Slot > 31 || !ReadAppearance || !ReadAppearance(Me, Look)) return;
		const uint32 Bit = 1u << Slot;
		auto Covers = [this, Bit](const FFormKey& Armor, FArmorInfo& Out)
		{
			FRecordData R;
			return !Armor.IsNull() && ReadRecord(Armor, R) && CEData::DecodeArmor(R, Out) && (Out.Slots & Bit);
		};
		FFormKey Item;
		FArmorInfo Armor;
		for (const FCEFormRef& Worn : Look.Worn)
		{
			if (Covers(Worn.ToKey(), Armor)) { Item = Worn.ToKey(); break; }
		}
		if (Item.IsNull())
		{
			// The skin: the NPC's own (WNAM) or its race's.
			FRecordData R;
			const FFormKey Base = ActorBaseOf ? ActorBaseOf(Me) : FFormKey();
			FFormKey Skin = !Base.IsNull() && ReadRecord(Base, R) ? R.GetFormKey(Tag("WNAM")) : FFormKey();
			if (Skin.IsNull() && ReadRecord(Look.Race.ToKey(), R)) Skin = R.GetFormKey(Tag("WNAM"));
			if (Covers(Skin, Armor)) Item = Skin;
		}
		if (Item.IsNull()) return;
		FFormKey Addon;
		FString Model;
		const FFormKey Race = Look.Race.ToKey();
		for (int32 Pass = 0; Pass < 2 && Addon.IsNull(); ++Pass)
		{
			// First an addon for the actor's race, else any for the slot.
			for (const FFormKey& A : Armor.Addons)
			{
				FRecordData R;
				FArmorAddonInfo Info;
				if (!ReadRecord(A, R) || !CEData::DecodeArmorAddon(R, Info) || !(Info.Slots & Bit)) continue;
				if (Pass == 0 && Info.Race != Race && !Info.AdditionalRaces.Contains(Race)) continue;
				Addon = A;
				Model = Info.Models.For(Look.bFemale, Bool(C, 1, false));
				break;
			}
		}
		auto Set = [this, &C](const TCHAR* Member, const SV& Value) { if (SV* M = FScriptVM::StructMember(C.Result, FName(Member))) *M = Value; };
		Set(TEXT("item"), FormValue(Item, TEXT("Form")));
		Set(TEXT("model"), FormValue(Addon, TEXT("Form")));
		Set(TEXT("modelName"), SV::MakeString(Model));
	});
	// GetWornItemMods(aiSlotIndex): worn apparel carries no object mods here.
	V.RegisterNative(Actor, TEXT("GetWornItemMods"), [](FNativeCall& C) { C.Result = SV::MakeArray(MakeTypedArray(TEXT("ObjectMod"))); });
	// ChangeHeadPart(akHeadPart, abRemovePart, abRemoveExtraParts): extra parts come and go with their part.
	V.RegisterNative(Actor, TEXT("ChangeHeadPart"), [this, Self, Bool](FNativeCall& C)
	{
		const FFormKey Me = Self(C), Part = ArgForm(C, 0);
		const bool bRemove = Bool(C, 1, false);
		FCEAppearance Look;
		if (Me.IsNull() || Part.IsNull()) return;
		if (ReadAppearance && ReadAppearance(Me, Look) && ChangeHeadPartOf(Look, Part, bRemove) && WriteAppearance) WriteAppearance(Me, Look);
		// NPCs get their look from their records each time they load: keep what scripts changed (the player's look is saved).
		if (IsPlayerReference(Me)) return;
		TArray<FFormKey>& Added = State->HeadPartsAdded.FindOrAdd(Me);
		TArray<FFormKey>& Removed = State->HeadPartsRemoved.FindOrAdd(Me);
		Added.Remove(Part);
		Removed.Remove(Part);
		(bRemove ? Removed : Added).Add(Part);
	});
	// MoveToNearestNavmeshLocation(): characters step onto the navmesh near them (placed objects stay where they are).
	V.RegisterNative(TEXT("ObjectReference"), TEXT("MoveToNearestNavmeshLocation"), [this, Self](FNativeCall& C)
	{
		if (ActorCommand) ActorCommand(Self(C), TEXT("MoveToNearestNavmesh"), FFormKey());
	});
	// QueueUpdate(abDoEquipment, aiFlags): looks scripts change are rebuilt by the character on its own.
	V.RegisterNative(Actor, TEXT("QueueUpdate"), [](FNativeCall&) {});
	// GetEquippedItemType(aiHand): the equipped weapon's animation type (0 hand to hand ... 9 gun, 10 grenade, 11 mine).
	V.RegisterNative(Actor, TEXT("GetEquippedItemType"), [this, Self](FNativeCall& C)
	{
		const FFormKey Weapon = ActorForm ? ActorForm(Self(C), TEXT("EquippedWeapon")) : FFormKey();
		const TSharedPtr<const FCEGameData> Data = GameData();
		FItemRecordInfo Info;
		C.Result = SV::MakeInt(!Weapon.IsNull() && Data && CEWorld::ReadItem(*Data, Weapon, Info) && Info.Kind == EItemKind::Weapon ? int32(Info.Animation) : 0);
	});
}

bool UCEScriptSubsystem::HasLineOfSight(const FFormKey& Viewer, const FFormKey& Target, bool bDetection) const
{
	return !Viewer.IsNull() && !Target.IsNull() && ActorQuery && ActorQuery(Viewer, bDetection ? TEXT("DetectionLOS") : TEXT("DirectLOS"), Target);
}

UCEScriptSubsystem::FWatchEnd UCEScriptSubsystem::WatchEndOf(const FNativeCall& Call, int32 Index) const
{
	FWatchEnd End;
	if (!Call.Args.IsValidIndex(Index)) return End;
	End.Value = Call.Args[Index];
	const TPair<FFormKey, int32> Alias = AliasOf(End.Value.Object);
	if (!Alias.Key.IsNull() && Alias.Value != INDEX_NONE) { End.Quest = Alias.Key; End.Alias = Alias.Value; }
	else End.Ref = ArgForm(Call, Index);
	return End;
}

FFormKey UCEScriptSubsystem::WatchRef(const FWatchEnd& End) const
{
	return End.Alias != INDEX_NONE ? GetAliasReference(End.Quest, End.Alias) : End.Ref;
}

TArray<FString> UCEScriptSubsystem::DescribeDistanceWatches()
{
	TArray<FString> Out;
	for (const FDistanceWatch& W : DistanceWatches)
	{
		FPlacement PA, PB;
		const FFormKey RA = WatchRef(W.A), RB = WatchRef(W.B);
		const bool bA = LocateReference(RA, PA), bB = LocateReference(RB, PB);
		const TSharedPtr<FScriptInstance> L = W.Listener.Pin();
		Out.Add(FString::Printf(TEXT("%s%s %s %s%s %.0f: %s%s%s (%s)"), *RA.ToString(), W.A.Alias != INDEX_NONE ? *FString::Printf(TEXT(" [alias %d]"), W.A.Alias) : TEXT(""),
			W.bLess ? TEXT("<") : TEXT(">"), *RB.ToString(), W.B.Alias != INDEX_NONE ? *FString::Printf(TEXT(" [alias %d]"), W.B.Alias) : TEXT(""), W.Distance,
			bA && bB ? *FString::Printf(TEXT("now %.0f"), FVector3f::Dist(PA.Position, PB.Position)) : TEXT(""), bA ? TEXT("") : TEXT(" first not placed"), bB ? TEXT("") : TEXT(" second not placed"),
			L && L->Class ? *L->Class->Name.ToString() : TEXT("gone")));
	}
	return Out;
}

void UCEScriptSubsystem::TickMoreNatives(float DeltaTime)
{
	TickGlides();
	if ((DistanceClock += DeltaTime) < 0.25f || (DistanceWatches.IsEmpty() && LosWatches.IsEmpty() && PendingSnaps.IsEmpty())) return;
	const float Step = DistanceClock;
	DistanceClock = 0.f;
	for (int32 i = PendingSnaps.Num() - 1; i >= 0; --i)
	{
		FPendingSnap& P = PendingSnaps[i];
		if (UseFurniture && UseFurniture(P.Actor, P.Furniture, true))
		{
			UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s snapped into %s (once both were there)"), *P.Actor.ToString(), *P.Furniture.ToString());
			PendingSnaps.RemoveAt(i);
		}
		else if ((P.SecondsLeft -= Step) <= 0.f)
		{
			UE_LOG(LogCEWorld, Warning, TEXT("Scripts: %s never got into %s (SnapIntoInteraction)"), *P.Actor.ToString(), *P.Furniture.ToString());
			PendingSnaps.RemoveAt(i);
		}
	}
	{
		TArray<FLosWatch> Fire;
		for (int32 i = LosWatches.Num() - 1; i >= 0; --i)
		{
			const FLosWatch& W = LosWatches[i];
			if (!W.Listener.IsValid()) { LosWatches.RemoveAt(i); continue; }
			if (HasLineOfSight(W.Viewer, W.Target, W.bDetection) != W.bGain) continue;
			Fire.Add(W);
			LosWatches.RemoveAt(i);
		}
		for (const FLosWatch& W : Fire)
		{
			if (const TSharedPtr<FScriptInstance> L = W.Listener.Pin())
			{
				VM->Call(L, W.bGain ? TEXT("OnGainLOS") : TEXT("OnLostLOS"), { FormValue(W.Viewer, TEXT("ObjectReference")), FormValue(W.Target, TEXT("ObjectReference")) });
			}
		}
	}
	// Checked against a copy: the events' handlers register more.
	TArray<FDistanceWatch> Fire;
	for (int32 i = DistanceWatches.Num() - 1; i >= 0; --i)
	{
		const FDistanceWatch& W = DistanceWatches[i];
		if (!W.Listener.IsValid()) { DistanceWatches.RemoveAt(i); continue; }
		FPlacement PA, PB;
		if (!LocateReference(WatchRef(W.A), PA) || !LocateReference(WatchRef(W.B), PB)) continue;
		const float D = FVector3f::Dist(PA.Position, PB.Position);
		if (W.bLess ? D >= W.Distance : D <= W.Distance) continue;
		Fire.Add(W);
		DistanceWatches.RemoveAt(i);
	}
	for (const FDistanceWatch& W : Fire)
	{
		FPlacement PA, PB;
		LocateReference(WatchRef(W.A), PA);
		LocateReference(WatchRef(W.B), PB);
		if (const TSharedPtr<FScriptInstance> L = W.Listener.Pin())
		{
			// Each end as the script gave it (an alias stays an alias: handlers compare akObj1 with what they registered).
			auto EndValue = [this](const FWatchEnd& E) { return E.Alias != INDEX_NONE ? E.Value : FormValue(E.Ref, TEXT("ObjectReference")); };
			VM->Call(L, W.bLess ? TEXT("OnDistanceLessThan") : TEXT("OnDistanceGreaterThan"),
				{ EndValue(W.A), EndValue(W.B), SV::MakeFloat(FVector3f::Dist(PA.Position, PB.Position)) });
		}
	}
}
