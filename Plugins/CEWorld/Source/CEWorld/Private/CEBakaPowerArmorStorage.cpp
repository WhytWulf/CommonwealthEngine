// SPDX-License-Identifier: MIT
// Baka Power Armor Storage (BakaPowerArmorStorage.dll): power armour frames carried as items. Its scripts do the
// work (the perk's Collect / Leave / Claim choices, the placed frame's recall timers and distance check, the token's
// equip and drop); the DLL's natives, done here, turn a frame into a token in the player's inventory and back, attach
// and remove the placed frame's script, read the modifier key and say the notifications. Written from the plugin's
// records, its scripts' declarations and calls, and the mod's description (Nexus 73756), not from the DLL.
//
// Differences: a dropped or equipped token puts its frame down in front of the player (the mod opens a workshop
// placement menu for it), and tokens are named after the frame's torso piece only where the interface shows given
// names.
#include "CEWorld/CEScriptSubsystem.h"
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;

namespace
{
	const TCHAR* const BakaPlugin = TEXT("BakaPowerArmorStorage.esm");
	const TCHAR* const BakaMod = TEXT("BakaPowerArmorStorage");
	const TCHAR* const PlacedScript = TEXT("BakaPowerArmorStoragePlacedScript");
	constexpr uint32 TokenId = 0x000C00;
	constexpr uint32 PerkId = 0x000A02;
	/** The co-save key of a token's frame. */
	FString FrameKeyOf(const FFormKey& Token) { return TEXT("BakaPAS.Frame ") + Token.ToString(); }
	/** Back from FFormKey::ToString ("Plugin.esp:000A7D34"). */
	FFormKey KeyFromText(const FString& Text)
	{
		FString Plugin, Id;
		if (!Text.Split(TEXT(":"), &Plugin, &Id, ESearchCase::IgnoreCase, ESearchDir::FromEnd) || Plugin.IsEmpty()) return FFormKey();
		return FFormKey(FName(*Plugin), uint32(FParse::HexNumber(*Id)));
	}
}

void UCEScriptSubsystem::RegisterBakaPasNatives()
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !Data->HasF4sePlugin(TEXT("BakaPowerArmorStorage.dll"))) return;
	const FFormKey Token(BakaPlugin, TokenId), Perk(BakaPlugin, PerkId);
	if (!Data->GetDatabase().Find(Perk) || !Data->GetDatabase().Find(Token)) return;
	// The DLL gives the player its perk (the Collect / Leave / Claim activate choices on frames).
	PluginPlayerPerks.Add(Perk);
	UE_LOG(LogCEWorld, Log, TEXT("Baka Power Armor Storage: frames can be carried (perk %s)"), *Perk.ToString());

	FScriptVM& V = *VM;
	using SV = FScriptValue;
	const FName Class(BakaMod);
	auto Arg = [this](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? FormOf(C.Args[i].Object) : FFormKey(); };
	auto Translated = [this](const FString& Key, const TCHAR* Fallback)
	{
		const TSharedPtr<const FCEGameData> D = GameData();
		const FString Text = D ? D->Translate(Key) : FString();
		return Text.IsEmpty() || Text.StartsWith(TEXT("$")) ? FString(Fallback) : Text;
	};
	// Its placed-frame script on a frame (the recall timers start: DoRegister), unless it has it already.
	auto Attach = [this](const FFormKey& Frame) -> bool
	{
		if (Frame.IsNull() || !EnsureVM()) return false;
		const TSharedRef<FScriptGameObject> Obj = GetObject(Frame);
		TSharedPtr<FScriptInstance> Placed;
		for (const TSharedPtr<FScriptInstance>& I : Obj->Scripts)
		{
			if (I && I->Class && I->Class->Name.ToString().Equals(PlacedScript, ESearchCase::IgnoreCase)) Placed = I;
		}
		if (!Placed) Placed = VM->Attach(Obj, FName(PlacedScript));
		if (!Placed) return false;
		VM->Call(Placed, TEXT("DoRegister"));
		UE_LOG(LogCEWorld, Log, TEXT("Baka Power Armor Storage: %s claimed (returns to the player)"), *Frame.ToString());
		return true;
	};
	// "[T-45] [5pc]": the torso piece's kind (the mod's F4SE/plugins/BakaPowerArmorStorage/*.ini: kind -> keyword) and
	// the number of pieces on the frame.
	auto TokenName = [this](const FFormKey& Frame) -> FString
	{
		const TSharedPtr<const FCEGameData> D = GameData();
		if (!D) return FString();
		TMap<FString, FString> Kinds; // keyword editor id (lower) -> kind
		for (const FString& Path : D->GetVfs().FindPaths(TEXT("f4se/plugins/bakapowerarmorstorage/"), TEXT(".ini")))
		{
			TArray64<uint8> Bytes;
			FString Error, Text;
			if (!D->GetVfs().ReadFile(Path, Bytes, Error)) continue;
			FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
			TMap<FString, FString> Ini;
			CEScriptDetail::ParseModIni(Text, Ini);
			for (const TPair<FString, FString>& P : Ini)
			{
				FString Key, Section;
				if (P.Key.Split(TEXT(":"), &Key, &Section) && Key == TEXT("keyword")) Kinds.Add(P.Value.ToLower(), Section.ToUpper());
			}
		}
		int32 Pieces = 0;
		FString Kind;
		for (const TPair<FFormKey, int32>& Item : ReferenceContents(Frame))
		{
			FRecordData R;
			if (Item.Value <= 0 || !ReadRecord(Item.Key, R) || R.Type != CEData::MakeTag("ARMO")) continue;
			Pieces += Item.Value;
			const TConstArrayView<uint8> Keywords = R.Get(CEData::MakeTag("KWDA"));
			for (int32 k = 0; k + 4 <= Keywords.Num() && Kind.IsEmpty(); k += 4)
			{
				uint32 Id = 0;
				FMemory::Memcpy(&Id, Keywords.GetData() + k, 4);
				FRecordData K;
				if (!ReadRecord(R.ResolveFormId(Id), K)) continue;
				if (const FString* Found = Kinds.Find(K.GetString(CEData::MakeTag("EDID")).ToLower())) Kind = *Found;
			}
		}
		if (Pieces == 0) return FString();
		return Kind.IsEmpty() ? FString::Printf(TEXT("[%dpc]"), Pieces) : FString::Printf(TEXT("[%s] [%dpc]"), *Kind, Pieces);
	};

	V.RegisterNative(Class, TEXT("FunctionStub"), [](FNativeCall&) {});
	V.RegisterNative(Class, TEXT("UpdateSettings"), [](FNativeCall&) {}); // (read when used)
	// The modifier key (MCM's ModifierKey hotkey; left shift, as the mod's script assumes, if none is bound).
	V.RegisterNative(Class, TEXT("GetKeyCode"), [this](FNativeCall& C)
	{
		const FString* Bound = McmHotkeys(BakaMod).Find(TEXT("ModifierKey"));
		const int32 Code = Bound ? FCString::Atoi(**Bound) : 0;
		C.Result = SV::MakeInt(Code > 0 ? Code : 160);
	});
	// -1 collected, 0 recalled, else the seconds until it is.
	V.RegisterNative(Class, TEXT("ShowNotification"), [this, Translated](FNativeCall& C)
	{
		const int32 Seconds = C.Args.Num() ? C.Args[0].AsInt() : 0;
		FString Text;
		if (Seconds < 0) Text = Translated(TEXT("$BakaPAS_Message_PAAdded"), TEXT("Power Armor Chassis Added."));
		else if (Seconds == 0) Text = Translated(TEXT("$BakaPAS_Message_PARecall"), TEXT("Power Armor has been recalled to your inventory."));
		else Text = Translated(TEXT("$BakaPAS_Message_PARecallTimer"), TEXT("Power Armor will be recalled in {:d} seconds.")).Replace(TEXT("{:d}"), *FString::FromInt(Seconds));
		if (ShowNotification) ShowNotification(Text);
	});
	V.RegisterNative(Class, TEXT("AttachScript"), [Arg, Attach](FNativeCall& C) { C.Result = SV::MakeBool(Attach(Arg(C, 0))); });
	V.RegisterNative(Class, TEXT("RemoveScript"), [this, Arg](FNativeCall& C)
	{
		const FFormKey Frame = Arg(C, 0);
		bool bHad = false;
		if (!Frame.IsNull())
		{
			const TSharedRef<FScriptGameObject> Obj = GetObject(Frame);
			bHad = Obj->Scripts.RemoveAll([](const TSharedPtr<FScriptInstance>& I)
			{
				return I && I->Class && I->Class->Name.ToString().Equals(PlacedScript, ESearchCase::IgnoreCase);
			}) > 0;
		}
		if (bHad) UE_LOG(LogCEWorld, Log, TEXT("Baka Power Armor Storage: %s left (stays where it is)"), *Frame.ToString());
		C.Result = SV::MakeBool(bHad);
	});
	// The frame (with its pieces) out of the world; a token for it in the player's inventory.
	V.RegisterNative(Class, TEXT("CreateToken"), [this, Arg, Token, TokenName](FNativeCall& C)
	{
		const FFormKey Frame = Arg(C, 0);
		if (Frame.IsNull() || IsDisabled(Frame) || State->RefForms.FindOrAdd(FName(TEXT("PowerArmor"))).FindKey(Frame)) { C.Result = SV::MakeBool(false); return; }
		const FFormKey Made = CreateReference(Token, PlayerReference());
		if (Made.IsNull()) { C.Result = SV::MakeBool(false); return; }
		State->PluginValues.Add(FrameKeyOf(Made), Frame.ToString());
		const FString Name = TokenName(Frame);
		if (!Name.IsEmpty())
		{
			const TSharedPtr<const FCEGameData> D = GameData();
			SetGivenName(Made, FString::Printf(TEXT("%s %s"), D ? *D->GetDisplayName(Token) : TEXT("Power Armor Chassis"), *Name));
		}
		SetEnabled(Frame, false);
		// Into the player's pack as itself (AddItem of a reference: its script hears where it went).
		if (const TSharedPtr<FScriptInstance> Player = VM->InstanceAs(GetObject(PlayerReference()), TEXT("ObjectReference")))
		{
			VM->Call(Player, TEXT("AddItem"), { FormValue(Made, TEXT("Form")), SV::MakeInt(1), SV::MakeBool(true) });
		}
		UE_LOG(LogCEWorld, Log, TEXT("Baka Power Armor Storage: frame %s carried as %s %s"), *Frame.ToString(), *Made.ToString(), *Name);
		C.Result = SV::MakeBool(true);
	});
	// A token out of the inventory (dropped, or equipped: its script drops it): its frame stands in front of the player,
	// facing them, claimed if the mod's setting says so; the token is gone.
	V.RegisterNative(Class, TEXT("HandleToken"), [this, Arg, Attach](FNativeCall& C)
	{
		const FFormKey Made = Arg(C, 0);
		const FString* Saved = Made.IsNull() ? nullptr : State->PluginValues.Find(FrameKeyOf(Made));
		const FFormKey Frame = Saved ? KeyFromText(*Saved) : FFormKey();
		if (Frame.IsNull()) { C.Result = SV::MakeBool(false); return; }
		FPlacement At;
		if (LocateReference(PlayerReference(), At))
		{
			const float Yaw = At.Rotation.Z;
			At.Position += FVector3f(FMath::Sin(Yaw), FMath::Cos(Yaw), 0.f) * 150.f;
			At.Rotation = FVector3f(0.f, 0.f, Yaw + PI);
			if (FindGround) FindGround(At.Position);
			SetReferencePlacement(Frame, At);
		}
		SetEnabled(Frame, true);
		State->PluginValues.Remove(FrameKeyOf(Made));
		SetGivenName(Made, FString());
		State->Deleted.Add(Made);
		SetEnabled(Made, false);
		UE_LOG(LogCEWorld, Log, TEXT("Baka Power Armor Storage: frame %s put down from %s"), *Frame.ToString(), *Made.ToString());
		const FString* Auto = McmSettings(BakaMod).Find(TEXT("bautoautoreturn:general"));
		if (!Auto || FCString::Atoi(**Auto) != 0) Attach(Frame);
		C.Result = SV::MakeBool(true);
	});
}
