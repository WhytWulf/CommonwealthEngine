// SPDX-License-Identifier: MIT
// The Screen Archer Menu, stage 1 (posing): see CESamMenu.h. Written from the movie (its scripts read as data) and
// the mod's JSON menus and their documentation; the engine side of posing is CESamPosing.cpp.
//
// The movie asks its code object (root.BGSCodeObj) for everything: GetMenu(name) answers a GFxResult (MENU) with the
// compiled menu, whose get/set/... functions name "sam" functions on the same object, called with [index, value]
// and then the menu's args (every function is compiled with default:true). Results are GFxResult instances (the movie
// casts them). Keys come in through root.ProcessKeyDown / ProcessKeyUp (the movie has no key listeners of its own):
// Esc asks root.TryClose, Tab is the back button, Enter confirm, Q/E/R/X/F the hint bar's buttons, the arrows the
// list, Ctrl+Z / Ctrl+Y undo and redo, Ctrl+F search. T toggles the free camera (WASD flies it, Shift faster; the
// mouse drags it on the menu's free area, the wheel zooms) and P the pause, when the open menu doesn't use them.

#include "CESamMenu.h"

#include "CECharacter.h"
#include "CECustomMenus.h"
#include "CEFrontEnd.h"
#include "CEInterface.h"
#include "CEPlayerController.h"
#include "CommonwealthEngine.h"
#include "CEUI/As3.h"
#include "CEUI/As3Player.h"
#include "CEWorld/CEAudio.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CECharGen.h"
#include "CEWorld/CESamLooks.h"
#include "CEWorld/CESamPosing.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "CEData/ActorRecords.h"
#include "CEData/DataVfs.h"
#include "CEData/RenderRecords.h"
#include "Camera/PlayerCameraManager.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/GameModeBase.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Policies/CondensedJsonPrintPolicy.h"

using namespace CEUI::As3;
using CEScript::FScriptValue;

namespace
{
	const FString SamMenuName(TEXT("ScreenArcherMenu"));
	constexpr double GameUnitCm = 100.0 / 70.0;
	constexpr int32 FlagUsesCursor = 0x04, FlagUsesMenuContext = 0x08;

	// The movie's codes (its Data / ScreenArcherMenu constants).
	constexpr int32 RESULT_SUCCESS = 1, RESULT_ERROR = 2, RESULT_WAITING = 3, RESULT_MENU = 4, RESULT_VALUES = 5,
		RESULT_ITEMS = 6, RESULT_NAMES = 7, RESULT_STRING = 8, RESULT_FOLDER = 9, RESULT_TITLE = 12;
	constexpr int32 INPUT_MAX = 282;
	constexpr int32 INPUT_UNDO = INPUT_MAX + 5, INPUT_REDO = INPUT_MAX + 6, INPUT_FILTER = INPUT_MAX + 7, INPUT_BACK = INPUT_MAX + 12;
	constexpr int32 KEY_ENTER = 13, KEY_ESCAPE = 27, BUTTON_LMB = 256;

	const FString HostOnlyText(TEXT("Posing is host-only for now"));

	TAutoConsoleVariable<int32> CVarLogKeys(TEXT("ce.Sam.LogKeys"), 0,
		TEXT("Logs each key the Screen Archer Menu gets and what it called on its movie."));
	TAutoConsoleVariable<float> CVarMorphInterval(TEXT("ce.Sam.MorphInterval"), 0.1f,
		TEXT("Body Morphs: while a slider is dragged, the body is re-shaped at most this often (seconds); the last value always lands."));
	TAutoConsoleVariable<bool> CVarMorphLog(TEXT("ce.Sam.MorphLog"), false,
		TEXT("Body Morphs: log each body morph change the menu applies (target, morph = value)."));

	const FValue& ArgOf(TArrayView<const FValue> Args, int32 i) { static const FValue None; return Args.IsValidIndex(i) ? Args[i] : None; }
	/** The k-th argument from the end (the menu's own args come last, after the [index, value] a set call adds). */
	const FValue& FromEnd(TArrayView<const FValue> Args, int32 k) { return ArgOf(Args, Args.Num() - 1 - k); }

	TSharedPtr<const FCEGameData> DataOf(const ACEPlayerController* PC)
	{
		UGameInstance* Instance = PC ? PC->GetGameInstance() : nullptr;
		UCEWorldSubsystem* World = Instance ? Instance->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		FString Error;
		return World && World->IsGameDataReady() ? World->GetGameData(Error) : nullptr;
	}

	/** Alone in the game: time is ours to stop (as Photo Mode's). */
	bool Alone(const ACEPlayerController& PC)
	{
		if (!PC.HasAuthority() || !PC.GetWorld()) return false;
		AGameModeBase* Mode = PC.GetWorld()->GetAuthGameMode();
		return !Mode || Mode->GetNumPlayers() <= 1;
	}

	ACECharacter* FindCharacter(UWorld* World, const FFormKey& Reference)
	{
		if (!World || Reference.IsNull()) return nullptr;
		for (TActorIterator<ACECharacter> It(World); It; ++It)
		{
			if (IsValid(*It) && It->GetScriptReference() == Reference) return *It;
		}
		return nullptr;
	}

	// ---------------------------------------------------------------------------------------- results

	FValue MakeResult(FVm& Vm, int32 Type, const FValue& Value)
	{
		// The movie casts results to its GFxResult class (anything else reads as null).
		if (FClass* Class = Vm.FindClass(TEXT("GFxResult")))
		{
			const FValue Args[] = { FValue::Int(Type), Value };
			FObject* Made = Vm.Construct(Class, MakeArrayView(Args));
			if (!Vm.HasError() && Made) return FValue::Object(Made);
			Vm.ReportError(TEXT("SAM GFxResult"));
		}
		FObject* O = Vm.NewObject();
		Vm.Set(FValue::Object(O), TEXT("type"), FValue::Int(Type));
		Vm.Set(FValue::Object(O), TEXT("result"), Value);
		return FValue::Object(O);
	}
	FValue SamSuccess(FVm& Vm) { return MakeResult(Vm, RESULT_SUCCESS, FValue::Bool(true)); }
	FValue SamError(FVm& Vm, const FString& Text) { return MakeResult(Vm, RESULT_ERROR, FValue::String(Text)); }
	FValue SamValues(FVm& Vm, TArrayView<const FValue> Items) { return MakeResult(Vm, RESULT_VALUES, FValue::Object(Vm.NewArray(Items))); }
	FValue SamItems(FVm& Vm, TArrayView<const FValue> Names, TArrayView<const FValue> ItemValues)
	{
		const FValue NameArray = FValue::Object(Vm.NewArray(Names)), ValueArray = FValue::Object(Vm.NewArray(ItemValues));
		FValue Both;
		if (FClass* Class = Vm.FindClass(TEXT("GFxItems")))
		{
			const FValue Args[] = { NameArray, ValueArray };
			if (FObject* Made = Vm.Construct(Class, MakeArrayView(Args)); Made && !Vm.HasError()) Both = FValue::Object(Made);
			Vm.ReportError(TEXT("SAM GFxItems"));
		}
		if (!Both.IsObject())
		{
			Both = FValue::Object(Vm.NewObject());
			Vm.Set(Both, TEXT("names"), NameArray);
			Vm.Set(Both, TEXT("values"), ValueArray);
		}
		return MakeResult(Vm, RESULT_ITEMS, Both);
	}
	FValue SamText(FVm& Vm, const FString& String) { return MakeResult(Vm, RESULT_STRING, FValue::String(String)); }

	// ---------------------------------------------------------------------------------------- JSON <-> movie values

	FValue ToFlash(FVm& Vm, const TSharedPtr<FJsonValue>& V, int32 Depth = 0)
	{
		if (!V.IsValid() || Depth > 64) return FValue::Null();
		switch (V->Type)
		{
		case EJson::String: return FValue::String(V->AsString());
		case EJson::Number: return FValue::Number(V->AsNumber());
		case EJson::Boolean: return FValue::Bool(V->AsBool());
		case EJson::Array:
		{
			TArray<FValue> Out;
			for (const TSharedPtr<FJsonValue>& I : V->AsArray()) Out.Add(ToFlash(Vm, I, Depth + 1));
			return FValue::Object(Vm.NewArray(Out));
		}
		case EJson::Object:
		{
			const FValue O = FValue::Object(Vm.NewObject());
			if (const TSharedPtr<FJsonObject>& Fields = V->AsObject())
			{
				for (const TPair<FString, TSharedPtr<FJsonValue>>& F : Fields->Values) Vm.Set(O, F.Key, ToFlash(Vm, F.Value, Depth + 1));
			}
			return O;
		}
		default: return FValue::Null();
		}
	}

	/** A movie value kept out of the movie (its saved state, between openings): plain data only. */
	TSharedPtr<FJsonValue> FromFlash(FVm& Vm, const FValue& V, int32 Depth, int32& Budget)
	{
		if (--Budget < 0 || Depth > 24) return MakeShared<FJsonValueNull>();
		switch (V.Type)
		{
		case EType::Boolean: return MakeShared<FJsonValueBoolean>(V.B);
		case EType::Int: return MakeShared<FJsonValueNumber>(double(V.I));
		case EType::Number: return MakeShared<FJsonValueNumber>(FMath::IsFinite(V.D) ? V.D : 0.0);
		case EType::String: return MakeShared<FJsonValueString>(V.S);
		case EType::Object:
		{
			FObject* O = V.AsObject();
			if (!O) return MakeShared<FJsonValueNull>();
			if (O->Kind == EKind::Array)
			{
				TArray<TSharedPtr<FJsonValue>> Out;
				for (const FValue& I : static_cast<FArray*>(O)->Items) Out.Add(FromFlash(Vm, I, Depth + 1, Budget));
				return MakeShared<FJsonValueArray>(Out);
			}
			if (O->Kind != EKind::Plain) return MakeShared<FJsonValueNull>();
			const TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
			for (const TPair<int32, FValue>& P : O->Dynamic) Out->SetField(Vm.AtomText(P.Key), FromFlash(Vm, P.Value, Depth + 1, Budget));
			// (Instances of the movie's classes, GFxResult / GFxItems, keep their fields in slots.)
			for (const TCHAR* Field : { TEXT("type"), TEXT("result"), TEXT("names"), TEXT("values") })
			{
				if (!Out->HasField(Field) && O->Class && Vm.Has(V, Field)) Out->SetField(Field, FromFlash(Vm, Vm.Get(V, Field), Depth + 1, Budget));
			}
			return MakeShared<FJsonValueObject>(Out);
		}
		default: return MakeShared<FJsonValueNull>();
		}
	}

	// ---------------------------------------------------------------------------------------- the menus' JSON

	/** Where a JSON object sits in a menu: which of the movie's enums its "type" is. */
	enum class ECtx : uint8 { Plain, Menu, Func, FuncMap, Item, Value, Hotkey, Folder, Entry, Args, ListEntry };

	ECtx ChildCtx(ECtx Parent, const FString& Key)
	{
		switch (Parent)
		{
		case ECtx::Menu:
			if (Key == TEXT("items")) return ECtx::Item;
			if (Key == TEXT("save") || Key == TEXT("load") || Key == TEXT("reset") || Key == TEXT("extra")) return ECtx::Hotkey;
			if (Key == TEXT("folder")) return ECtx::Folder;
			if (Key == TEXT("adjustment") || Key == TEXT("edit") || Key == TEXT("keys")) return ECtx::FuncMap;
			if (Key == TEXT("names") || Key == TEXT("values") || Key == TEXT("widgets")) return ECtx::Plain;
			// A list menu's own rows ({name, func}: Looks, Inventory, Location, About): each row's func is a function.
			if (Key == TEXT("list")) return ECtx::ListEntry;
			// A slider menu's own range ({type: int|float, min, max, step}: Body Morphs, face sliders): its type is the
			// VALUE enum. (Compiled as a function, it read 0, so the rows never showed or sent their values.)
			if (Key == TEXT("slider")) return ECtx::Value;
			return ECtx::Func; // get, set, enter, leave, init, release, notification, title, hover, func...
		case ECtx::ListEntry: return Key == TEXT("func") ? ECtx::Func : ECtx::Plain;
		case ECtx::Func:
			if (Key == TEXT("args")) return ECtx::Args;
			if (Key == TEXT("entry")) return ECtx::Entry;
			if (Key == TEXT("folder")) return ECtx::Folder;
			return ECtx::Plain;
		case ECtx::FuncMap: return ECtx::Func;
		case ECtx::Item:
			if (Key == TEXT("func")) return ECtx::Func;
			if (Key == TEXT("folder")) return ECtx::Folder;
			if (Key == TEXT("slider") || Key == TEXT("touch") || Key == TEXT("checkbox") || Key == TEXT("hold") || Key == TEXT("list")) return ECtx::Value;
			return ECtx::Plain;
		case ECtx::Value: return Key == TEXT("func") ? ECtx::Func : ECtx::Plain;
		case ECtx::Hotkey:
			if (Key == TEXT("func")) return ECtx::Func;
			if (Key == TEXT("hold")) return ECtx::Value;
			if (Key == TEXT("folder")) return ECtx::Folder;
			if (Key == TEXT("entry")) return ECtx::Entry;
			return ECtx::Plain;
		case ECtx::Folder:
			if (Key == TEXT("func")) return ECtx::Func;
			if (Key == TEXT("save") || Key == TEXT("load") || Key == TEXT("reset") || Key == TEXT("extra")) return ECtx::Hotkey;
			return ECtx::Plain;
		case ECtx::Entry:
			if (Key == TEXT("func")) return ECtx::Func;
			if (Key == TEXT("text")) return ECtx::Args;
			return ECtx::Plain;
		default: return ECtx::Plain;
		}
	}

	/** A "type" string as the movie's number (0 when unknown; Plain objects keep their strings). */
	double EnumOf(ECtx Ctx, const FString& Type)
	{
		struct FEnumName { const TCHAR* Name; double Value; };
		static const FEnumName Menu[] = { {TEXT("main"), 1}, {TEXT("mixed"), 2}, {TEXT("list"), 3}, {TEXT("checkbox"), 4}, {TEXT("slider"), 5},
			{TEXT("folder"), 6}, {TEXT("foldercheckbox"), 7}, {TEXT("adjustment"), 8}, {TEXT("global"), 9}, {TEXT("removeable"), 10} };
		static const FEnumName Func[] = { {TEXT("sam"), 1}, {TEXT("local"), 2}, {TEXT("form"), 3}, {TEXT("global"), 4}, {TEXT("papyrus"), 4},
			{TEXT("entry"), 5}, {TEXT("menu"), 6}, {TEXT("folder"), 7}, {TEXT("debug"), 3735928559.0} };
		static const FEnumName Item[] = { {TEXT("list"), 1}, {TEXT("slider"), 2}, {TEXT("checkbox"), 3}, {TEXT("touch"), 4}, {TEXT("folder"), 5},
			{TEXT("adjustment"), 6}, {TEXT("removeable"), 7} };
		static const FEnumName Value[] = { {TEXT("none"), 1}, {TEXT("int"), 2}, {TEXT("float"), 3} };
		static const FEnumName Args[] = { {TEXT("var"), 1}, {TEXT("index"), 2}, {TEXT("value"), 3} };
		static const FEnumName Hotkey[] = { {TEXT("func"), 1}, {TEXT("hold"), 2}, {TEXT("move"), 2}, {TEXT("toggle"), 3} };
		TConstArrayView<FEnumName> Table;
		switch (Ctx)
		{
		case ECtx::Menu: Table = Menu; break;
		case ECtx::Func: Table = Func; break;
		case ECtx::Item: Table = Item; break;
		case ECtx::Value: Table = Value; break;
		case ECtx::Args: Table = Args; break;
		case ECtx::Hotkey: Table = Hotkey; break;
		default: return 0.0;
		}
		for (const FEnumName& E : Table) if (Type.Equals(E.Name, ESearchCase::IgnoreCase)) return E.Value;
		return 0.0;
	}
	double PathEnumOf(const FString& Format)
	{
		if (Format.Equals(TEXT("file"), ESearchCase::IgnoreCase)) return 1;
		if (Format.Equals(TEXT("relative"), ESearchCase::IgnoreCase)) return 2;
		if (Format.Equals(TEXT("full"), ESearchCase::IgnoreCase)) return 3;
		return 0;
	}
	double SortEnumOf(const FString& Sort)
	{
		if (Sort.Equals(TEXT("alphanumeric"), ESearchCase::IgnoreCase)) return 1;
		if (Sort.Equals(TEXT("natural"), ESearchCase::IgnoreCase)) return 2;
		return 0;
	}

	/** A menu's JSON as the movie reads it (SAM's plugin did this): enum strings to numbers, functions default:true, a
	 *  form function's mod and id folded into its id, a latent call's timeout and a folder's pop defaulted. */
	TSharedPtr<FJsonValue> Compile(const TSharedPtr<FJsonValue>& In, ECtx Ctx, TSet<FString>& SamNames, TMap<FString, int32>& Timeouts, int32 Depth = 0)
	{
		if (!In.IsValid() || Depth > 48) return MakeShared<FJsonValueNull>();
		if (In->Type == EJson::Array)
		{
			TArray<TSharedPtr<FJsonValue>> Out;
			for (const TSharedPtr<FJsonValue>& I : In->AsArray()) Out.Add(Compile(I, Ctx, SamNames, Timeouts, Depth + 1));
			return MakeShared<FJsonValueArray>(Out);
		}
		if (In->Type != EJson::Object || !In->AsObject().IsValid()) return In;
		const TSharedPtr<FJsonObject>& Src = In->AsObject();
		const TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		FString TypeName;
		for (const TPair<FString, TSharedPtr<FJsonValue>>& F : Src->Values)
		{
			if (!F.Value.IsValid()) continue;
			if (F.Key == TEXT("type") && F.Value->Type == EJson::String && Ctx != ECtx::Plain)
			{
				TypeName = F.Value->AsString();
				Out->SetNumberField(F.Key, EnumOf(Ctx, TypeName));
			}
			else if (F.Key == TEXT("format") && Ctx == ECtx::Folder && F.Value->Type == EJson::String) Out->SetNumberField(F.Key, PathEnumOf(F.Value->AsString()));
			else if (F.Key == TEXT("sort") && F.Value->Type == EJson::String) Out->SetNumberField(F.Key, SortEnumOf(F.Value->AsString()));
			else Out->SetField(F.Key, Compile(F.Value, ChildCtx(Ctx, F.Key), SamNames, Timeouts, Depth + 1));
		}
		if (Ctx == ECtx::Func)
		{
			Out->SetBoolField(TEXT("default"), true);
			const bool bForm = TypeName.Equals(TEXT("form"), ESearchCase::IgnoreCase);
			const bool bGlobal = TypeName.Equals(TEXT("global"), ESearchCase::IgnoreCase) || TypeName.Equals(TEXT("papyrus"), ESearchCase::IgnoreCase);
			if ((bForm || bGlobal) && !Out->HasField(TEXT("timeout"))) Out->SetNumberField(TEXT("timeout"), 1000);
			if (bForm)
			{
				// (The movie passes only func.id to CallPapyrusForm: "Mod.esp|1D162".)
				FString Mod, Id;
				Src->TryGetStringField(TEXT("mod"), Mod);
				if (!Src->TryGetStringField(TEXT("id"), Id))
				{
					double Number = 0;
					if (Src->TryGetNumberField(TEXT("id"), Number)) Id = FString::Printf(TEXT("%X"), uint32(Number));
				}
				Out->SetStringField(TEXT("id"), Mod + TEXT("|") + Id);
			}
			FString Name;
			if (bForm || bGlobal)
			{
				// (CallPapyrusForm / CallPapyrusGlobal get no timeout: it's found again by the call's id or script and name.)
				FString Owner;
				Out->TryGetStringField(bForm ? TEXT("id") : TEXT("script"), Owner);
				Src->TryGetStringField(TEXT("name"), Name);
				double Timeout = 1000;
				Out->TryGetNumberField(TEXT("timeout"), Timeout);
				Timeouts.Add((Owner + TEXT("|") + Name).ToLower(), FMath::Clamp(int32(Timeout), 100, 600000));
			}
			if (TypeName.Equals(TEXT("sam"), ESearchCase::IgnoreCase) && Src->TryGetStringField(TEXT("name"), Name)) SamNames.Add(Name);
		}
		if (Ctx == ECtx::Folder && !Out->HasField(TEXT("pop"))) Out->SetBoolField(TEXT("pop"), true);
		return MakeShared<FJsonValueObject>(Out);
	}

	/**
	 * A compiled menu's functions the movie couldn't call (it would say "Could not resolve function type"): a function
	 * whose type is still a string (not compiled) or isn't one of the movie's. Each as "path: what".
	 */
	void FindBadFunctions(const TSharedPtr<FJsonValue>& V, const FString& Path, TArray<FString>& Out, int32 Depth = 0)
	{
		if (!V.IsValid() || Depth > 48) return;
		if (V->Type == EJson::Array)
		{
			const TArray<TSharedPtr<FJsonValue>>& A = V->AsArray();
			for (int32 i = 0; i < A.Num(); ++i) FindBadFunctions(A[i], FString::Printf(TEXT("%s[%d]"), *Path, i), Out, Depth + 1);
			return;
		}
		if (V->Type != EJson::Object || !V->AsObject().IsValid()) return;
		static const TSet<FString> FunctionKeys = { TEXT("func"), TEXT("get"), TEXT("set"), TEXT("enter"), TEXT("leave"), TEXT("init"),
			TEXT("release"), TEXT("notification"), TEXT("title"), TEXT("hover"), TEXT("remove") };
		for (const TPair<FString, TSharedPtr<FJsonValue>>& F : V->AsObject()->Values)
		{
			const FString Here = Path + TEXT(".") + F.Key;
			if (FunctionKeys.Contains(F.Key) && F.Value.IsValid() && F.Value->Type == EJson::Object && F.Value->AsObject().IsValid())
			{
				const TSharedPtr<FJsonValue> Type = F.Value->AsObject()->TryGetField(TEXT("type"));
				if (Type.IsValid() && Type->Type == EJson::String) Out.Add(FString::Printf(TEXT("%s: function type \"%s\" wasn't compiled"), *Here, *Type->AsString()));
				else if (Type.IsValid() && Type->Type == EJson::Number && Type->AsNumber() == 0.0) Out.Add(FString::Printf(TEXT("%s: unknown function type"), *Here));
			}
			FindBadFunctions(F.Value, Here, Out, Depth + 1);
		}
	}

	/** SAM/Override: objects merge into the menu; "override" arrays append to, replace in or merge into its arrays. */
	void MergeInto(const TSharedPtr<FJsonObject>& Base, const TSharedPtr<FJsonObject>& Over, int32 Depth)
	{
		if (!Base || !Over || Depth > 32) return;
		for (const TPair<FString, TSharedPtr<FJsonValue>>& F : Over->Values)
		{
			if (!F.Value.IsValid() || (Depth == 0 && F.Key == TEXT("name"))) continue;
			if (F.Key == TEXT("override") && F.Value->Type == EJson::Array)
			{
				for (const TSharedPtr<FJsonValue>& OV : F.Value->AsArray())
				{
					const TSharedPtr<FJsonObject> O = OV.IsValid() && OV->Type == EJson::Object ? OV->AsObject() : nullptr;
					FString Name;
					if (!O || !O->TryGetStringField(TEXT("name"), Name)) continue;
					TArray<TSharedPtr<FJsonValue>> Array;
					const TArray<TSharedPtr<FJsonValue>>* Existing = nullptr;
					if (Base->TryGetArrayField(Name, Existing) && Existing) Array = *Existing;
					const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
					if (O->TryGetArrayField(TEXT("append"), List) && List) Array.Append(*List);
					if (O->TryGetArrayField(TEXT("replace"), List) && List)
					{
						for (const TSharedPtr<FJsonValue>& R : *List)
						{
							const TSharedPtr<FJsonObject> RO = R.IsValid() && R->Type == EJson::Object ? R->AsObject() : nullptr;
							int32 Index = INDEX_NONE;
							if (RO && RO->TryGetNumberField(TEXT("index"), Index) && Array.IsValidIndex(Index) && RO->HasField(TEXT("replace")))
							{
								Array[Index] = RO->TryGetField(TEXT("replace"));
							}
						}
					}
					if (O->TryGetArrayField(TEXT("merge"), List) && List)
					{
						for (const TSharedPtr<FJsonValue>& M : *List)
						{
							const TSharedPtr<FJsonObject> MO = M.IsValid() && M->Type == EJson::Object ? M->AsObject() : nullptr;
							const TSharedPtr<FJsonObject>* With = nullptr;
							int32 Index = INDEX_NONE;
							if (MO && MO->TryGetNumberField(TEXT("index"), Index) && Array.IsValidIndex(Index) && Array[Index].IsValid()
								&& Array[Index]->Type == EJson::Object && MO->TryGetObjectField(TEXT("merge"), With) && With)
							{
								MergeInto(Array[Index]->AsObject(), *With, Depth + 1);
							}
						}
					}
					Base->SetArrayField(Name, Array);
				}
				continue;
			}
			const TSharedPtr<FJsonValue> Existing = Base->TryGetField(F.Key);
			if (Existing.IsValid() && Existing->Type == EJson::Object && F.Value->Type == EJson::Object) MergeInto(Existing->AsObject(), F.Value->AsObject(), Depth + 1);
			else Base->SetField(F.Key, F.Value);
		}
	}

	TSharedPtr<FJsonObject> ReadJsonObject(const FDataVfs& Vfs, const FString& Path)
	{
		TArray64<uint8> Bytes;
		FString Err, Json;
		if (!Vfs.ReadFile(Path, Bytes, Err) || Bytes.Num() <= 0 || Bytes.Num() > 16 * 1024 * 1024) return nullptr;
		FFileHelper::BufferToString(Json, Bytes.GetData(), int32(Bytes.Num()));
		TSharedPtr<FJsonValue> Value;
		const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Json);
		if (!FJsonSerializer::Deserialize(Reader, Value) || !Value.IsValid() || Value->Type != EJson::Object)
		{
			UE_LOG(LogCommonwealth, Warning, TEXT("SAM: %s isn't a JSON object"), *Path);
			return nullptr;
		}
		return Value->AsObject();
	}

	/** "Data\\F4SE\\Plugins\\SAF\\Poses" as the game data's paths spell it ("f4se/plugins/saf/poses/"). */
	FString DataFolder(FString Path)
	{
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		Path = Path.TrimStartAndEnd().ToLower();
		if (Path.StartsWith(TEXT("data/"))) Path.RightChopInline(5);
		while (Path.StartsWith(TEXT("/"))) Path.RightChopInline(1);
		if (!Path.IsEmpty() && !Path.EndsWith(TEXT("/"))) Path += TEXT("/");
		return Path;
	}

	// ---------------------------------------------------------------------------------------- the menu

	class FSamMenu : public TSharedFromThis<FSamMenu>
	{
	public:
		TWeakObjectPtr<ACEPlayerController> PC;
		TWeakObjectPtr<UCEScriptSubsystem> HookedOn;

		bool bOpen = false;
		/** The movie has its code object and MenuOpened ran (it may take a few frames after opening). */
		bool bReady = false;
		uint32 OpenSerial = 0;
		bool bHostOnlyShown = false;
		/** The movie's state when it last closed (root.SaveState), given back to MenuOpened. */
		TSharedPtr<FJsonValue> Saved;

		// Compiled menus by lower-case name; the "sam" functions they name; extension menus.
		TMap<FString, TSharedPtr<FJsonValue>> Menus;
		TSet<FString> SamNames;
		/** Papyrus functions' timeouts (ms) by "id|name" or "script|name", lower case. */
		TMap<FString, int32> Timeouts;
		TArray<FString> ExtensionNames, ExtensionMenus;
		bool bMenusLoaded = false;

		FFormKey LastTarget;
		bool bTextInput = false;
		bool bHidden = false;
		bool bOurCamera = false;
		bool bPausedByUs = false;
		double LastEscape = -10.0;
		FVector2f CursorOffset = FVector2f::ZeroVector;
		FTSTicker::FDelegateHandle Poll, Frame;

		// Options (the session's).
		bool bSwapped = false, bWidescreen = false, bListVisible = true, bTfcOnOpen = false;
		TMap<int32, bool> Options;
		struct FCameraState { bool bSet = false; FVector Location = FVector::ZeroVector; FRotator Rotation = FRotator::ZeroRotator; float Fov = 70.f, Roll = 0.f; };
		FCameraState CameraStates[3];
		int32 PositionStep = 100;
		TMap<FFormKey, FTransform> PositionStart;
		TMap<FFormKey, float> ScaleStart;
		FString PoseName;
		int32 NewCount = 0;

		// Looks: the body morph page shown (BodyMorphs' rows), and what the target's race and sex offer (hair, colours).
		CESam::FBodyMorphCategory MorphPage;
		TSharedPtr<FCECharGenOptions> LookOptions;
		FFormKey LookOptionsRace;
		bool bLookOptionsFemale = false;
		const void* LookOptionsData = nullptr;

		// Body Morphs: slider changes not yet applied (morph, value as the look stores it), on MorphTarget. Applied at
		// once, then at most every ce.Sam.MorphInterval while a slider is dragged, and always once after the last change.
		FFormKey MorphTarget;
		TArray<TPair<FString, float>> MorphPending;
		double MorphApplied = -1000.0;
		FTSTicker::FDelegateHandle MorphTicker;

		/** Applies the pending body morph changes to the target's look (host). False (logged) if its look can't change. */
		bool FlushBodyMorphs()
		{
			if (MorphTicker.IsValid())
			{
				FTSTicker::RemoveTicker(MorphTicker);
				MorphTicker.Reset();
			}
			if (MorphPending.IsEmpty()) return true;
			const TArray<TPair<FString, float>> Pending = MoveTemp(MorphPending);
			MorphPending.Reset();
			MorphApplied = FPlatformTime::Seconds();
			UCEScriptSubsystem* S = Host();
			FCEAppearance Look;
			if (!S || !S->ReadAppearance || !S->ReadAppearance(MorphTarget, Look) || !Look.IsSet())
			{
				LogOnce(TEXT("Body Morphs"), TEXT("The target has no looks to edit (not a loaded character)"));
				return false;
			}
			// (Set as LooksMenu itself does, under no keyword: what its body sliders show.)
			for (const TPair<FString, float>& P : Pending) Look.SetBodyMorph(P.Key, P.Value);
			const bool bOk = S->WriteAppearance && S->WriteAppearance(MorphTarget, Look);
			if (!bOk) LogOnce(TEXT("Body Morphs"), TEXT("The target's looks can't be changed"));
			if (CVarMorphLog.GetValueOnGameThread())
			{
				FString List;
				for (const TPair<FString, float>& P : Pending) List += FString::Printf(TEXT(" %s=%.2f"), *P.Key, P.Value);
				UE_LOG(LogCommonwealth, Log, TEXT("SAM: body morphs on %s:%s (%s, %d morphs on the look)"), *MorphTarget.ToString(), *List,
					bOk ? TEXT("applied") : TEXT("failed"), Look.BodyMorphs.Num());
			}
			return bOk;
		}
		/** A slider's change: applied now if the last was long enough ago, else when the interval is up (the newest value). */
		bool QueueBodyMorph(const FFormKey& Target, const FString& Morph, float Value)
		{
			if (Target != MorphTarget) { FlushBodyMorphs(); MorphTarget = Target; }
			if (TPair<FString, float>* Was = MorphPending.FindByPredicate([&](const TPair<FString, float>& P) { return P.Key.Equals(Morph, ESearchCase::IgnoreCase); })) Was->Value = Value;
			else MorphPending.Emplace(Morph, Value);
			const double Interval = FMath::Max(0.0, double(CVarMorphInterval.GetValueOnGameThread()));
			if (FPlatformTime::Seconds() - MorphApplied >= Interval) return FlushBodyMorphs();
			if (!MorphTicker.IsValid())
			{
				const TWeakPtr<FSamMenu> Weak = AsShared();
				MorphTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Weak](float)
				{
					const TSharedPtr<FSamMenu> M = Weak.Pin();
					if (!M) return false;
					if (FPlatformTime::Seconds() - M->MorphApplied < FMath::Max(0.0, double(CVarMorphInterval.GetValueOnGameThread()))) return true;
					M->MorphTicker.Reset(); // (this ticker ends by returning false)
					M->FlushBodyMorphs();
					return false;
				}));
			}
			return true;
		}

		// A Papyrus call the menu waits on (CallPapyrusForm / CallPapyrusGlobal).
		uint32 LatentSerial = 0;
		bool bLatentPending = false;

		ACEPlayerController* GetPC() const { return PC.Get(); }
		CEUI::As3::FMoviePlayer* Player() const
		{
			const ACEPlayerController* P = PC.Get();
			FCECustomMenus* Custom = P ? P->GetCustomMenus() : nullptr;
			return Custom && bOpen ? Custom->GetPlayer(SamMenuName) : nullptr;
		}
		/** The scripts, on the host only (posing is the host's). */
		UCEScriptSubsystem* Host() const
		{
			const ACEPlayerController* P = PC.Get();
			return P && P->HasAuthority() && P->GetWorld() ? P->GetWorld()->GetSubsystem<UCEScriptSubsystem>() : nullptr;
		}
		FFormKey Target() const
		{
			const UCEScriptSubsystem* S = Host();
			return S ? CESam::Target(*S) : UCEScriptSubsystem::PlayerReference();
		}
		ACECharacter* TargetCharacter() const
		{
			const ACEPlayerController* P = PC.Get();
			if (!P) return nullptr;
			if (!Host()) return Cast<ACECharacter>(P->GetPawn());
			return FindCharacter(P->GetWorld(), Target());
		}
		FString Translate(const FString& Key) const
		{
			const ACEPlayerController* P = PC.Get();
			const TSharedPtr<CEUI::FSwfLibrary> Library = P ? CEInterface::GetLibrary(P->GetGameInstance()) : nullptr;
			return Library ? Library->Translate(Key) : Key;
		}
		FString NotSupportedText() const
		{
			static const FString NotSupportedKey(TEXT("$SAM_NotSupported"));
			const FString T = Translate(NotSupportedKey);
			return T != NotSupportedKey ? NotSupportedKey : FString(TEXT("Not supported yet"));
		}
		/** A movie text: Key where the movie's translations have it, else Fallback. */
		FString TextOr(const FString& Key, const FString& Fallback) const { return Translate(Key) != Key ? Key : Fallback; }
		/** Why a menu entry failed, logged once per entry and reason. */
		TSet<FString> Logged;
		void LogOnce(const FString& Entry, const FString& Reason)
		{
			const FString Line = Entry + TEXT(": ") + Reason;
			if (Logged.Contains(Line)) return;
			Logged.Add(Line);
			UE_LOG(LogCommonwealth, Log, TEXT("SAM: %s"), *Line);
		}
		/** An entry's failure: logged (once) and shown. */
		FValue Fail(FVm& V, const FString& Entry, const FString& Reason)
		{
			LogOnce(Entry, Reason);
			return SamError(V, Reason);
		}

		FString TargetTitle() const
		{
			const ACEPlayerController* P = PC.Get();
			const TSharedPtr<const FCEGameData> Data = DataOf(P);
			if (const ACECharacter* C = TargetCharacter(); C && Data) return C->GetDisplayName(*Data);
			return Target().ToString();
		}

		// ------------------------------------------------------------------------------------ calls into the movie

		/** The ScreenArcherMenu instance: the main timeline's Menu_mc (the movie has no document class; its menu is
		 *  placed on the first frame as Menu_mc). Undefined until it's there. */
		static FValue MenuInstance(CEUI::As3::FMoviePlayer& P)
		{
			FVm& Vm = P.GetVm();
			for (const TCHAR* Path : { TEXT("root1.Menu_mc"), TEXT("root1") })
			{
				const FValue At = P.GetPath(Path);
				const bool bFound = At.IsObject() && Vm.Has(At, TEXT("MenuOpened"));
				Vm.ReportError(TEXT("SAM menu"));
				if (bFound) return At;
			}
			const FValue Root = P.GetRoot();
			const bool bFound = Root.IsObject() && Vm.Has(Root, TEXT("MenuOpened"));
			Vm.ReportError(TEXT("SAM menu"));
			return bFound ? Root : FValue();
		}

		FValue CallRoot(const FString& Name, TArrayView<const FValue> Args)
		{
			CEUI::As3::FMoviePlayer* P = Player();
			if (!P) return FValue();
			FVm& Vm = P->GetVm();
			const FValue Root = MenuInstance(*P);
			if (!Root.IsObject() || !Vm.Has(Root, Name)) return FValue();
			const FValue Fn = Vm.Get(Root, Name);
			Vm.ReportError(TEXT("SAM root"));
			if (!Fn.IsObject()) return FValue();
			const FString Context = TEXT("SAM ") + Name;
			return P->CallScript(Fn, Root, Args, *Context);
		}
		void Notify(const FString& Message)
		{
			if (Player()) CallRoot(TEXT("ShowNotification"), { FValue::String(Message) });
		}
		void Latent(int32 Type, const FValue& Value)
		{
			CEUI::As3::FMoviePlayer* P = Player();
			if (!P) return;
			const FValue R = MakeResult(P->GetVm(), Type, Value);
			CallRoot(TEXT("LatentCallback"), { R });
		}
		void PushMenuLater(const FString& Name)
		{
			const TWeakPtr<FSamMenu> Weak = AsShared();
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Weak, Name](float)
			{
				if (const TSharedPtr<FSamMenu> M = Weak.Pin()) M->CallRoot(TEXT("PushMenu"), { FValue::String(Name) });
				return false;
			}));
		}
		void SetLocal(const FString& Name, const FValue& Value) { CallRoot(TEXT("SetLocalVariable"), { FValue::String(Name), Value }); }

		// ------------------------------------------------------------------------------------ menus

		void LoadMenus()
		{
			if (bMenusLoaded) return;
			const TSharedPtr<const FCEGameData> Data = DataOf(PC.Get());
			if (!Data) return;
			bMenusLoaded = true;
			Menus.Reset();
			SamNames.Reset();
			Timeouts.Reset();
			ExtensionNames.Reset();
			ExtensionMenus.Reset();
			const FDataVfs& Vfs = Data->GetVfs();
			TMap<FString, TSharedPtr<FJsonObject>> Raw;
			TArray<FString> Order;
			for (const TCHAR* Dir : { TEXT("f4se/plugins/sam/data/"), TEXT("f4se/plugins/sam/extensions/") })
			{
				for (const FString& Path : Vfs.FindPaths(Dir, TEXT(".json")))
				{
					if (const TSharedPtr<FJsonObject> Menu = ReadJsonObject(Vfs, Path))
					{
						const FString Key = FPaths::GetBaseFilename(Path).ToLower();
						if (!Raw.Contains(Key)) Order.Add(Key);
						Raw.Add(Key, Menu);
					}
				}
			}
			for (const FString& Path : Vfs.FindPaths(TEXT("f4se/plugins/sam/override/"), TEXT(".json")))
			{
				const TSharedPtr<FJsonObject> Over = ReadJsonObject(Vfs, Path);
				FString Name;
				if (!Over || !Over->TryGetStringField(TEXT("name"), Name)) continue;
				if (const TSharedPtr<FJsonObject>* Base = Raw.Find(Name.ToLower())) MergeInto(*Base, Over, 0);
				else UE_LOG(LogCommonwealth, Log, TEXT("SAM: override %s is for %s, which isn't a menu"), *Path, *Name);
			}
			for (const FString& Key : Order)
			{
				const TSharedPtr<FJsonObject>& Menu = Raw[Key];
				bool bExtension = false;
				if (Menu->TryGetBoolField(TEXT("extension"), bExtension) && bExtension)
				{
					FString Title;
					ExtensionNames.Add(Menu->TryGetStringField(TEXT("title"), Title) ? Title : Key);
					ExtensionMenus.Add(Key);
				}
				const TSharedPtr<FJsonValue> Compiled = Compile(MakeShared<FJsonValueObject>(Menu), ECtx::Menu, SamNames, Timeouts);
				TArray<FString> Bad;
				FindBadFunctions(Compiled, Key, Bad);
				for (const FString& B : Bad) UE_LOG(LogCommonwealth, Warning, TEXT("SAM: menu %s: the movie can't call it (%s)"), *Key, *B);
				Menus.Add(Key, Compiled);
			}
			UE_LOG(LogCommonwealth, Log, TEXT("SAM: %d menus (%d extensions), %d sam functions named"), Menus.Num(), ExtensionMenus.Num(), SamNames.Num());
		}

		void ReloadMenus()
		{
			bMenusLoaded = false;
			if (const UCEScriptSubsystem* S = Host()) CESam::ReloadData(*S);
			LoadMenus();
			if (CEUI::As3::FMoviePlayer* P = Player())
			{
				FVm& Vm = P->GetVm();
				const FValue Instance = MenuInstance(*P);
				const FValue Code = Instance.IsObject() ? Vm.Get(Instance, TEXT("BGSCodeObj")) : FValue();
				if (Code.IsObject()) AddStubs(Vm, Code);
				Vm.ReportError(TEXT("SAM reload"));
			}
		}

		// ------------------------------------------------------------------------------------ open / close

		bool Open()
		{
			ACEPlayerController* P = PC.Get();
			FCECustomMenus* Custom = P ? P->GetCustomMenus() : nullptr;
			if (!Custom) return false;
			if (bOpen && Custom->IsOpen(SamMenuName)) return true;
			const TSharedPtr<const FCEGameData> Data = DataOf(P);
			if (!Data || !Data->HasF4sePlugin(TEXT("ScreenArcherMenu.dll")))
			{
				UE_LOG(LogCommonwealth, Log, TEXT("SAM: the Screen Archer Menu (ScreenArcherMenu.dll) isn't installed"));
				return false;
			}
			if (const FCEFrontEnd* FrontEnd = P->GetFrontEnd(); FrontEnd && FrontEnd->GetScreen() != FCEFrontEnd::EScreen::None) return false;
			if (P->IsPhotoMode()) { UE_LOG(LogCommonwealth, Log, TEXT("SAM: not over Photo Mode")); return false; }
			InstallHooks();
			LoadMenus();
			if (!Custom->Open(SamMenuName, SamMenuName, FlagUsesCursor | FlagUsesMenuContext, 6)) return false;
			bOpen = true;
			bReady = false;
			bTextInput = false;
			bHidden = false;
			CursorOffset = FVector2f::ZeroVector;
			LastTarget = Target();
			const TWeakPtr<FSamMenu> Weak = AsShared();
			// (Until it's ready, an Esc the movie doesn't hear closes it: FCECustomMenus.)
			Custom->SetOnClose(SamMenuName, [Weak]()
			{
				if (const TSharedPtr<FSamMenu> M = Weak.Pin()) M->OnClosed();
			});
			if (FinishOpen(false)) return true;
			// The menu instance may come with a later frame: look again each frame for up to a second.
			const double Since = FPlatformTime::Seconds();
			const uint32 Opening = ++OpenSerial;
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Weak, Since, Opening](float)
			{
				const TSharedPtr<FSamMenu> M = Weak.Pin();
				if (!M || !M->bOpen || M->bReady || M->OpenSerial != Opening) return false;
				const bool bLast = FPlatformTime::Seconds() - Since > 1.0;
				return !M->FinishOpen(bLast) && !bLast;
			}));
			return true;
		}

		/** Gives the movie its code object and opens it, once its menu instance is there; bGiveUp: closes it if it isn't. */
		bool FinishOpen(bool bGiveUp)
		{
			ACEPlayerController* P = PC.Get();
			FCECustomMenus* Custom = P ? P->GetCustomMenus() : nullptr;
			CEUI::As3::FMoviePlayer* Movie = Custom && bOpen ? Custom->GetPlayer(SamMenuName) : nullptr;
			if (!Movie) return false;
			FVm& Vm = Movie->GetVm();
			const FValue Instance = MenuInstance(*Movie);
			if (!Instance.IsObject())
			{
				if (bGiveUp)
				{
					const FValue Root = Movie->GetRoot(), Menu = Movie->GetPath(TEXT("root1.Menu_mc"));
					const FClass* RootClass = Root.IsObject() ? Vm.ClassOf(Root) : nullptr;
					const FClass* MenuClass = Menu.IsObject() ? Vm.ClassOf(Menu) : nullptr;
					Vm.ReportError(TEXT("SAM menu"));
					UE_LOG(LogCommonwealth, Warning, TEXT("SAM: Interface/ScreenArcherMenu.swf has no MenuOpened (root is %s, root1.Menu_mc is %s); closing it"),
						RootClass ? *RootClass->QualifiedName() : TEXT("none"), MenuClass ? *MenuClass->QualifiedName() : TEXT("none"));
					CloseLater();
				}
				return false;
			}
			bReady = true;
			bHostOnlyShown = false;

			const FValue Code = FValue::Object(Vm.NewObject());
			MakeCodeObject(Vm, Code);
			Vm.Set(Instance, TEXT("BGSCodeObj"), Code);

			const TWeakPtr<FSamMenu> Weak = AsShared();
			Custom->SetRawInputHook(SamMenuName, [Weak](const FCECustomMenus::FRawInput& In)
			{
				const TSharedPtr<FSamMenu> M = Weak.Pin();
				return M ? M->Input(In) : false;
			});

			const FValue Opened = FValue::Object(Vm.NewObject());
			Vm.Set(Opened, TEXT("title"), FValue::String(TargetTitle()));
			Vm.Set(Opened, TEXT("swap"), FValue::Bool(bSwapped));
			Vm.Set(Opened, TEXT("widescreen"), FValue::Bool(bWidescreen));
			Vm.Set(Opened, TEXT("listVisible"), FValue::Bool(bListVisible));
			Vm.Set(Opened, TEXT("menuName"), FValue::String(TEXT("Main")));
			if (Saved.IsValid()) Vm.Set(Opened, TEXT("saved"), ToFlash(Vm, Saved));
			CallRoot(TEXT("MenuOpened"), { Opened });
			if (!Player()) return true; // (it closed itself)

			if (UCEScriptSubsystem* S = Host()) S->OnMenuOpenClose(SamMenuName, true);
			if (bTfcOnOpen) StartCamera();
			Poll = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Weak](float)
			{
				const TSharedPtr<FSamMenu> M = Weak.Pin();
				if (!M || !M->bOpen) return false;
				M->PollTarget();
				return true;
			}), 0.5f);
			Frame = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Weak](float DeltaSeconds)
			{
				const TSharedPtr<FSamMenu> M = Weak.Pin();
				if (!M || !M->bOpen) return false;
				M->TickFrame(DeltaSeconds);
				return true;
			}));
			if (!Host())
			{
				const FTickerDelegate ShowLater = FTickerDelegate::CreateLambda([Weak](float)
				{
					if (const TSharedPtr<FSamMenu> M = Weak.Pin()) M->Notify(HostOnlyText);
					return false;
				});
				FTSTicker::GetCoreTicker().AddTicker(ShowLater, 0.2f);
			}
			UE_LOG(LogCommonwealth, Log, TEXT("SAM: open on %s%s"), *LastTarget.ToString(), Host() ? TEXT("") : TEXT(" (client: posing is the host's)"));
			return true;
		}

		void Close()
		{
			ACEPlayerController* P = PC.Get();
			FCECustomMenus* Custom = P ? P->GetCustomMenus() : nullptr;
			if (Custom && Custom->IsOpen(SamMenuName)) Custom->Close(SamMenuName); // (OnClosed runs)
			else if (bOpen) OnClosed();
		}
		void CloseLater()
		{
			const TWeakPtr<FSamMenu> Weak = AsShared();
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Weak](float)
			{
				if (const TSharedPtr<FSamMenu> M = Weak.Pin()) M->Close();
				return false;
			}));
		}

		/** However it closed: the camera, the pause and the input go back. */
		void OnClosed()
		{
			if (!bOpen) return;
			FlushBodyMorphs(); // (a slider let go just before closing still lands)
			bOpen = false;
			bReady = false;
			bTextInput = false;
			bLatentPending = false;
			++LatentSerial;
			FTSTicker::RemoveTicker(Poll);
			Poll.Reset();
			FTSTicker::RemoveTicker(Frame);
			Frame.Reset();
			EndCamera();
			SetPaused(false, false);
			if (UCEScriptSubsystem* S = Host())
			{
				CESam::EndBoneEdit(*S, LastTarget);
				CESam::ClearHistory(*S, LastTarget);
				S->OnMenuOpenClose(SamMenuName, false);
			}
			UE_LOG(LogCommonwealth, Log, TEXT("SAM: closed"));
		}

		void PollTarget()
		{
			const FFormKey Now = Target();
			if (Now == LastTarget) return;
			if (UCEScriptSubsystem* S = Host())
			{
				CESam::EndBoneEdit(*S, LastTarget);
				CESam::ClearHistory(*S, LastTarget);
			}
			LastTarget = Now;
			CEUI::As3::FMoviePlayer* P = Player();
			if (!P) return;
			FVm& Vm = P->GetVm();
			const FValue Update = FValue::Object(Vm.NewObject());
			Vm.Set(Update, TEXT("title"), FValue::String(TargetTitle()));
			Vm.Set(Update, TEXT("updated"), FValue::Bool(true));
			CallRoot(TEXT("ConsoleRefUpdated"), { Update });
		}

		// ------------------------------------------------------------------------------------ keys

		bool KeyIsMenus(uint32 KeyCode)
		{
			// A key the open menu binds itself (its "keys") is the menu's.
			CEUI::As3::FMoviePlayer* P = Player();
			if (!P) return false;
			FVm& Vm = P->GetVm();
			FValue DataClass;
			if (!Vm.FindGlobal(TEXT("Data"), DataClass)) { Vm.ReportError(TEXT("SAM keys")); return false; }
			const FValue MenuData = Vm.Get(DataClass, TEXT("menuData"));
			const FValue Keys = MenuData.IsObject() ? Vm.Get(MenuData, TEXT("keys")) : FValue();
			const bool bBound = Keys.IsObject() && Vm.Has(Keys, FString::FromInt(int32(KeyCode)));
			Vm.ReportError(TEXT("SAM keys"));
			return bBound;
		}

		void SendKey(int32 Code, bool bDown)
		{
			const FValue Args[] = { FValue::Int(Code), FValue::Int(Code) };
			CEUI::As3::FMoviePlayer* P = Player();
			const bool bHas = P && MenuInstance(*P).IsObject();
			CallRoot(bDown ? TEXT("ProcessKeyDown") : TEXT("ProcessKeyUp"), Args);
			if (CVarLogKeys.GetValueOnGameThread())
			{
				UE_LOG(LogCommonwealth, Log, TEXT("SAM keys: -> %s(%d)%s"), bDown ? TEXT("ProcessKeyDown") : TEXT("ProcessKeyUp"), Code, bHas ? TEXT("") : TEXT(" (no menu instance: not sent)"));
			}
		}

		bool Input(const FCECustomMenus::FRawInput& In)
		{
			if (CVarLogKeys.GetValueOnGameThread())
			{
				UE_LOG(LogCommonwealth, Log, TEXT("SAM keys: %s %s code %u%s%s%s"), *In.Key.ToString(), In.bChar ? TEXT("char") : In.bDown ? TEXT("down") : TEXT("up"),
					In.bChar ? In.CharCode : In.KeyCode, In.bRepeat ? TEXT(" repeat") : TEXT(""), bTextInput ? TEXT(" (text input)") : TEXT(""), Player() ? TEXT("") : TEXT(" (no movie)"));
			}
			if (!Player()) return false;
			ACEPlayerController* P = PC.Get();
			if (In.bChar) return !bTextInput; // (typing goes to the movie only while it has a text box open)

			// Mouse buttons: the movie's own click, and its ProcessKeyDown for drags.
			if (In.Key == EKeys::LeftMouseButton || In.Key == EKeys::RightMouseButton || In.Key == EKeys::MiddleMouseButton)
			{
				const int32 Code = BUTTON_LMB + (In.Key == EKeys::RightMouseButton ? 1 : In.Key == EKeys::MiddleMouseButton ? 2 : 0);
				SendKey(Code, In.bDown);
				return false;
			}
			const uint32 K = In.KeyCode ? In.KeyCode : FCECustomMenus::KeyCodeOf(In.Key);
			if (In.Key == EKeys::Escape)
			{
				if (!In.bDown || In.bRepeat) return true;
				// Esc leaves the free camera first (as SAM's fly camera).
				if (bOurCamera && !bTextInput) { EndCamera(); return true; }
				const double Now = FPlatformTime::Seconds();
				const bool bForce = Now - LastEscape < 1.0;
				LastEscape = Now;
				// A broken menu never keeps the player: a second Esc closes it whatever it says.
				const FValue Answer = CallRoot(TEXT("TryClose"), {});
				if (bForce || !Answer.IsBool() || Answer.B) CloseLater();
				else SendKey(KEY_ESCAPE, true);
				return true;
			}
			if (In.Key == EKeys::Tab)
			{
				if (In.bDown && !In.bRepeat) SendKey(INPUT_BACK, true);
				else if (!In.bDown) SendKey(INPUT_BACK, false);
				return true;
			}
			if (bTextInput)
			{
				if (In.Key == EKeys::Enter && In.bDown && !In.bRepeat) { SendKey(KEY_ENTER, true); return true; }
				return false; // (the movie's text box)
			}
			if (In.bCtrl && In.bDown)
			{
				if (In.Key == EKeys::Z) { if (!In.bRepeat) SendKey(In.bShift ? INPUT_REDO : INPUT_UNDO, true); return true; }
				if (In.Key == EKeys::Y) { if (!In.bRepeat) SendKey(INPUT_REDO, true); return true; }
				if (In.Key == EKeys::F) { if (!In.bRepeat) SendKey(INPUT_FILTER, true); return true; }
			}
			// The free camera's keys.
			if (bOurCamera && P)
			{
				const int32 Held = In.Key == EKeys::W ? 0 : In.Key == EKeys::S ? 1 : In.Key == EKeys::A ? 2 : In.Key == EKeys::D ? 3 : INDEX_NONE;
				if (Held != INDEX_NONE) { P->Photo.bHeld[Held] = In.bDown; return true; }
				if (In.Key == EKeys::LeftShift || In.Key == EKeys::RightShift) { P->Photo.bFast = In.bDown; return true; }
			}
			if ((In.Key == EKeys::T || In.Key == EKeys::P) && !KeyIsMenus(K))
			{
				if (In.bDown && !In.bRepeat)
				{
					if (In.Key == EKeys::T) ToggleCamera();
					else SetPaused(!bPausedByUs, true);
				}
				return true;
			}
			const bool bArrow = In.Key == EKeys::Up || In.Key == EKeys::Down || In.Key == EKeys::Left || In.Key == EKeys::Right;
			if (In.bRepeat && !bArrow) return true;
			if (K != 0) SendKey(int32(K), In.bDown);
			return true;
		}

		// ------------------------------------------------------------------------------------ camera and pause

		/** Each frame while open: a stopped world doesn't move the camera (the controller's paused tick doesn't), so the
		 *  free camera's view is updated here. */
		void TickFrame(float DeltaSeconds)
		{
			ACEPlayerController* P = PC.Get();
			UWorld* World = P ? P->GetWorld() : nullptr;
			if (!P || !World) return;
			// Something else ended the camera (Photo Mode's closing) or the pause: what SAM shows follows.
			if (bOurCamera && !P->Photo.bOn)
			{
				bOurCamera = false;
				CallRoot(TEXT("OnFlycamEnd"), {});
			}
			if (bPausedByUs && !World->IsPaused()) bPausedByUs = false;
			if (!bOurCamera) return;
			// Photo Mode's closing puts the player back where its camera started: here, where it is now (SAM's
			// positioning stays).
			if (const APawn* Body = P->GetPawn()) P->Photo.PlayerStart = Body->GetActorTransform();
			if (!World->IsPaused() || P->ShouldPerformFullTickWhenPaused()) return;
			P->UpdateCameraManager(FMath::Min(DeltaSeconds, 0.1f));
		}

		void StartCamera()
		{
			ACEPlayerController* P = PC.Get();
			if (!P || bOurCamera || !bReady) return; // (only with the menu: it's what ends it)
			if (P->IsPhotoMode()) { Notify(TEXT("Photo Mode has the camera")); return; }
			// Photo Mode's free camera (CEPhotoMode.cpp: the view, WASD in TickPhotoMode), without its menu or looks.
			ACEPlayerController::FPhotoModeState State;
			State.bOn = true;
			State.bDof = false;
			if (P->PlayerCameraManager)
			{
				State.Location = P->PlayerCameraManager->GetCameraLocation();
				State.Rotation = P->PlayerCameraManager->GetCameraRotation();
				State.Fov = State.DefaultFov = P->PlayerCameraManager->GetFOVAngle();
			}
			State.Rotation = State.Rotation.GetNormalized();
			State.Rotation.Roll = 0.0;
			if (const APawn* Body = P->GetPawn()) State.PlayerStart = Body->GetActorTransform();
			P->Photo = State;
			bOurCamera = true;
			P->SetTickableWhenPaused(true); // (a controller's default, which Photo Mode's closing clears: WASD while paused)
			CallRoot(TEXT("OnFlycamStart"), {});
		}
		void EndCamera()
		{
			ACEPlayerController* P = PC.Get();
			if (!bOurCamera) return;
			bOurCamera = false;
			if (P) P->Photo = ACEPlayerController::FPhotoModeState(); // (off, nothing held)
			CallRoot(TEXT("OnFlycamEnd"), {});
		}
		void ToggleCamera()
		{
			if (bOurCamera) EndCamera();
			else StartCamera();
		}
		/** The camera to change (the free camera, started if it isn't on). */
		ACEPlayerController::FPhotoModeState* Camera()
		{
			if (!bOurCamera) StartCamera();
			ACEPlayerController* P = PC.Get();
			return bOurCamera && P ? &P->Photo : nullptr;
		}

		void SetPaused(bool bPause, bool bTell)
		{
			ACEPlayerController* P = PC.Get();
			if (!P || bPause == bPausedByUs || (bPause && !bReady)) return; // (pausing only with the menu open)
			if (bPause && !Alone(*P))
			{
				if (bTell) Notify(TEXT("Pausing is for a game of one"));
				return;
			}
			if (bPause) P->SetTickableWhenPaused(true);
			bPausedByUs = bPause;
			UGameplayStatics::SetGamePaused(P, bPause);
		}

		// ------------------------------------------------------------------------------------ the code object

		/** (menu, vm, arguments) -> result. */
		using FSamNative = TFunction<FValue(FSamMenu&, FVm&, TArrayView<const FValue>)>;
		/** (menu, vm, the host's scripts, the target, arguments) -> result. */
		using FHostNative = TFunction<FValue(FSamMenu&, FVm&, UCEScriptSubsystem&, FFormKey, TArrayView<const FValue>)>;

		void Def(FVm& Vm, const FValue& Code, const FString& Name, FSamNative Fn)
		{
			const TWeakPtr<FSamMenu> Weak = AsShared();
			Vm.Set(Code, Name, FValue::Object(Vm.NewNative(Name, [Weak, Fn = MoveTemp(Fn)](FVm& V, const FValue&, TArrayView<const FValue> Args) -> FValue
			{
				const TSharedPtr<FSamMenu> M = Weak.Pin();
				if (!M) return SamError(V, TEXT("$SAM_SamFunctionMissing"));
				return Fn(*M, V, Args);
			})));
		}
		/** A posing function: the host's (a client's menu answers that it's the host's). */
		void DefHost(FVm& Vm, const FValue& Code, const FString& Name, FHostNative Fn)
		{
			Def(Vm, Code, Name, [Fn = MoveTemp(Fn)](FSamMenu& M, FVm& V, TArrayView<const FValue> Args) -> FValue
			{
				UCEScriptSubsystem* S = M.Host();
				if (!S) return SamError(V, HostOnlyText);
				return Fn(M, V, *S, M.Target(), Args);
			});
		}

		/** Every sam function the menus name that isn't done here: "not supported". */
		void AddStubs(FVm& Vm, const FValue& Code)
		{
			for (const FString& Name : SamNames)
			{
				if (Vm.Has(Code, Name)) continue;
				Def(Vm, Code, Name, [Name](FSamMenu& M, FVm& V, TArrayView<const FValue>)
				{
					M.LogOnce(Name, TEXT("isn't supported yet"));
					return SamError(V, M.NotSupportedText());
				});
			}
		}

		void InstallHooks();
		void MakeCodeObject(FVm& Vm, const FValue& Code);
	};

	TSharedPtr<FSamMenu> GSam;

	FSamMenu& Sam()
	{
		if (!GSam) GSam = MakeShared<FSamMenu>();
		return *GSam;
	}
}

// ------------------------------------------------------------------------------------------------ hooks

namespace
{
	void FSamMenu::InstallHooks()
	{
		UCEScriptSubsystem* S = Host();
		if (!S || HookedOn.Get() == S) return;
		HookedOn = S;
		const TWeakPtr<FSamMenu> Weak = AsShared();
		S->SamMenuCommand = [Weak](const FString& Command, const FString& Arg)
		{
			const TSharedPtr<FSamMenu> Menu = Weak.Pin();
			if (!Menu) return;
			const FString C = Command.ToLower();
			if (C == TEXT("toggle")) { if (Menu->bOpen) Menu->CloseLater(); else Menu->Open(); }
			else if (C == TEXT("open"))
			{
				if (!Menu->bOpen) Menu->Open();
				if (!Arg.IsEmpty() && Menu->bOpen) Menu->PushMenuLater(Arg);
			}
			else if (C == TEXT("close")) Menu->CloseLater();
			else if (C == TEXT("reregister")) Menu->ReloadMenus();
			else if (C == TEXT("reload")) Menu->CallRoot(TEXT("ReloadMenu"), {});
			else if (C == TEXT("push")) Menu->PushMenuLater(Arg);
			else if (C == TEXT("pop")) Menu->CallRoot(TEXT("PopMenu"), {});
			else if (C == TEXT("popto")) Menu->CallRoot(TEXT("PopMenuTo"), { FValue::String(Arg) });
			else if (C == TEXT("notify")) Menu->Notify(Arg);
			else if (C == TEXT("log")) { UE_LOG(LogCommonwealth, Log, TEXT("SAM: %s"), *Arg); }
			else if (C == TEXT("title")) Menu->Latent(RESULT_TITLE, FValue::String(Arg));
			else if (C == TEXT("error")) Menu->Latent(RESULT_ERROR, FValue::String(Arg));
			else if (C == TEXT("success")) Menu->Latent(RESULT_SUCCESS, FValue::String(Arg));
			// (The camera, pause and alignment are the open menu's: it's what gives them back.)
			else if ((C == TEXT("flycam") || C == TEXT("pause") || C == TEXT("alignment") || C == TEXT("flycamroll")) && !Menu->bReady)
			{
				UE_LOG(LogCommonwealth, Log, TEXT("SAM: %s needs the menu open"), *Command);
			}
			else if (C == TEXT("flycam")) Menu->ToggleCamera();
			else if (C == TEXT("pause")) Menu->SetPaused(!Menu->bPausedByUs, true);
			else if (C == TEXT("alignment"))
			{
				Menu->bSwapped = !Menu->bSwapped;
				if (CEUI::As3::FMoviePlayer* P = Menu->Player())
				{
					const FValue Instance = MenuInstance(*P);
					if (Instance.IsObject()) P->GetVm().Set(Instance, TEXT("swapped"), FValue::Bool(Menu->bSwapped));
					Menu->CallRoot(TEXT("UpdateAlignment"), {});
				}
			}
			else if (C == TEXT("flycamroll"))
			{
				if (ACEPlayerController::FPhotoModeState* Cam = Menu->Camera()) Cam->Roll = FMath::DegreesToRadians(FCString::Atof(*Arg));
			}
			else UE_LOG(LogCommonwealth, Log, TEXT("SAM: menu command %s (%s) isn't done"), *Command, *Arg);
		};
		S->SamLatentReply = [Weak](int32 Type, const TArray<FString>& Names, const TArray<FScriptValue>& Replies)
		{
			const TSharedPtr<FSamMenu> Menu = Weak.Pin();
			CEUI::As3::FMoviePlayer* P = Menu ? Menu->Player() : nullptr;
			if (!P || !Menu->bLatentPending) return; // (nothing waits on it)
			Menu->bLatentPending = false;
			FVm& Vm = P->GetVm();
			UCEScriptSubsystem* Scripts = Menu->Host();
			TArray<FValue> NameValues, ItemValues;
			for (const FString& N : Names) NameValues.Add(FValue::String(N));
			for (const FScriptValue& V : Replies) ItemValues.Add(FCECustomMenus::ScriptToFlash(Vm, V, Scripts));
			FValue Result;
			if (Type == RESULT_ITEMS) Result = SamItems(Vm, NameValues, ItemValues);
			else if (Type == RESULT_NAMES) Result = MakeResult(Vm, RESULT_NAMES, FValue::Object(Vm.NewArray(NameValues)));
			else Result = MakeResult(Vm, RESULT_VALUES, FValue::Object(Vm.NewArray(ItemValues)));
			Menu->CallRoot(TEXT("LatentCallback"), { Result });
		};
	}
}

// ------------------------------------------------------------------------------------------------ the code object

namespace
{
	/** A bone's transform as the bone page's rows: RotX, RotY, RotZ (degrees), PosX, PosY, PosZ, Scale. */
	float AxisOf(const FCESafTransform& T, int32 Row)
	{
		switch (Row)
		{
		case 0: return T.Roll;
		case 1: return T.Pitch;
		case 2: return T.Yaw;
		case 3: return T.Position.X;
		case 4: return T.Position.Y;
		case 5: return T.Position.Z;
		case 6: return T.Scale;
		default: return 0.f;
		}
	}
	void SetAxis(FCESafTransform& T, int32 Row, float V)
	{
		switch (Row)
		{
		case 0: T.Roll = V; break;
		case 1: T.Pitch = V; break;
		case 2: T.Yaw = V; break;
		case 3: T.Position.X = V; break;
		case 4: T.Position.Y = V; break;
		case 5: T.Position.Z = V; break;
		case 6: T.Scale = FMath::Max(0.f, V); break;
		default: break;
		}
	}
	float Wrap180(float Degrees) { return float(FRotator::NormalizeAxis(double(Degrees))); }

	FString StemOf(const FString& Path)
	{
		FString P = Path;
		P.ReplaceInline(TEXT("\\"), TEXT("/"));
		return FPaths::GetBaseFilename(P);
	}

	FValue FolderItem(FVm& Vm, const FString& Name, bool bFolder, const FString& Path)
	{
		const FValue O = FValue::Object(Vm.NewObject());
		Vm.Set(O, TEXT("name"), FValue::String(Name));
		Vm.Set(O, TEXT("folder"), FValue::Bool(bFolder));
		Vm.Set(O, TEXT("path"), FValue::String(Path));
		return O;
	}

	void FSamMenu::MakeCodeObject(FVm& Vm, const FValue& Code)
	{
		using FArgs = TArrayView<const FValue>;

		// ---------------------------------------------------------------- the movie's own needs

		Def(Vm, Code, TEXT("GetMenu"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			M.LoadMenus();
			const FString Name = V.ToString(ArgOf(Args, 0));
			const TSharedPtr<FJsonValue>* Menu = M.Menus.Find(Name.ToLower());
			if (!Menu) return SamError(V, TEXT("$SAM_MenuMissingError"));
			return MakeResult(V, RESULT_MENU, ToFlash(V, *Menu));
		});
		Def(Vm, Code, TEXT("GetFolder"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			const FString Path = V.ToString(ArgOf(Args, 0));
			FString Ext = ArgOf(Args, 1).IsString() ? ArgOf(Args, 1).S : FString();
			const FString Folder = DataFolder(Path);
			TArray<FValue> List;
			const bool bPoses = Folder == TEXT("f4se/plugins/saf/poses/");
			const bool bAdjustments = Folder == TEXT("f4se/plugins/saf/adjustments/");
			if (bPoses || bAdjustments)
			{
				// The engine's lists: the data's files and the ones saved under Saved/Setups/<setup>/SAF.
				if (const UCEScriptSubsystem* S = M.Host())
				{
					const TArray<CESam::FPoseFile> Files = bPoses ? CESam::PoseFiles(*S) : CESam::AdjustmentFiles(*S, Path);
					for (const CESam::FPoseFile& F : Files) List.Add(FolderItem(V, StemOf(F.Label.IsEmpty() ? F.Path : F.Label), false, F.Path));
				}
				return MakeResult(V, RESULT_FOLDER, FValue::Object(V.NewArray(List)));
			}
			const TSharedPtr<const FCEGameData> Data = DataOf(M.GetPC());
			if (Data && !Folder.IsEmpty())
			{
				TSet<FString> Folders;
				for (const FString& File : Data->GetVfs().FindPaths(Folder, Ext.ToLower()))
				{
					const FString Rest = File.Mid(Folder.Len());
					int32 Slash = INDEX_NONE;
					if (Rest.FindChar('/', Slash))
					{
						const FString Sub = Rest.Left(Slash);
						if (!Folders.Contains(Sub))
						{
							Folders.Add(Sub);
							FString SubPath = TEXT("Data/") + Folder + Sub;
							SubPath.ReplaceInline(TEXT("/"), TEXT("\\"));
							List.Add(FolderItem(V, Sub, true, SubPath));
						}
						continue;
					}
					FString FullPath = TEXT("Data/") + File;
					FullPath.ReplaceInline(TEXT("/"), TEXT("\\"));
					List.Add(FolderItem(V, StemOf(File), false, FullPath));
				}
			}
			// BodySlide presets saved from the menu (Saved/Setups/<setup>/BodySlide/SliderPresets) after the data's.
			if (Folder == TEXT("tools/bodyslide/sliderpresets/"))
			{
				for (const FString& File : CESam::SavedBodySlidePresets()) List.Add(FolderItem(V, StemOf(File), false, File));
			}
			return MakeResult(V, RESULT_FOLDER, FValue::Object(V.NewArray(List)));
		});
		Def(Vm, Code, TEXT("GetPathStem"), [](FSamMenu&, FVm& V, FArgs Args) { return SamText(V, StemOf(V.ToString(ArgOf(Args, 0)))); });
		Def(Vm, Code, TEXT("GetPathRelative"), [](FSamMenu&, FVm& V, FArgs Args)
		{
			FString Path = V.ToString(ArgOf(Args, 0)), Root = V.ToString(ArgOf(Args, 1));
			const FString Ext = ArgOf(Args, 2).IsString() ? ArgOf(Args, 2).S : FString();
			Path.ReplaceInline(TEXT("/"), TEXT("\\"));
			Root.ReplaceInline(TEXT("/"), TEXT("\\"));
			if (!Root.IsEmpty() && Path.StartsWith(Root, ESearchCase::IgnoreCase)) Path.RightChopInline(Root.Len());
			while (Path.StartsWith(TEXT("\\"))) Path.RightChopInline(1);
			if (!Ext.IsEmpty() && Path.EndsWith(Ext, ESearchCase::IgnoreCase)) Path.LeftChopInline(Ext.Len());
			return SamText(V, Path);
		});
		Def(Vm, Code, TEXT("FilterMenu"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			const FString Filter = V.ToString(ArgOf(Args, 1));
			TArray<FValue> Matches;
			if (FObject* O = ArgOf(Args, 0).AsObject(); O && O->Kind == EKind::Array)
			{
				const TArray<FValue>& Rows = static_cast<FArray*>(O)->Items;
				for (int32 i = 0; i < Rows.Num(); ++i)
				{
					if (Filter.IsEmpty() || M.Translate(V.ToString(Rows[i])).Contains(Filter, ESearchCase::IgnoreCase)) Matches.Add(FValue::Int(i));
				}
			}
			return FValue::Object(V.NewArray(Matches));
		});
		Def(Vm, Code, TEXT("AllowTextInput"), [](FSamMenu& M, FVm&, FArgs Args) { M.bTextInput = FVm::ToBoolean(ArgOf(Args, 0)); return FValue(); });
		Def(Vm, Code, TEXT("CloseMenu"), [](FSamMenu& M, FVm&, FArgs) { M.CloseLater(); return FValue(); });
		Def(Vm, Code, TEXT("SaveState"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			int32 Budget = 200000;
			M.Saved = ArgOf(Args, 0).IsObject() ? FromFlash(V, ArgOf(Args, 0), 0, Budget) : nullptr;
			return FValue();
		});
		Def(Vm, Code, TEXT("ClearState"), [](FSamMenu& M, FVm&, FArgs) { M.Saved.Reset(); return FValue(); });
		const FSamNative CursorPosition = [](FSamMenu& M, FVm& V, FArgs)
		{
			CEUI::As3::FMoviePlayer* P = M.Player();
			const FVector2f At = (P ? P->GetMousePosition() : FVector2f::ZeroVector) + M.CursorOffset;
			const FValue XY[] = { FValue::Number(At.X), FValue::Number(At.Y) };
			return SamValues(V, XY);
		};
		Def(Vm, Code, TEXT("InitCursorPosition"), CursorPosition);
		Def(Vm, Code, TEXT("GetCursorPosition"), CursorPosition);
		Def(Vm, Code, TEXT("SetCursorPosition"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			// (No warping the system cursor: where the movie thinks it is, from where it is now.)
			CEUI::As3::FMoviePlayer* P = M.Player();
			const FVector2f Now = P ? P->GetMousePosition() : FVector2f::ZeroVector;
			M.CursorOffset = FVector2f(float(V.ToNumber(ArgOf(Args, 0))), float(V.ToNumber(ArgOf(Args, 1)))) - Now;
			return FValue();
		});
		Def(Vm, Code, TEXT("SetCursorVisible"), [](FSamMenu& M, FVm&, FArgs Args)
		{
			if (ACEPlayerController* P = M.GetPC()) P->SetShowMouseCursor(FVm::ToBoolean(ArgOf(Args, 0)));
			return FValue();
		});
		Def(Vm, Code, TEXT("ToggleMenus"), [](FSamMenu& M, FVm& V, FArgs)
		{
			M.bHidden = !M.bHidden;
			return FValue::Bool(M.bHidden);
		});
		Def(Vm, Code, TEXT("GetButtonData"), [](FSamMenu&, FVm&, FArgs) { return FValue(); }); // (the movie's own hints)
		Def(Vm, Code, TEXT("PlaySound"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			if (UCEAudioSubsystem* Audio = M.GetPC() ? UCEAudioSubsystem::Get(M.GetPC()) : nullptr) Audio->PlayEditorId(V.ToString(ArgOf(Args, 0)));
			return FValue();
		});
		// The bone overlay and rotate gizmo aren't drawn (stage 1): they say they are.
		Def(Vm, Code, TEXT("SetWidget"), [](FSamMenu&, FVm& V, FArgs) { return SamSuccess(V); });
		Def(Vm, Code, TEXT("SelectNodeMarker"), [](FSamMenu&, FVm& V, FArgs) { return SamSuccess(V); });
		Def(Vm, Code, TEXT("UnselectNodeMarker"), [](FSamMenu&, FVm& V, FArgs) { return SamSuccess(V); });
		Def(Vm, Code, TEXT("ClearBoneEdit"), [](FSamMenu&, FVm& V, FArgs) { return SamSuccess(V); });
		Def(Vm, Code, TEXT("SetBoneName"), [](FSamMenu&, FVm& V, FArgs) { return SamSuccess(V); });
		Def(Vm, Code, TEXT("GetBoneInit"), [](FSamMenu&, FVm& V, FArgs Args) { return FValue::String(V.ToString(ArgOf(Args, 0))); });
		Def(Vm, Code, TEXT("ToggleNodeName"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			// BoneEdit's Pose / Offset toggle: the bone's offset node (SAM/Menus "Offset" nodes) and back; the same name
			// when it has none.
			const FString Bone = V.ToString(ArgOf(Args, 0));
			const UCEScriptSubsystem* S = M.Host();
			if (!S) return FValue::String(Bone);
			const FFormKey T = CESam::Target(*S);
			const TArray<FString> Offsets = CESam::OffsetNodes(*S, T);
			if (CESam::IsOffsetNode(*S, T, Bone))
			{
				for (const TCHAR* Suffix : { TEXT("_Offset"), TEXT("Offset"), TEXT("_offset") })
				{
					if (Bone.EndsWith(Suffix, ESearchCase::IgnoreCase)) return FValue::String(Bone.LeftChop(FCString::Strlen(Suffix)));
				}
				return FValue::String(Bone);
			}
			const FString* Exact = Offsets.FindByPredicate([&](const FString& O) { return O.Equals(Bone + TEXT("_Offset"), ESearchCase::IgnoreCase); });
			if (!Exact) Exact = Offsets.FindByPredicate([&](const FString& O) { return O.StartsWith(Bone, ESearchCase::IgnoreCase) && O.Len() > Bone.Len(); });
			return FValue::String(Exact ? *Exact : Bone);
		});
		Def(Vm, Code, TEXT("GetNodeIsOffset"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			const UCEScriptSubsystem* S = M.Host();
			return FValue::Bool(S && CESam::IsOffsetNode(*S, CESam::Target(*S), V.ToString(ArgOf(Args, 0))));
		});
		Def(Vm, Code, TEXT("GetLightVisible"), [](FSamMenu&, FVm&, FArgs) { return FValue::Bool(false); });
		Def(Vm, Code, TEXT("GetAllLightsVisible"), [](FSamMenu&, FVm&, FArgs) { return FValue::Bool(false); });
		Def(Vm, Code, TEXT("ToggleLightVisible"), [](FSamMenu&, FVm&, FArgs) { return FValue::Bool(false); });
		Def(Vm, Code, TEXT("ToggleAllLightsVisible"), [](FSamMenu&, FVm&, FArgs) { return FValue::Bool(false); });
		Def(Vm, Code, TEXT("GetConflictingHotkeys"), [](FSamMenu&, FVm&, FArgs) { return FValue::Null(); });
		for (const TCHAR* Unsupported : { TEXT("SetHotkey"), TEXT("GetSkeletonAdjustments"), TEXT("ResetSkeletonAdjustment"), TEXT("LoadSkeletonAdjustment"),
			TEXT("RemoveEquipment"), TEXT("RemoveAllEquipment"), TEXT("MergeAdjustmentDown"), TEXT("AddPoseFavorite"), TEXT("AddIdleFavorite"),
			TEXT("SaveCameraFile"), TEXT("LoadCameraPath"), TEXT("SetPositioningOption") })
		{
			Def(Vm, Code, Unsupported, [](FSamMenu& M, FVm& V, FArgs) { return SamError(V, M.NotSupportedText()); });
		}

		// ---------------------------------------------------------------- options

		Def(Vm, Code, TEXT("GetOptions"), [](FSamMenu& M, FVm& V, FArgs)
		{
			// One value a row of the Options page: its checkboxes as kept, its list rows none.
			TArray<FValue> Out;
			const TSharedPtr<FJsonValue>* Menu = M.Menus.Find(TEXT("options"));
			const TSharedPtr<FJsonObject> Obj = Menu && (*Menu)->Type == EJson::Object ? (*Menu)->AsObject() : nullptr;
			const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
			if (Obj && Obj->TryGetArrayField(TEXT("items"), Rows) && Rows)
			{
				for (int32 i = 0; i < Rows->Num(); ++i)
				{
					const TSharedPtr<FJsonValue>& Row = (*Rows)[i];
					double Type = 0;
					const bool bCheckbox = Row.IsValid() && Row->Type == EJson::Object && Row->AsObject()->TryGetNumberField(TEXT("type"), Type) && Type == 3.0;
					if (!bCheckbox) { Out.Add(FValue::Null()); continue; }
					bool bOn = M.Options.FindRef(i);
					if (i == 1) bOn = M.bSwapped;
					if (i == 2) bOn = M.bWidescreen;
					if (i == 3) bOn = M.bTfcOnOpen;
					Out.Add(FValue::Bool(bOn));
				}
			}
			return SamValues(V, Out);
		});
		Def(Vm, Code, TEXT("SetOption"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			const int32 Index = V.ToInt(ArgOf(Args, 0));
			const bool bOn = FVm::ToBoolean(ArgOf(Args, 1));
			M.Options.Add(Index, bOn);
			if (Index == 1) M.bSwapped = bOn;
			if (Index == 2) M.bWidescreen = bOn;
			if (Index == 3) M.bTfcOnOpen = bOn;
			return SamSuccess(V);
		});
		Def(Vm, Code, TEXT("UpdateConfig"), [](FSamMenu&, FVm& V, FArgs) { return SamSuccess(V); });
		Def(Vm, Code, TEXT("GetAdjustmentOptions"), [](FSamMenu& M, FVm& V, FArgs)
		{
			const FValue Row[] = { FValue::Bool(M.bListVisible), FValue::Bool(false), FValue::Bool(false) };
			return SamValues(V, Row);
		});
		Def(Vm, Code, TEXT("SetAdjustmentOption"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			if (V.ToInt(ArgOf(Args, 0)) != 0) return SamError(V, M.NotSupportedText()); // (the overlay and gizmo aren't drawn)
			M.bListVisible = FVm::ToBoolean(ArgOf(Args, 1));
			M.SetLocal(TEXT("listVisible"), FValue::Bool(M.bListVisible));
			return SamSuccess(V);
		});
		Def(Vm, Code, TEXT("GetPositioningOptions"), [](FSamMenu&, FVm& V, FArgs)
		{
			const FValue Row[] = { FValue::Bool(false), FValue::Bool(false) };
			return SamValues(V, Row);
		});
		Def(Vm, Code, TEXT("GetExtensions"), [](FSamMenu& M, FVm& V, FArgs)
		{
			M.LoadMenus();
			TArray<FValue> Names, Pages;
			for (int32 i = 0; i < M.ExtensionMenus.Num(); ++i) { Names.Add(FValue::String(M.ExtensionNames[i])); Pages.Add(FValue::String(M.ExtensionMenus[i])); }
			return SamItems(V, Names, Pages);
		});
		Def(Vm, Code, TEXT("LoadExtension"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			const FString Menu = V.ToString(ArgOf(Args, 1));
			if (!M.Menus.Contains(Menu.ToLower())) return SamError(V, TEXT("$SAM_MenuMissingError"));
			M.PushMenuLater(Menu);
			return SamSuccess(V);
		});

		// ---------------------------------------------------------------- camera (the viewer's own)

		Def(Vm, Code, TEXT("IsFreeCamera"), [](FSamMenu& M, FVm&, FArgs) { return FValue::Bool(M.bOurCamera); });
		Def(Vm, Code, TEXT("UpdateCameraZoom"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			ACEPlayerController* P = M.GetPC();
			if (!M.bOurCamera || !P) return SamSuccess(V);
			P->Photo.Location += P->Photo.Rotation.Vector() * (V.ToNumber(ArgOf(Args, 0)) * 10.0);
			return SamSuccess(V);
		});
		Def(Vm, Code, TEXT("UpdateCameraRotation"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			ACEPlayerController* P = M.GetPC();
			if (!M.bOurCamera || !P) return SamSuccess(V);
			P->Photo.Rotation.Yaw = FRotator::NormalizeAxis(P->Photo.Rotation.Yaw + V.ToNumber(ArgOf(Args, 0)) * 0.15);
			P->Photo.Rotation.Pitch = FMath::Clamp(P->Photo.Rotation.Pitch - V.ToNumber(ArgOf(Args, 1)) * 0.15, -89.0, 89.0);
			return SamSuccess(V);
		});
		Def(Vm, Code, TEXT("UpdateCameraPan"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			ACEPlayerController* P = M.GetPC();
			if (!M.bOurCamera || !P) return SamSuccess(V);
			const FRotationMatrix Axes(P->Photo.Rotation);
			P->Photo.Location += Axes.GetUnitAxis(EAxis::Y) * (-V.ToNumber(ArgOf(Args, 0)) * 0.3) + Axes.GetUnitAxis(EAxis::Z) * (V.ToNumber(ArgOf(Args, 1)) * 0.3);
			return SamSuccess(V);
		});
		Def(Vm, Code, TEXT("GetCamera"), [](FSamMenu& M, FVm& V, FArgs)
		{
			const ACEPlayerController* P = M.GetPC();
			TArray<FValue> Row;
			if (M.bOurCamera && P)
			{
				const ACEPlayerController::FPhotoModeState& C = P->Photo;
				Row = { FValue::Number(C.Location.X / GameUnitCm), FValue::Number(C.Location.Y / GameUnitCm), FValue::Number(C.Location.Z / GameUnitCm),
					FValue::Number(FMath::Fmod(C.Rotation.Yaw + 360.0, 360.0)), FValue::Number(C.Rotation.Pitch), FValue::Number(FMath::RadiansToDegrees(C.Roll)),
					FValue::Number(C.Fov) };
			}
			else
			{
				const APlayerCameraManager* Cam = P ? P->PlayerCameraManager.Get() : nullptr;
				const FVector L = Cam ? Cam->GetCameraLocation() : FVector::ZeroVector;
				const FRotator R = Cam ? Cam->GetCameraRotation() : FRotator::ZeroRotator;
				Row = { FValue::Number(L.X / GameUnitCm), FValue::Number(L.Y / GameUnitCm), FValue::Number(L.Z / GameUnitCm),
					FValue::Number(FMath::Fmod(R.Yaw + 360.0, 360.0)), FValue::Number(FRotator::NormalizeAxis(R.Pitch)), FValue::Number(0.0),
					FValue::Number(Cam ? Cam->GetFOVAngle() : 70.f) };
			}
			for (int32 i = 0; i < 6; ++i) Row.Add(FValue::Null()); // (the save / load state rows)
			return SamValues(V, Row);
		});
		Def(Vm, Code, TEXT("SetCamera"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			ACEPlayerController::FPhotoModeState* C = M.Camera();
			if (!C) return SamError(V, TEXT("No free camera"));
			const int32 Row = V.ToInt(ArgOf(Args, 0));
			const double Value = V.ToNumber(ArgOf(Args, 1));
			switch (Row)
			{
			case 0: C->Location.X += Value * GameUnitCm; break; // (touch rows: how far it moved)
			case 1: C->Location.Y += Value * GameUnitCm; break;
			case 2: C->Location.Z += Value * GameUnitCm; break;
			case 3: C->Rotation.Yaw = Value; break;
			case 4: C->Rotation.Pitch = FMath::Clamp(Value, -89.0, 89.0); break;
			case 5: C->Roll = FMath::DegreesToRadians(float(Value)); break;
			case 6: C->Fov = FMath::Clamp(float(Value), 1.f, 160.f); break;
			default: break;
			}
			return SamSuccess(V);
		});
		Def(Vm, Code, TEXT("SaveCameraState"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			const int32 Slot = V.ToInt(ArgOf(Args, 0)) - 7;
			ACEPlayerController::FPhotoModeState* C = M.Camera();
			if (!C || Slot < 0 || Slot >= 3) return SamError(V, TEXT("No free camera"));
			M.CameraStates[Slot] = { true, C->Location, C->Rotation, C->Fov, C->Roll };
			return SamSuccess(V);
		});
		Def(Vm, Code, TEXT("LoadCameraState"), [](FSamMenu& M, FVm& V, FArgs Args)
		{
			const int32 Slot = V.ToInt(ArgOf(Args, 0)) - 10;
			if (Slot < 0 || Slot >= 3 || !M.CameraStates[Slot].bSet) return SamError(V, TEXT("Nothing saved there"));
			ACEPlayerController::FPhotoModeState* C = M.Camera();
			if (!C) return SamError(V, TEXT("No free camera"));
			const FCameraState& State = M.CameraStates[Slot];
			C->Location = State.Location;
			C->Rotation = State.Rotation;
			C->Fov = State.Fov;
			C->Roll = State.Roll;
			return SamSuccess(V);
		});

		// ---------------------------------------------------------------- Papyrus (form and global functions)

		const auto CallPapyrus = [](FSamMenu& M, FVm& V, const FString& Script, const FFormKey& Self, const FString& Function, const FValue& ArgArray, int32 TimeoutMs) -> FValue
		{
			UCEScriptSubsystem* S = M.Host();
			if (!S) return SamError(V, HostOnlyText);
			TArray<FScriptValue> CallArgs;
			if (FObject* O = ArgArray.AsObject(); O && O->Kind == EKind::Array)
			{
				for (const FValue& A : static_cast<FArray*>(O)->Items) CallArgs.Add(FCECustomMenus::FlashToScript(V, A, S));
			}
			const uint32 Serial = ++M.LatentSerial;
			M.bLatentPending = true;
			const TWeakPtr<FSamMenu> Weak = M.AsShared();
			const bool bStarted = S->CallForMenu(Script, Function, Self, MoveTemp(CallArgs), FMath::Max(TimeoutMs, 100) / 1000.f,
				[Weak, Serial](bool bOk, const FScriptValue& Result)
			{
				const TSharedPtr<FSamMenu> Menu = Weak.Pin();
				// (Nothing waiting: the script answered with SAM.SetItems / SetValues / SetNames... itself, or the menu
				// closed or made another call since.)
				if (!Menu || Serial != Menu->LatentSerial || !Menu->bLatentPending) return;
				Menu->bLatentPending = false;
				CEUI::As3::FMoviePlayer* P = Menu->Player();
				if (!P) return;
				FVm& Vm = P->GetVm();
				if (!bOk) { Menu->Latent(RESULT_ERROR, FValue::String(TEXT("Papyrus has timed out"))); return; }
				if (Result.Type == FScriptValue::EType::Array) Menu->Latent(RESULT_VALUES, FCECustomMenus::ScriptToFlash(Vm, Result, Menu->Host()));
				else Menu->Latent(RESULT_SUCCESS, FValue::Bool(true));
			});
			if (!bStarted)
			{
				M.bLatentPending = false;
				return SamError(V, FString::Printf(TEXT("No Papyrus function %s"), *Function));
			}
			return MakeResult(V, RESULT_WAITING, FValue::Null());
		};
		Def(Vm, Code, TEXT("CallPapyrusForm"), [CallPapyrus](FSamMenu& M, FVm& V, FArgs Args)
		{
			// func.id as compiled: "Mod.esp|1D162".
			FString Mod, Id;
			V.ToString(ArgOf(Args, 0)).Split(TEXT("|"), &Mod, &Id);
			const uint32 Local = uint32(FCString::Strtoui64(*Id, nullptr, 16));
			if (Mod.IsEmpty()) return SamError(V, TEXT("No form for the function"));
			const FString Function = V.ToString(ArgOf(Args, 1));
			const int32 Timeout = M.Timeouts.FindRef((V.ToString(ArgOf(Args, 0)) + TEXT("|") + Function).ToLower());
			return CallPapyrus(M, V, FString(), FFormKey(FName(*Mod), Local), Function, ArgOf(Args, 2), Timeout > 0 ? Timeout : 1000);
		});
		Def(Vm, Code, TEXT("CallPapyrusGlobal"), [CallPapyrus](FSamMenu& M, FVm& V, FArgs Args)
		{
			const FString Script = V.ToString(ArgOf(Args, 0)), Function = V.ToString(ArgOf(Args, 1));
			const int32 Timeout = M.Timeouts.FindRef((Script + TEXT("|") + Function).ToLower());
			return CallPapyrus(M, V, Script, FFormKey(), Function, ArgOf(Args, 2), Timeout > 0 ? Timeout : 1000);
		});

		// ---------------------------------------------------------------- adjustments (host)

		DefHost(Vm, Code, TEXT("GetAdjustments"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			TArray<FValue> Names, Handles;
			for (const CESam::FAdjustmentRow& Row : CESam::Adjustments(S, T)) { Names.Add(FValue::String(Row.Name)); Handles.Add(FValue::Int(Row.Handle)); }
			return SamItems(V, Names, Handles);
		});
		DefHost(Vm, Code, TEXT("NewAdjustment"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			const FString Name = FString::Printf(TEXT("New Adjustment %d"), ++M.NewCount);
			return CESam::NewAdjustment(S, T, Name) ? SamSuccess(V) : SamError(V, TEXT("Couldn't make an adjustment"));
		});
		DefHost(Vm, Code, TEXT("RemoveAdjustment"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			return CESam::RemoveAdjustment(S, T, V.ToInt(FromEnd(Args, 0))) ? SamSuccess(V) : SamError(V, TEXT("No such adjustment"));
		});
		DefHost(Vm, Code, TEXT("MoveAdjustment"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			return FValue::Bool(CESam::MoveAdjustment(S, T, V.ToInt(ArgOf(Args, 0)), FVm::ToBoolean(ArgOf(Args, 1)) ? 1 : -1));
		});
		DefHost(Vm, Code, TEXT("GetAdjustmentScale"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const int32 Handle = V.ToInt(FromEnd(Args, 0));
			float Scale = 1.f;
			for (const CESam::FAdjustmentRow& Row : CESam::Adjustments(S, T)) if (Row.Handle == Handle) Scale = Row.Scale;
			const FValue Row[] = { FValue::Int(FMath::RoundToInt(Scale * 100.f)), FValue::Null(), FValue::Null(), FValue::Null(), FValue::Null(), FValue::Null() };
			return SamValues(V, Row);
		});
		DefHost(Vm, Code, TEXT("SetAdjustmentScale"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			if (V.ToInt(ArgOf(Args, 0)) != 0) return SamSuccess(V);
			const float Scale = FMath::Clamp(float(V.ToNumber(ArgOf(Args, 1))) / 100.f, 0.f, 1.f);
			return CESam::SetAdjustmentScale(S, T, V.ToInt(FromEnd(Args, 0)), Scale) ? SamSuccess(V) : SamError(V, TEXT("No such adjustment"));
		});
		DefHost(Vm, Code, TEXT("SetLocalAdjustmentName"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const int32 Handle = V.ToInt(FromEnd(Args, 0));
			for (const CESam::FAdjustmentRow& Row : CESam::Adjustments(S, T)) if (Row.Handle == Handle) M.SetLocal(TEXT("adjustmentName"), FValue::String(Row.Name));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("SaveAdjustment"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const FString Name = V.ToString(ArgOf(Args, 0)).TrimStartAndEnd();
			if (Name.IsEmpty()) return SamError(V, TEXT("No name"));
			return CESam::SaveAdjustment(S, T, V.ToInt(FromEnd(Args, 0)), Name) ? SamSuccess(V) : SamError(V, TEXT("Couldn't save the adjustment"));
		});
		DefHost(Vm, Code, TEXT("RenameAdjustment"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const FString Name = V.ToString(ArgOf(Args, 0)).TrimStartAndEnd();
			if (Name.IsEmpty() || !CESam::RenameAdjustment(S, T, V.ToInt(FromEnd(Args, 0)), Name)) return SamError(V, TEXT("Couldn't rename the adjustment"));
			M.SetLocal(TEXT("adjustmentName"), FValue::String(Name));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("ResetAdjustment"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			return CESam::ResetAdjustment(S, T, V.ToInt(FromEnd(Args, 0))) ? SamSuccess(V) : SamError(V, TEXT("No such adjustment"));
		});
		DefHost(Vm, Code, TEXT("GetAdjustmentNegate"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			TArray<FValue> Names = { FValue::String(TEXT("All")) }, Groups = { FValue::String(FString()) };
			for (const CESam::FBoneCategory& G : CESam::BoneGroups(S, T)) { Names.Add(FValue::String(G.Label)); Groups.Add(FValue::String(G.Label)); }
			return SamItems(V, Names, Groups);
		});
		DefHost(Vm, Code, TEXT("SetAdjustmentNegate"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const FString Group = ArgOf(Args, 1).IsString() ? ArgOf(Args, 1).S : FString();
			return CESam::NegateAdjustment(S, T, V.ToInt(FromEnd(Args, 0)), Group) ? SamSuccess(V) : SamError(V, TEXT("Couldn't negate the adjustment"));
		});
		DefHost(Vm, Code, TEXT("LoadAdjustment"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			return CESam::LoadAdjustment(S, T, V.ToString(ArgOf(Args, 0))) != 0 ? SamSuccess(V) : SamError(V, TEXT("Couldn't load the adjustment"));
		});

		// ---------------------------------------------------------------- bones (host)

		DefHost(Vm, Code, TEXT("GetBoneCategories"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			TArray<FValue> Names, Indexes;
			const TArray<CESam::FBoneCategory> Categories = CESam::BoneCategories(S, T);
			for (int32 i = 0; i < Categories.Num(); ++i) { Names.Add(FValue::String(Categories[i].Label)); Indexes.Add(FValue::Int(i)); }
			return SamItems(V, Names, Indexes);
		});
		DefHost(Vm, Code, TEXT("GetBoneNames"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const TArray<CESam::FBoneCategory> Categories = CESam::BoneCategories(S, T);
			const int32 Index = V.ToInt(FromEnd(Args, 0));
			if (!Categories.IsValidIndex(Index)) return SamError(V, TEXT("No such category"));
			TArray<FValue> Names, Bones;
			const CESam::FBoneCategory& C = Categories[Index];
			for (int32 i = 0; i < C.Bones.Num(); ++i)
			{
				Names.Add(FValue::String(C.BoneLabels.IsValidIndex(i) && !C.BoneLabels[i].IsEmpty() ? C.BoneLabels[i] : C.Bones[i]));
				Bones.Add(FValue::String(C.Bones[i]));
			}
			return SamItems(V, Names, Bones);
		});
		DefHost(Vm, Code, TEXT("GetBoneTransform"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const FCESafTransform X = CESam::BoneTransform(S, T, V.ToInt(FromEnd(Args, 1)), V.ToString(FromEnd(Args, 0)));
			TArray<FValue> Row;
			for (int32 i = 0; i < 7; ++i) Row.Add(FValue::Number(AxisOf(X, i)));
			for (int32 i = 0; i < 3; ++i) Row.Add(FValue::Number(0.0)); // (the rotate-by-drag rows)
			return SamValues(V, Row);
		});
		DefHost(Vm, Code, TEXT("SetBoneTransform"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			// [row, value, handle, bone, menu values 0..2]
			const int32 Row = V.ToInt(ArgOf(Args, 0));
			const int32 Handle = V.ToInt(ArgOf(Args, 2));
			const FString Bone = V.ToString(ArgOf(Args, 3));
			FCESafTransform X = CESam::BoneTransform(S, T, Handle, Bone);
			SetAxis(X, Row, float(V.ToNumber(ArgOf(Args, 1))));
			return CESam::SetBoneTransform(S, T, Handle, Bone, X) ? SamSuccess(V) : SamError(V, TEXT("Couldn't change the bone"));
		});
		DefHost(Vm, Code, TEXT("RotateBoneTransform"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			// The touch rows 7..9 (RotX, RotY, RotZ) by a drag (radians).
			const int32 Axis = V.ToInt(ArgOf(Args, 0)) - 7;
			if (Axis < 0 || Axis > 2) return SamSuccess(V);
			const int32 Handle = V.ToInt(FromEnd(Args, 1));
			const FString Bone = V.ToString(FromEnd(Args, 0));
			FCESafTransform X = CESam::BoneTransform(S, T, Handle, Bone);
			SetAxis(X, Axis, Wrap180(AxisOf(X, Axis) + FMath::RadiansToDegrees(float(V.ToNumber(ArgOf(Args, 1))))));
			return CESam::SetBoneTransform(S, T, Handle, Bone, X) ? SamSuccess(V) : SamError(V, TEXT("Couldn't change the bone"));
		});
		DefHost(Vm, Code, TEXT("UpdateTransform"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			// The rotate gizmo's drag: (handle, bone, TRANSFORM_ROTATEX 1 .. TRANSFORM_SCALE 7, delta).
			const int32 Handle = V.ToInt(ArgOf(Args, 0));
			const FString Bone = V.ToString(ArgOf(Args, 1));
			const int32 Row = V.ToInt(ArgOf(Args, 2)) - 1;
			const float Delta = float(V.ToNumber(ArgOf(Args, 3)));
			FCESafTransform X = CESam::BoneTransform(S, T, Handle, Bone);
			const float Now = AxisOf(X, Row) + (Row < 3 ? FMath::RadiansToDegrees(Delta) : Delta);
			SetAxis(X, Row, Row < 3 ? Wrap180(Now) : Now);
			CESam::SetBoneTransform(S, T, Handle, Bone, X);
			return FValue();
		});
		DefHost(Vm, Code, TEXT("NegateBoneTransform"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const int32 Handle = V.ToInt(FromEnd(Args, 1));
			const FString Bone = V.ToString(FromEnd(Args, 0));
			FCESafTransform X = CESam::BoneTransform(S, T, Handle, Bone);
			X.Yaw = -X.Yaw;
			X.Pitch = -X.Pitch;
			X.Roll = -X.Roll;
			X.Position = -X.Position;
			return CESam::SetBoneTransform(S, T, Handle, Bone, X) ? SamSuccess(V) : SamError(V, TEXT("Couldn't change the bone"));
		});
		DefHost(Vm, Code, TEXT("ResetBoneTransform"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			return CESam::ResetBone(S, T, V.ToInt(FromEnd(Args, 1)), V.ToString(FromEnd(Args, 0))) ? SamSuccess(V) : SamError(V, TEXT("Couldn't reset the bone"));
		});
		DefHost(Vm, Code, TEXT("StartBoneEdit"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			CESam::BeginBoneEdit(S, T, V.ToInt(FromEnd(Args, 1)), V.ToString(FromEnd(Args, 0)));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("EndBoneEdit"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			CESam::EndBoneEdit(S, T);
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("UndoBoneEdit"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			return CESam::Undo(S, T) ? SamSuccess(V) : SamError(V, TEXT("Nothing to undo"));
		});
		DefHost(Vm, Code, TEXT("RedoBoneEdit"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			return CESam::Redo(S, T) ? SamSuccess(V) : SamError(V, TEXT("Nothing to redo"));
		});

		// ---------------------------------------------------------------- poses (host)

		DefHost(Vm, Code, TEXT("LoadPose"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const FString Path = V.ToString(ArgOf(Args, 0));
			if (!CESam::LoadPose(S, T, Path)) return SamError(V, TEXT("Couldn't load the pose"));
			M.PoseName = StemOf(Path);
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("ResetPose"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			CESam::ResetPose(S, T);
			M.PoseName.Reset();
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("SavePose"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			// (Every adjustment: the export page's choice of them isn't kept yet.)
			const FString Name = V.ToString(ArgOf(Args, 0)).TrimStartAndEnd();
			if (Name.IsEmpty() || !CESam::SavePose(S, T, Name)) return SamError(V, TEXT("Couldn't save the pose"));
			M.PoseName = Name;
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("GetPoseName"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey, FArgs) { return SamText(V, M.PoseName); });
		DefHost(Vm, Code, TEXT("GetExportTypes"), [](FSamMenu&, FVm& V, UCEScriptSubsystem&, FFormKey, FArgs)
		{
			const FValue Names[] = { FValue::String(TEXT("All")) }, Types[] = { FValue::Int(0) };
			return SamItems(V, Names, Types);
		});
		DefHost(Vm, Code, TEXT("GetPoseAdjustments"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			TArray<FValue> Names, On;
			for (const CESam::FAdjustmentRow& Row : CESam::Adjustments(S, T)) { Names.Add(FValue::String(Row.Name)); On.Add(FValue::Bool(true)); }
			return SamItems(V, Names, On);
		});

		// ---------------------------------------------------------------- idles (host)

		const auto PlayOn = [](FSamMenu& M, FVm& V, const FString& Idle) -> FValue
		{
			ACECharacter* C = M.TargetCharacter();
			if (!C) return SamError(V, TEXT("The target isn't a character"));
			C->PlayIdle(Idle);
			return SamSuccess(V);
		};
		DefHost(Vm, Code, TEXT("GetIdleMods"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			TArray<FValue> Names;
			TSet<FName> Seen;
			for (const CESam::FIdleEntry& E : CESam::Idles(S, T))
			{
				if (Seen.Contains(E.Idle.Plugin)) continue;
				Seen.Add(E.Idle.Plugin);
				Names.Add(FValue::String(E.Idle.Plugin.ToString()));
			}
			return SamItems(V, Names, Names);
		});
		DefHost(Vm, Code, TEXT("SetIdleMod"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey, FArgs Args)
		{
			M.SetLocal(TEXT("idleMod"), FValue::String(V.ToString(ArgOf(Args, 1))));
			M.PushMenuLater(TEXT("PlayIdleList"));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("GetIdles"), [](FSamMenu&, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const FString Mod = V.ToString(FromEnd(Args, 0));
			TArray<FValue> Names, Ids;
			for (const CESam::FIdleEntry& E : CESam::Idles(S, T))
			{
				if (!E.Idle.Plugin.ToString().Equals(Mod, ESearchCase::IgnoreCase)) continue;
				Names.Add(FValue::String(E.Label.IsEmpty() ? E.EditorId : E.Label));
				Ids.Add(FValue::String(E.EditorId));
			}
			return SamItems(V, Names, Ids);
		});
		DefHost(Vm, Code, TEXT("PlayIdle"), [PlayOn](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey, FArgs Args)
		{
			return PlayOn(M, V, V.ToString(ArgOf(Args, 1)));
		});
		DefHost(Vm, Code, TEXT("ResetIdle"), [PlayOn](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			return PlayOn(M, V, CESam::ResetIdle(S, T));
		});
		DefHost(Vm, Code, TEXT("PlayAPose"), [PlayOn](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			const FString Idle = CESam::APoseIdle(S, T);
			if (Idle.IsEmpty()) return SamError(V, M.NotSupportedText());
			return PlayOn(M, V, Idle);
		});
		DefHost(Vm, Code, TEXT("GetIdleName"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey, FArgs)
		{
			const ACECharacter* C = M.TargetCharacter();
			return SamText(V, C ? C->GetIdle() : FString());
		});
		DefHost(Vm, Code, TEXT("RotateIdle"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey, FArgs Args)
		{
			ACECharacter* C = M.TargetCharacter();
			if (!C) return SamError(V, TEXT("The target isn't a character"));
			const FRotator R = C->GetActorRotation();
			C->SetActorRotation(FRotator(R.Pitch, R.Yaw + FMath::RadiansToDegrees(V.ToNumber(FromEnd(Args, 0))), R.Roll));
			return SamSuccess(V);
		});

		// ---------------------------------------------------------------- looks (host): Looks menu, body morphs, hair

		// The target's look, read for an entry (false and a shown, logged reason if it has none to edit).
		struct FLook
		{
			TSharedPtr<const FCEGameData> Data;
			FCEAppearance Look;
		};
		const auto ReadLook = [](FSamMenu& M, UCEScriptSubsystem& S, FFormKey T, FLook& Out, FString& Why) -> bool
		{
			Out.Data = DataOf(M.GetPC());
			if (!Out.Data) { Why = TEXT("The game data isn't ready"); return false; }
			if (!S.ReadAppearance || !S.ReadAppearance(T, Out.Look) || !Out.Look.IsSet())
			{
				Why = TEXT("The target has no looks to edit (not a loaded character)");
				return false;
			}
			return true;
		};
		const auto WriteLook = [](UCEScriptSubsystem& S, FFormKey T, const FCEAppearance& Look) { return S.WriteAppearance && S.WriteAppearance(T, Look); };
		// What the look's race and sex offer (kept while they stay the same).
		const auto OptionsOf = [](FSamMenu& M, const FLook& L) -> const FCECharGenOptions&
		{
			const FFormKey Race = L.Look.Race.ToKey();
			if (!M.LookOptions || M.LookOptionsRace != Race || M.bLookOptionsFemale != L.Look.bFemale || M.LookOptionsData != L.Data.Get())
			{
				M.LookOptions = MakeShared<FCECharGenOptions>(CEWorld::CharGenOptions(*L.Data, Race, L.Look.bFemale));
				M.LookOptionsRace = Race;
				M.bLookOptionsFemale = L.Look.bFemale;
				M.LookOptionsData = L.Data.Get();
			}
			return *M.LookOptions;
		};
		const auto CurrentHair = [](const FLook& L) -> FFormKey
		{
			for (const FCEFormRef& Part : L.Look.HeadParts)
			{
				if (CEWorld::HeadPartType(*L.Data, Part.ToKey()) == uint8(EHeadPartType::Hair)) return Part.ToKey();
			}
			return FFormKey();
		};
		const auto NameOf = [](const FLook& L, const FFormKey& Form, const FString& None) -> FString
		{
			if (Form.IsNull()) return None;
			const FString Name = L.Data->GetDisplayName(Form);
			return Name.IsEmpty() ? Form.ToString() : Name;
		};

		DefHost(Vm, Code, TEXT("ShowLooksMenu"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey T, FArgs)
		{
			// The engine's Looks menu is character creation's, on the local player.
			ACEPlayerController* P = M.GetPC();
			const ACECharacter* Own = P ? Cast<ACECharacter>(P->GetPawn()) : nullptr;
			if (!Own || Own->GetScriptReference() != T)
			{
				return M.Fail(V, TEXT("ShowLooksMenu"), TEXT("The Looks Menu edits only your own character here: clear the console selection to target yourself"));
			}
			// Closed first (its camera, pause and input given back), then the Looks menu, once the frame after that.
			M.CloseLater();
			const TWeakObjectPtr<ACEPlayerController> WeakPC(P);
			int32 Tries = 0;
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakPC, Tries](float) mutable
			{
				ACEPlayerController* PC = WeakPC.Get();
				if (!PC) return false;
				if (CESamMenu::IsOpen() && ++Tries < 30) return true;
				UE_LOG(LogCommonwealth, Log, TEXT("SAM: Show Looks Menu"));
				PC->ClientOpenMenu(TEXT("LooksMenu"));
				return false;
			}));
			return SamSuccess(V);
		});

		DefHost(Vm, Code, TEXT("GetBodyMorphCategories"), [ReadLook](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Body Morphs"), Why);
			const TArray<CESam::FBodyMorphCategory> Pages = CESam::BodyMorphCategories(*L.Data, L.Look.bFemale);
			if (Pages.IsEmpty())
			{
				M.LogOnce(TEXT("Body Morphs"), TEXT("no LooksMenu body sliders (F4SE/Plugins/F4EE/Sliders) for the target's sex"));
				return SamError(V, M.TextOr(TEXT("$SAM_MorphsError"), TEXT("Morphs not found for targeted npc")));
			}
			TArray<FValue> Names;
			for (const CESam::FBodyMorphCategory& Page : Pages) Names.Add(FValue::String(Page.Name));
			return SamItems(V, Names, Names);
		});
		DefHost(Vm, Code, TEXT("GetBodyMorphs"), [ReadLook](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			FLook L;
			FString Why;
			M.FlushBodyMorphs();
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Body Morphs"), Why);
			const FString Category = V.ToString(FromEnd(Args, 0));
			const TArray<CESam::FBodyMorphCategory> Pages = CESam::BodyMorphCategories(*L.Data, L.Look.bFemale);
			const CESam::FBodyMorphCategory* Page = Pages.FindByPredicate([&](const CESam::FBodyMorphCategory& P) { return P.Name.Equals(Category, ESearchCase::IgnoreCase); });
			if (!Page) return M.Fail(V, TEXT("Body Morphs"), FString::Printf(TEXT("No body morph page \"%s\""), *Category));
			M.MorphPage = *Page;
			TArray<FValue> Names, Values;
			for (int32 i = 0; i < Page->Morphs.Num(); ++i)
			{
				Names.Add(FValue::String(Page->Labels[i]));
				Values.Add(FValue::Int(FMath::RoundToInt(L.Look.GetBodyMorph(Page->Morphs[i]) * 100.f)));
			}
			return SamItems(V, Names, Values);
		});
		DefHost(Vm, Code, TEXT("SetBodyMorph"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey T, FArgs Args)
		{
			// (index, value): the slider's value in percent, -100..200. Dragging sends one per mouse move: the body is
			// re-shaped at most every ce.Sam.MorphInterval, and with the last value once the slider stops.
			const int32 Row = V.ToInt(ArgOf(Args, 0));
			if (!M.MorphPage.Morphs.IsValidIndex(Row)) return M.Fail(V, TEXT("Body Morphs"), TEXT("No such body morph"));
			const double Percent = V.ToNumber(ArgOf(Args, 1));
			if (!FMath::IsFinite(Percent)) return M.Fail(V, TEXT("Body Morphs"), TEXT("The slider sent no value"));
			if (!M.QueueBodyMorph(T, M.MorphPage.Morphs[Row], float(FMath::RoundToDouble(Percent)) / 100.f))
			{
				return SamError(V, TEXT("The target's looks can't be changed"));
			}
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("ResetBodyMorphs"), [ReadLook, WriteLook](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			FLook L;
			FString Why;
			M.FlushBodyMorphs();
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Body Morphs"), Why);
			// (Morphs mods set under their own keywords stay.)
			L.Look.BodyMorphs.RemoveAll([](const FCEBodyMorph& B) { return B.Keyword.IsNull(); });
			if (!WriteLook(S, T, L.Look)) return M.Fail(V, TEXT("Body Morphs"), TEXT("The target's looks can't be changed"));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("SaveBodyslidePreset"), [ReadLook](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			FLook L;
			FString Why;
			M.FlushBodyMorphs();
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Save Bodyslide Preset"), Why);
			const FString Name = V.ToString(ArgOf(Args, 0)).TrimStartAndEnd();
			const FString File = FPaths::MakeValidFileName(Name);
			if (File.IsEmpty()) return SamError(V, TEXT("Give the preset a name"));
			CESam::FBodySlidePreset Preset;
			Preset.Name = Name;
			for (const FCEBodyMorph& B : L.Look.BodyMorphs) if (B.Keyword.IsNull()) Preset.Sliders.Add({ B.Name, B.Value * 100.f });
			const FString Path = FPaths::Combine(CESam::SavedBodySlidePresetDir(), File + TEXT(".xml"));
			if (!FFileHelper::SaveStringToFile(CESam::WriteBodySlidePreset(Preset), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				return M.Fail(V, TEXT("Save Bodyslide Preset"), TEXT("Couldn't write the preset"));
			}
			UE_LOG(LogCommonwealth, Log, TEXT("SAM: body preset saved to %s"), *Path);
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("LoadBodyslidePreset"), [ReadLook, WriteLook](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			FLook L;
			FString Why;
			M.FlushBodyMorphs();
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Load Bodyslide Preset"), Why);
			const FString Path = V.ToString(ArgOf(Args, 0));
			FString Xml;
			CESam::FBodySlidePreset Preset;
			if (!CESam::ReadMenuFile(*L.Data, Path, Xml) || !CESam::ParseBodySlidePreset(Xml, Preset))
			{
				return M.Fail(V, TEXT("Load Bodyslide Preset"), TEXT("Couldn't read the preset"));
			}
			L.Look.BodyMorphs.RemoveAll([](const FCEBodyMorph& B) { return B.Keyword.IsNull(); });
			for (const TPair<FString, float>& Slider : Preset.Sliders) L.Look.SetBodyMorph(Slider.Key, Slider.Value / 100.f);
			if (!WriteLook(S, T, L.Look)) return M.Fail(V, TEXT("Load Bodyslide Preset"), TEXT("The target's looks can't be changed"));
			return SamSuccess(V);
		});

		const FString FavoritesValue(TEXT("*favorites*"));
		DefHost(Vm, Code, TEXT("GetLooksHairMods"), [ReadLook, OptionsOf, FavoritesValue](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Hair"), Why);
			TArray<FValue> Names, Values;
			if (!CESam::LoadHairFavorites().IsEmpty())
			{
				Names.Add(FValue::String(M.TextOr(TEXT("$SAM_IdleFavorites"), TEXT("Favorites"))));
				Values.Add(FValue::String(FavoritesValue));
			}
			TArray<FName> Mods;
			for (const FCECharGenOption& Hair : OptionsOf(M, L).HeadParts[uint8(EHeadPartType::Hair)]) Mods.AddUnique(Hair.Form.Plugin);
			for (const FName& Mod : Mods) { Names.Add(FValue::String(Mod.ToString())); Values.Add(FValue::String(Mod.ToString())); }
			if (Names.IsEmpty()) return M.Fail(V, TEXT("Hair"), TEXT("No hairstyles fit the target's race and sex"));
			return SamItems(V, Names, Values);
		});
		DefHost(Vm, Code, TEXT("SetLooksHairMod"), [FavoritesValue](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey, FArgs Args)
		{
			const FString Mod = V.ToString(ArgOf(Args, 1));
			if (Mod == FavoritesValue) { M.PushMenuLater(TEXT("LooksHairFavorites")); return SamSuccess(V); }
			M.SetLocal(TEXT("hairMod"), FValue::String(Mod));
			M.PushMenuLater(TEXT("LooksHairList"));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("GetLooksHairs"), [ReadLook, OptionsOf](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Hair"), Why);
			const FName Mod(*V.ToString(FromEnd(Args, 0)));
			TArray<FValue> Names, Values;
			for (const FCECharGenOption& Hair : OptionsOf(M, L).HeadParts[uint8(EHeadPartType::Hair)])
			{
				if (Hair.Form.Plugin != Mod) continue;
				Names.Add(FValue::String(Hair.Name.IsEmpty() ? Hair.Form.ToString() : Hair.Name));
				Values.Add(FValue::String(Hair.Form.ToString()));
			}
			return SamItems(V, Names, Values);
		});
		DefHost(Vm, Code, TEXT("SetLooksHair"), [ReadLook, WriteLook](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Hair"), Why);
			const FFormKey Hair = CEData::ParseFormKey(V.ToString(ArgOf(Args, 1)));
			if (Hair.IsNull()) return M.Fail(V, TEXT("Hair"), TEXT("No such hairstyle"));
			CEWorld::SetHeadPart(*L.Data, L.Look, uint8(EHeadPartType::Hair), Hair);
			if (!WriteLook(S, T, L.Look)) return M.Fail(V, TEXT("Hair"), TEXT("The target's looks can't be changed"));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("GetCurrentHair"), [ReadLook, CurrentHair, NameOf](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return SamText(V, FString());
			return SamText(V, NameOf(L, CurrentHair(L), TEXT("No hair")));
		});
		DefHost(Vm, Code, TEXT("AddHairFavorite"), [ReadLook, CurrentHair](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Hair favourites"), Why);
			const CESam::FHairFavorite Favorite{ CurrentHair(L), L.Look.HairColor.ToKey() };
			if (Favorite.Hair.IsNull()) return SamError(V, TEXT("The target has no hair to add"));
			TArray<CESam::FHairFavorite> List = CESam::LoadHairFavorites();
			if (List.Contains(Favorite)) return SamError(V, TEXT("Already a favourite"));
			List.Add(Favorite);
			if (!CESam::SaveHairFavorites(List)) return M.Fail(V, TEXT("Hair favourites"), TEXT("Couldn't save the favourites"));
			M.Notify(TEXT("Added to favourites"));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("GetHairFavorites"), [ReadLook, NameOf](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Hair favourites"), Why);
			TArray<FValue> Names, Values;
			const TArray<CESam::FHairFavorite> List = CESam::LoadHairFavorites();
			for (int32 i = 0; i < List.Num(); ++i)
			{
				FString Name = NameOf(L, List[i].Hair, FString());
				if (!List[i].Color.IsNull()) Name += TEXT(" (") + NameOf(L, List[i].Color, FString()) + TEXT(")");
				Names.Add(FValue::String(Name));
				Values.Add(FValue::Int(i));
			}
			return SamItems(V, Names, Values);
		});
		DefHost(Vm, Code, TEXT("ApplyHairFavorite"), [ReadLook, WriteLook](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Hair favourites"), Why);
			const TArray<CESam::FHairFavorite> List = CESam::LoadHairFavorites();
			const int32 Row = V.ToInt(ArgOf(Args, ArgOf(Args, 1).IsNumber() ? 1 : 0)); // (the row's value: its place in the list)
			if (!List.IsValidIndex(Row)) return M.Fail(V, TEXT("Hair favourites"), TEXT("No such favourite"));
			if (CEWorld::HeadPartType(*L.Data, List[Row].Hair) != uint8(EHeadPartType::Hair))
			{
				return M.Fail(V, TEXT("Hair favourites"), TEXT("That hairstyle's mod isn't loaded"));
			}
			CEWorld::SetHeadPart(*L.Data, L.Look, uint8(EHeadPartType::Hair), List[Row].Hair);
			L.Look.HairColor = List[Row].Color.IsNull() ? FCEFormRef() : FCEFormRef(List[Row].Color);
			if (!WriteLook(S, T, L.Look)) return M.Fail(V, TEXT("Hair favourites"), TEXT("The target's looks can't be changed"));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("RemoveHairFavorite"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey, FArgs Args)
		{
			TArray<CESam::FHairFavorite> List = CESam::LoadHairFavorites();
			const int32 Row = V.ToInt(ArgOf(Args, ArgOf(Args, 1).IsNumber() ? 1 : 0)); // (the row's value: its place in the list)
			if (!List.IsValidIndex(Row)) return M.Fail(V, TEXT("Hair favourites"), TEXT("No such favourite"));
			List.RemoveAt(Row);
			if (!CESam::SaveHairFavorites(List)) return M.Fail(V, TEXT("Hair favourites"), TEXT("Couldn't save the favourites"));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("GetLooksHairColors"), [ReadLook, OptionsOf](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Hair Color"), Why);
			TArray<FValue> Names = { FValue::String(TEXT("Default")) }, Values = { FValue::String(FString()) };
			for (const FCECharGenOption& Color : OptionsOf(M, L).HairColors)
			{
				Names.Add(FValue::String(Color.Name.IsEmpty() ? Color.Form.ToString() : Color.Name));
				Values.Add(FValue::String(Color.Form.ToString()));
			}
			return SamItems(V, Names, Values);
		});
		DefHost(Vm, Code, TEXT("SetLooksHairColor"), [ReadLook, WriteLook](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return M.Fail(V, TEXT("Hair Color"), Why);
			const FString Value = V.ToString(ArgOf(Args, 1));
			L.Look.HairColor = Value.IsEmpty() ? FCEFormRef() : FCEFormRef(CEData::ParseFormKey(Value));
			if (!WriteLook(S, T, L.Look)) return M.Fail(V, TEXT("Hair Color"), TEXT("The target's looks can't be changed"));
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("GetCurrentHairColor"), [ReadLook, NameOf](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			FLook L;
			FString Why;
			if (!ReadLook(M, S, T, L, Why)) return SamText(V, FString());
			return SamText(V, NameOf(L, L.Look.HairColor.ToKey(), TEXT("Default")));
		});

		// Face archetypes pick an actor's set of facial expressions; the engine plays no face animation sets yet.
		for (const TCHAR* Name : { TEXT("GetAnimFaceArchetypes"), TEXT("SetAnimFaceArchetype"), TEXT("ResetAnimFaceArchetype") })
		{
			Def(Vm, Code, Name, [](FSamMenu& M, FVm& V, FArgs)
			{
				return M.Fail(V, TEXT("AnimFaceArchetypes"), TEXT("Face archetypes (facial expression sets) aren't done in this engine yet"));
			});
		}

		// ---------------------------------------------------------------- positioning (host; characters)

		DefHost(Vm, Code, TEXT("SaveObjectPosition"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey T, FArgs)
		{
			if (const ACECharacter* C = M.TargetCharacter())
			{
				if (!M.PositionStart.Contains(T)) M.PositionStart.Add(T, C->GetActorTransform());
				if (!M.ScaleStart.Contains(T)) M.ScaleStart.Add(T, C->GetScriptScale());
			}
			return SamSuccess(V);
		});
		DefHost(Vm, Code, TEXT("GetPositioning"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem&, FFormKey, FArgs)
		{
			const ACECharacter* C = M.TargetCharacter();
			const bool bPaused = M.bPausedByUs;
			TArray<FValue> Row = { FValue::Int(M.PositionStep) };
			for (int32 i = 0; i < 6; ++i) Row.Add(FValue::Number(0.0)); // (touch rows: moves, not places)
			Row.Add(FValue::Number(C ? C->GetScriptScale() : 1.0));
			for (int32 i = 0; i < 3; ++i) Row.Add(FValue::Null());
			Row.Add(FValue::Bool(bPaused));
			for (int32 i = 0; i < 3; ++i) Row.Add(FValue::Bool(false));
			return SamValues(V, Row);
		});
		DefHost(Vm, Code, TEXT("SetPositioning"), [](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			const int32 Row = V.ToInt(ArgOf(Args, 0));
			const double Value = V.ToNumber(ArgOf(Args, 1));
			if (Row == 0) { M.PositionStep = FMath::Clamp(int32(Value), 0, 500); return SamSuccess(V); }
			ACECharacter* C = M.TargetCharacter();
			if (!C) return SamError(V, TEXT("Positioning moves characters only for now"));
			if (!M.PositionStart.Contains(T)) M.PositionStart.Add(T, C->GetActorTransform());
			if (!M.ScaleStart.Contains(T)) M.ScaleStart.Add(T, C->GetScriptScale());
			const double Step = M.PositionStep / 100.0;
			if (Row >= 1 && Row <= 3)
			{
				FVector Move = FVector::ZeroVector;
				Move[Row - 1] = Value * Step * GameUnitCm;
				C->SetActorLocation(C->GetActorLocation() + Move, false, nullptr, ETeleportType::TeleportPhysics);
			}
			else if (Row >= 4 && Row <= 6)
			{
				// (A standing character turns about its height only: RotX / RotY would tip it over its capsule.)
				if (Row == 6)
				{
					const FRotator R = C->GetActorRotation();
					C->SetActorRotation(FRotator(R.Pitch, R.Yaw + FMath::RadiansToDegrees(Value * Step), R.Roll), ETeleportType::TeleportPhysics);
				}
				else return SamError(V, M.NotSupportedText());
			}
			else if (Row == 7) S.SetReferenceScale(T, FMath::Clamp(float(C->GetScriptScale() + Value * Step), 0.01f, 10.f));
			return SamSuccess(V);
		});
		const auto ResetPositioning = [](FSamMenu& M, UCEScriptSubsystem& S, FFormKey T, bool bPosition, bool bRotation, bool bScale)
		{
			ACECharacter* C = M.TargetCharacter();
			if (!C) return;
			if (const FTransform* Start = M.PositionStart.Find(T))
			{
				if (bPosition) C->SetActorLocation(Start->GetLocation(), false, nullptr, ETeleportType::TeleportPhysics);
				if (bRotation) C->SetActorRotation(Start->Rotator(), ETeleportType::TeleportPhysics);
			}
			if (bScale) S.SetReferenceScale(T, M.ScaleStart.Contains(T) ? M.ScaleStart[T] : 1.f);
		};
		DefHost(Vm, Code, TEXT("SelectPositioning"), [ResetPositioning](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs Args)
		{
			switch (V.ToInt(ArgOf(Args, 0)))
			{
			case 8: ResetPositioning(M, S, T, true, false, false); return SamSuccess(V);
			case 9: ResetPositioning(M, S, T, false, true, false); return SamSuccess(V);
			case 10: ResetPositioning(M, S, T, false, false, true); return SamSuccess(V);
			case 11: M.SetPaused(!M.bPausedByUs, true); return SamSuccess(V);
			default: return SamError(V, M.NotSupportedText()); // (collision, foot IK, combat AI)
			}
		});
		DefHost(Vm, Code, TEXT("ResetPositioning"), [ResetPositioning](FSamMenu& M, FVm& V, UCEScriptSubsystem& S, FFormKey T, FArgs)
		{
			ResetPositioning(M, S, T, true, true, true);
			return SamSuccess(V);
		});

		// Whatever else the menus name: "not supported".
		AddStubs(Vm, Code);
	}
}

// ------------------------------------------------------------------------------------------------ the public side

void CESamMenu::Attach(ACEPlayerController* PC)
{
	if (!PC || !PC->IsLocalController()) return;
	FSamMenu& M = Sam();
	if (M.bOpen && M.PC.Get() != PC) M.OnClosed();
	M.PC = PC;
	M.HookedOn.Reset();
	M.InstallHooks();
}

void CESamMenu::Detach(ACEPlayerController* PC)
{
	if (!GSam) return;
	FSamMenu& M = *GSam;
	if (PC && M.PC.IsValid() && M.PC.Get() != PC) return;
	if (M.bOpen) M.OnClosed();
	if (UCEScriptSubsystem* S = M.HookedOn.Get())
	{
		S->SamMenuCommand = nullptr;
		S->SamLatentReply = nullptr;
	}
	M.HookedOn.Reset();
	M.PC.Reset();
}

bool CESamMenu::Open(ACEPlayerController* PC)
{
	FSamMenu& M = Sam();
	if (PC && M.PC.Get() != PC) Attach(PC);
	return M.Open();
}

void CESamMenu::Close()
{
	if (GSam) GSam->CloseLater();
}

bool CESamMenu::IsOpen()
{
	return GSam && GSam->bOpen;
}

FString CESamMenu::CompileMenuJson(const FString& Json, TArray<FString>& OutBadFunctions)
{
	TSharedPtr<FJsonValue> In;
	const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, In) || !In.IsValid() || In->Type != EJson::Object) return FString();
	TSet<FString> SamNames;
	TMap<FString, int32> Timeouts;
	const TSharedPtr<FJsonValue> Compiled = Compile(In, ECtx::Menu, SamNames, Timeouts);
	FindBadFunctions(Compiled, TEXT("menu"), OutBadFunctions);
	FString Out;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
	FJsonSerializer::Serialize(Compiled->AsObject().ToSharedRef(), Writer);
	return Out;
}

// ------------------------------------------------------------------------------------------------ console

namespace
{
	ACEPlayerController* LocalController(UWorld* World)
	{
		if (World)
		{
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				if (ACEPlayerController* PC = Cast<ACEPlayerController>(It->Get()); PC && PC->IsLocalController()) return PC;
			}
		}
		return GSam ? GSam->PC.Get() : nullptr;
	}

	void RunSam(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		ACEPlayerController* PC = LocalController(World);
		if (!PC) { Ar.Log(TEXT("sm: no local player")); return; }
		FSamMenu& M = Sam();
		if (M.PC.Get() != PC) CESamMenu::Attach(PC);
		const FString What = Args.Num() ? Args[0].ToLower() : FString();
		if (What.IsEmpty() || What == TEXT("toggle"))
		{
			if (M.bOpen) M.CloseLater();
			else if (!M.Open()) Ar.Log(TEXT("sm: the Screen Archer Menu didn't open (is ScreenArcherMenu.dll installed? see the log)"));
		}
		else if (What == TEXT("close")) M.CloseLater();
		else if (What == TEXT("reloadmenus"))
		{
			M.ReloadMenus();
			Ar.Logf(TEXT("sm: %d menus"), M.Menus.Num());
		}
		else if ((What == TEXT("flycam") || What == TEXT("pause")) && !M.bReady) Ar.Log(TEXT("sm: open the menu first (sm)"));
		else if (What == TEXT("flycam")) M.ToggleCamera();
		else if (What == TEXT("pause")) M.SetPaused(!M.bPausedByUs, true);
		else if (What == TEXT("open") && Args.Num() >= 2)
		{
			// Test: straight to a page ("sm open Looks").
			if (!M.bOpen && !M.Open()) { Ar.Log(TEXT("sm: the Screen Archer Menu didn't open (see the log)")); return; }
			M.PushMenuLater(Args[1]);
		}
		else if (What == TEXT("call") && Args.Num() >= 2)
		{
			// Test: calls a code object function as the movie would (numbers and words as arguments), logs its result.
			CEUI::As3::FMoviePlayer* P = M.bReady ? M.Player() : nullptr;
			if (!P) { Ar.Log(TEXT("sm: open the menu first (sm)")); return; }
			FVm& Vm = P->GetVm();
			const FValue Instance = FSamMenu::MenuInstance(*P);
			const FValue Code = Instance.IsObject() ? Vm.Get(Instance, TEXT("BGSCodeObj")) : FValue();
			const FValue Fn = Code.IsObject() && Vm.Has(Code, Args[1]) ? Vm.Get(Code, Args[1]) : FValue();
			Vm.ReportError(TEXT("sm call"));
			if (!Fn.IsObject()) { Ar.Logf(TEXT("sm: no %s on the code object"), *Args[1]); return; }
			TArray<FValue> CallArgs;
			for (int32 i = 2; i < Args.Num(); ++i)
			{
				CallArgs.Add(Args[i].IsNumeric() ? FValue::Number(FCString::Atod(*Args[i])) : FValue::String(Args[i]));
			}
			const FValue R = P->CallScript(Fn, Code, CallArgs, TEXT("sm call"));
			const FValue Type = R.IsObject() ? Vm.Get(R, TEXT("type")) : FValue();
			const FValue Result = R.IsObject() ? Vm.Get(R, TEXT("result")) : R;
			FString Text = Vm.ToString(Result);
			if (Result.IsObject() && Vm.Has(Result, TEXT("names"))) Text = Vm.ToString(Vm.Get(Result, TEXT("names"))) + TEXT(" = ") + Vm.ToString(Vm.Get(Result, TEXT("values")));
			Vm.ReportError(TEXT("sm call"));
			const FString Line = FString::Printf(TEXT("SAM: %s -> type %s: %s"), *Args[1], *Vm.ToString(Type), *Text.Left(2000));
			UE_LOG(LogCommonwealth, Log, TEXT("%s"), *Line);
			Ar.Log(Line);
		}
		else if (What == TEXT("sliders"))
		{
			// Test: the shown page's rows as the movie has them (no screenshot needed): each row's label and value text,
			// its slider's range and value, and where the thumb sits on the track.
			CEUI::As3::FMoviePlayer* P = M.bReady ? M.Player() : nullptr;
			if (!P) { Ar.Log(TEXT("sm: open the menu first (sm)")); return; }
			FVm& Vm = P->GetVm();
			const FValue Instance = FSamMenu::MenuInstance(*P);
			const FValue List = Instance.IsObject() ? Vm.Get(Instance, TEXT("sliderList")) : FValue();
			const FValue Entries = List.IsObject() ? Vm.Get(List, TEXT("entries")) : FValue();
			Vm.ReportError(TEXT("sm sliders"));
			if (!Entries.IsObject()) { Ar.Log(TEXT("sm: the menu has no slider list")); return; }
			auto Num = [&Vm](const FValue& O, const TCHAR* Name) { return O.IsObject() ? Vm.ToNumber(Vm.Get(O, Name)) : std::numeric_limits<double>::quiet_NaN(); };
			auto Text = [&Vm](const FValue& O, const TCHAR* Child) { const FValue C = O.IsObject() ? Vm.Get(O, Child) : FValue(); return C.IsObject() ? Vm.ToString(Vm.Get(C, TEXT("text"))) : FString(TEXT("-")); };
			const int32 Count = int32(Num(Entries, TEXT("length")));
			int32 Shown = 0, Off = 0;
			for (int32 i = 0; i < Count; ++i)
			{
				const FValue E = Vm.Get(Entries, FString::FromInt(i));
				if (!E.IsObject() || !FVm::ToBoolean(Vm.Get(E, TEXT("visible")))) continue;
				++Shown;
				const FValue Slider = Vm.Get(E, TEXT("slider"));
				const bool bSlider = Slider.IsObject() && FVm::ToBoolean(Vm.Get(Slider, TEXT("visible")));
				FString Line = FString::Printf(TEXT("SAM slider row %d: id %d y %.1f type %s valueType %s label \"%s\" value \"%s\""), i, int32(Num(E, TEXT("id"))), Num(E, TEXT("y")),
					*Vm.ToString(Vm.Get(E, TEXT("type"))), *Vm.ToString(Vm.Get(E, TEXT("valueType"))), *Text(E, TEXT("text")), *Text(E, TEXT("value")));
				if (bSlider)
				{
					const FValue Thumb = Vm.Get(Slider, TEXT("Thumb_mc")), Track = Vm.Get(Slider, TEXT("Track_mc"));
					const double ThumbX = Num(Thumb, TEXT("x")), MinX = Num(Slider, TEXT("fMinThumbX")), MaxX = Num(Slider, TEXT("fMaxThumbX"));
					const double Lo = Num(Slider, TEXT("minimum")), Hi = Num(Slider, TEXT("maximum")), At = Num(Slider, TEXT("position"));
					// Where the thumb should be for the value, and whether it is (and on its own row: track and thumb at one height).
					const double Want = Hi > Lo ? MinX + (At - Lo) / (Hi - Lo) * (MaxX - MinX) : MinX;
					const bool bOn = FMath::IsFinite(ThumbX) && FMath::Abs(ThumbX - Want) < 1.0 && FMath::Abs(Num(Thumb, TEXT("y")) - Num(Track, TEXT("y"))) < 20.0;
					if (!bOn) ++Off;
					Line += FString::Printf(TEXT(" | slider x %.1f range %g..%g position %g (valueMod %g) | thumb x %.1f y %.1f (want x %.1f) track x %.1f y %.1f width %.1f thumb range %.1f..%.1f%s"),
						Num(Slider, TEXT("x")), Lo, Hi, At, Num(E, TEXT("valueMod")), ThumbX, Num(Thumb, TEXT("y")), Want, Num(Track, TEXT("x")), Num(Track, TEXT("y")), Num(Track, TEXT("width")),
						MinX, MaxX, bOn ? TEXT("") : TEXT(" OFF ITS TRACK"));
				}
				Vm.ReportError(TEXT("sm sliders"));
				UE_LOG(LogCommonwealth, Log, TEXT("%s"), *Line);
				Ar.Log(Line);
			}
			const FString Sum = FString::Printf(TEXT("SAM sliders: %d rows shown, %d thumbs off their track"), Shown, Off);
			UE_LOG(LogCommonwealth, Log, TEXT("%s"), *Sum);
			Ar.Log(Sum);
		}
		else Ar.Log(TEXT("sm [toggle | close | reloadmenus | flycam | pause | open <menu> | call <function> [args] | sliders]"));
	}

	FAutoConsoleCommandWithWorldArgsAndOutputDevice CmdSam(TEXT("sm"),
		TEXT("The Screen Archer Menu: sm toggles it; sm reloadmenus reads its menus again; sm flycam / sm pause toggle its free camera and the pause; sm open <menu> opens a page; sm call <function> [args] calls a menu function and logs the result; sm sliders logs the shown page's slider rows."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&RunSam));
}
