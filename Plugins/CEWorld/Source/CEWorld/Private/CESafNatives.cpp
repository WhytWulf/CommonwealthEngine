// SPDX-License-Identifier: MIT
// SAF's Papyrus API (SAF.psc, the Screen Archer Menu's skeletal adjustment framework, SAF.dll), done by the engine
// (CESkeletalAdjustments.h) when the plugin is installed. Worked out from the mod's compiled scripts (what the natives
// take and give) and its scripts' use of them (SAMFormer, PenPos); nothing of the plugin itself is used.
//
// - An adjustment is a named set of node offsets on one actor, with a handle (unique over every actor), the plugin
//   that made it, a type ("Default" unless loaded as a pose) and a scale (percent; GetNodeTransformScaled applies it).
// - Set and Override both set a node's offset (the engine adds every offset on top of the animation); OverrideAll
//   replaces the adjustment's nodes, SetAll merges into them.
// - SaveAdjustment writes to Saved/Setups/<setup>/SAF/Adjustments (never into the game's data); loads look there first.
// - Poses (LoadPose/SavePose/ResetPose) are the Screen Archer Menu's (CESamPosing.cpp): a "pose" adjustment holding
//   every node's offset, on top of the animation.
// - The blink, eye tracking and morphs "hacks" are kept as settings only.

#include "CEWorld/CEGameData.h"
#include "CEWorld/CESamPosing.h"
#include "CESamPrivate.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CESkeletalAdjustments.h"
#include "CEWorld/CEWorldLog.h"
#include "CEScriptState.h"
#include "CEScript/ScriptVM.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

using namespace CEScript;

namespace
{
	using SV = FScriptValue;

	SV Array(const TCHAR* Type, TArray<SV> Items)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = Type;
		Out->Items = MoveTemp(Items);
		return SV::MakeArray(Out);
	}

	/** Saved/Setups/<setup>/SAF/<folder>/<name>.json; "" if the name would leave that folder ("..", absolute, ':'). */
	FString SavedAdjustmentPath(const FString& Name, const TCHAR* Folder)
	{
		return CESaf::SavedFilePath(FPaths::Combine(FCEGameData::SavedDir(), TEXT("SAF")), Name, Folder);
	}
}

const FCESafActor* UCEScriptSubsystem::FindSafActor(const FFormKey& Reference) const
{
	return State ? State->SafActors.Find(Reference) : nullptr;
}

bool UCEScriptSubsystem::LoadSafFile(const FString& Name, const TCHAR* Folder, FString& OutName, TArray<TPair<FString, FCESafTransform>>& OutNodes) const
{
	FString Text;
	if (!CESaf::IsSafeName(Name))
	{
		UE_LOG(LogCEWorld, Warning, TEXT("SAF: refused adjustment file name %s"), *Name);
		return false;
	}
	const FString Saved = SavedAdjustmentPath(Name, Folder);
	if (Saved.IsEmpty() || !FFileHelper::LoadFileToString(Text, *Saved))
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		TArray64<uint8> Bytes;
		FString Error;
		if (!Data || !Data->GetVfs().ReadFile(CESaf::AdjustmentPath(Name, Folder), Bytes, Error)) return false;
		FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
	}
	return CESaf::Parse(Text, OutName, OutNodes);
}

int32 UCEScriptSubsystem::AddSafAdjustment(const FFormKey& Reference, FCESafAdjustment Adjustment)
{
	if (!State || Reference.IsNull()) return 0;
	Adjustment.Handle = State->SafNextHandle++;
	FCESafActor& Actor = State->SafActors.FindOrAdd(Reference);
	const int32 Handle = Adjustment.Handle;
	Actor.Adjustments.Add(MoveTemp(Adjustment));
	++Actor.Revision;
	return Handle;
}

void UCEScriptSubsystem::RegisterSafNatives()
{
	// The Screen Archer Menu's own natives (CESamNatives.cpp), with or without SAF.
	FCESamAccess::RegisterNatives(*this);
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !Data->HasF4sePlugin(TEXT("SAF.dll"))) return;
	UE_LOG(LogCEWorld, Log, TEXT("SAF: skeletal adjustment natives"));
	FScriptVM& V = *VM;
	const FName Saf(TEXT("SAF"));

	auto Ref = [this](const FNativeCall& C, int32 i = 0) { return C.Args.IsValidIndex(i) ? FormOf(C.Args[i].Object) : FFormKey(); };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Int = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : 0; };
	// The actor's adjustment by handle, changed by Edit (its revision bumped so it's drawn again).
	auto Edit = [this](const FFormKey& Reference, int32 Handle, TFunctionRef<void(FCESafAdjustment&)> Change) -> bool
	{
		FCESafActor* Actor = State->SafActors.Find(Reference);
		FCESafAdjustment* A = Actor ? Actor->Find(Handle) : nullptr;
		if (!A) return false;
		Change(*A);
		++Actor->Revision;
		return true;
	};
	auto Get = [this](const FFormKey& Reference, int32 Handle) -> const FCESafAdjustment*
	{
		const FCESafActor* Actor = State->SafActors.Find(Reference);
		return Actor ? Actor->Find(Handle) : nullptr;
	};
	auto Handles = [this](const FFormKey& Reference, TFunctionRef<bool(const FCESafAdjustment&)> Pick)
	{
		TArray<SV> Out;
		if (const FCESafActor* Actor = State->SafActors.Find(Reference))
		{
			for (const FCESafAdjustment& A : Actor->Adjustments) if (Pick(A)) Out.Add(SV::MakeInt(A.Handle));
		}
		return Array(TEXT("Int"), MoveTemp(Out));
	};
	auto ToValue = [this](const FString& Node, const FCESafTransform& T, float Weight) -> SV
	{
		SV Out = VM->NewStruct(TEXT("SAF#Transform"));
		auto Set = [&](const TCHAR* Name, SV Value) { if (SV* M = FScriptVM::StructMember(Out, FName(Name))) *M = MoveTemp(Value); };
		Set(TEXT("name"), SV::MakeString(Node));
		Set(TEXT("offset"), SV::MakeBool(true));
		Set(TEXT("x"), SV::MakeFloat(T.Position.X * Weight));
		Set(TEXT("y"), SV::MakeFloat(T.Position.Y * Weight));
		Set(TEXT("z"), SV::MakeFloat(T.Position.Z * Weight));
		Set(TEXT("yaw"), SV::MakeFloat(T.Yaw * Weight));
		Set(TEXT("pitch"), SV::MakeFloat(T.Pitch * Weight));
		Set(TEXT("roll"), SV::MakeFloat(T.Roll * Weight));
		Set(TEXT("scale"), SV::MakeFloat(1.f + (T.Scale - 1.f) * Weight));
		return Out;
	};
	auto FromValue = [](const SV& Value, FString* OutNode = nullptr)
	{
		auto F = [&](const TCHAR* Name, float Default)
		{
			const SV* M = FScriptVM::StructMember(Value, FName(Name));
			return M ? M->AsFloat() : Default;
		};
		FCESafTransform T;
		T.Position = FVector3f(F(TEXT("x"), 0.f), F(TEXT("y"), 0.f), F(TEXT("z"), 0.f));
		T.Yaw = F(TEXT("yaw"), 0.f);
		T.Pitch = F(TEXT("pitch"), 0.f);
		T.Roll = F(TEXT("roll"), 0.f);
		T.Scale = F(TEXT("scale"), 1.f);
		// (A struct never given a scale has 0: as made.)
		if (T.Scale == 0.f) T.Scale = 1.f;
		if (OutNode)
		{
			const SV* M = FScriptVM::StructMember(Value, TEXT("name"));
			*OutNode = M ? M->AsString() : FString();
		}
		return T;
	};
	// A file's adjustment onto an actor: its handle, 0 if there's no such file.
	auto Load = [this](const FFormKey& Reference, const FString& File, const FString& Esp) -> int32
	{
		FCESafAdjustment A;
		FString Name;
		if (Reference.IsNull() || !LoadSafFile(File, TEXT("adjustments"), Name, A.Nodes))
		{
			UE_LOG(LogCEWorld, Log, TEXT("SAF: no adjustment file %s"), *File);
			return 0;
		}
		A.Name = Name.IsEmpty() ? FPaths::GetBaseFilename(File) : Name;
		A.File = File;
		A.Esp = Esp;
		const int32 Handle = AddSafAdjustment(Reference, MoveTemp(A));
		UE_LOG(LogCEWorld, Log, TEXT("SAF: %s loaded onto %s (handle %d)"), *File, *Reference.ToString(), Handle);
		return Handle;
	};

	// ---- Adjustments
	V.RegisterNative(Saf, TEXT("CreateAdjustment"), [this, Ref, Str](FNativeCall& C)
	{
		FCESafAdjustment A;
		A.Name = Str(C, 1);
		A.Esp = Str(C, 2);
		C.Result = SV::MakeInt(AddSafAdjustment(Ref(C), MoveTemp(A)));
	});
	V.RegisterNative(Saf, TEXT("HasAdjustment"), [Ref, Int, Get](FNativeCall& C) { C.Result = SV::MakeBool(Get(Ref(C), Int(C, 1)) != nullptr); });
	V.RegisterNative(Saf, TEXT("RemoveAdjustment"), [this, Ref, Int](FNativeCall& C)
	{
		if (FCESafActor* Actor = State->SafActors.Find(Ref(C)))
		{
			const int32 Handle = Int(C, 1);
			if (Actor->Adjustments.RemoveAll([Handle](const FCESafAdjustment& A) { return A.Handle == Handle; })) ++Actor->Revision;
		}
	});
	V.RegisterNative(Saf, TEXT("GetAdjustmentName"), [Ref, Int, Get](FNativeCall& C)
	{
		const FCESafAdjustment* A = Get(Ref(C), Int(C, 1));
		C.Result = SV::MakeString(A ? A->Name : FString());
	});
	V.RegisterNative(Saf, TEXT("GetAdjustments"), [Ref, Str, Handles](FNativeCall& C)
	{
		const FString Esp = Str(C, 1);
		C.Result = Handles(Ref(C), [&](const FCESafAdjustment& A) { return A.Esp.Equals(Esp, ESearchCase::IgnoreCase); });
	});
	V.RegisterNative(Saf, TEXT("GetAdjustmentsByName"), [Ref, Str, Handles](FNativeCall& C)
	{
		const FString Name = Str(C, 1);
		C.Result = Handles(Ref(C), [&](const FCESafAdjustment& A) { return A.Name.Equals(Name, ESearchCase::IgnoreCase); });
	});
	V.RegisterNative(Saf, TEXT("GetAdjustmentsByType"), [Ref, Str, Handles](FNativeCall& C)
	{
		const FString Type = Str(C, 1);
		C.Result = Handles(Ref(C), [&](const FCESafAdjustment& A) { return A.Type.Equals(Type, ESearchCase::IgnoreCase); });
	});
	// The one adjustment of a type, made if there's none yet.
	V.RegisterNative(Saf, TEXT("GetAdjustmentByUniqueType"), [this, Ref, Str](FNativeCall& C)
	{
		const FFormKey R = Ref(C);
		const FString Type = Str(C, 1);
		if (const FCESafActor* Actor = State->SafActors.Find(R))
		{
			for (const FCESafAdjustment& A : Actor->Adjustments) if (A.Type.Equals(Type, ESearchCase::IgnoreCase)) { C.Result = SV::MakeInt(A.Handle); return; }
		}
		FCESafAdjustment A;
		A.Name = Type;
		A.Type = Type;
		C.Result = SV::MakeInt(AddSafAdjustment(R, MoveTemp(A)));
	});
	V.RegisterNative(Saf, TEXT("RemoveModAdjustments"), [this, Str](FNativeCall& C)
	{
		const FString Esp = Str(C, 0);
		for (TPair<FFormKey, FCESafActor>& Actor : State->SafActors)
		{
			if (Actor.Value.Adjustments.RemoveAll([&](const FCESafAdjustment& A) { return A.Esp.Equals(Esp, ESearchCase::IgnoreCase); })) ++Actor.Value.Revision;
		}
	});
	V.RegisterNative(Saf, TEXT("RemoveAllAdjustments"), [this](FNativeCall&)
	{
		for (TPair<FFormKey, FCESafActor>& Actor : State->SafActors)
		{
			if (Actor.Value.Adjustments.Num()) { Actor.Value.Adjustments.Reset(); ++Actor.Value.Revision; }
		}
	});
	V.RegisterNative(Saf, TEXT("CopyAdjustment"), [this, Ref, Int, Get](FNativeCall& C)
	{
		const FCESafAdjustment* A = Get(Ref(C), Int(C, 1));
		C.Result = SV::MakeInt(A ? AddSafAdjustment(Ref(C, 2), *A) : 0);
	});
	V.RegisterNative(Saf, TEXT("CopyAllAdjustments"), [this, Ref](FNativeCall& C)
	{
		const FCESafActor* From = State->SafActors.Find(Ref(C));
		const FFormKey To = Ref(C, 1);
		if (!From || To.IsNull()) { C.Result = SV::MakeBool(false); return; }
		const TArray<FCESafAdjustment> Copies = From->Adjustments;
		for (const FCESafAdjustment& A : Copies) AddSafAdjustment(To, A);
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(Saf, TEXT("GetAdjustmentScale"), [Ref, Int, Get](FNativeCall& C)
	{
		const FCESafAdjustment* A = Get(Ref(C), Int(C, 1));
		C.Result = SV::MakeInt(A ? FMath::RoundToInt(A->Scale * 100.f) : 0);
	});
	V.RegisterNative(Saf, TEXT("SetAdjustmentScale"), [Ref, Int, Edit](FNativeCall& C)
	{
		const float Scale = float(Int(C, 2)) / 100.f;
		Edit(Ref(C), Int(C, 1), [Scale](FCESafAdjustment& A) { A.Scale = Scale; });
	});

	// ---- Nodes
	V.RegisterNative(Saf, TEXT("GetNodeTransform"), [Ref, Str, Int, Get, ToValue](FNativeCall& C)
	{
		const FString Node = Str(C, 1);
		const FCESafAdjustment* A = Get(Ref(C), Int(C, 2));
		const FCESafTransform* T = A ? A->Find(Node) : nullptr;
		C.Result = ToValue(Node, T ? *T : FCESafTransform(), 1.f);
	});
	V.RegisterNative(Saf, TEXT("GetNodeTransformScaled"), [Ref, Str, Int, Get, ToValue](FNativeCall& C)
	{
		const FString Node = Str(C, 1);
		const FCESafAdjustment* A = Get(Ref(C), Int(C, 2));
		const FCESafTransform* T = A ? A->Find(Node) : nullptr;
		C.Result = ToValue(Node, T ? *T : FCESafTransform(), A ? A->Scale : 1.f);
	});
	for (const TCHAR* Name : { TEXT("SetNodeTransform"), TEXT("OverrideNodeTransform") })
	{
		V.RegisterNative(Saf, Name, [Ref, Str, Int, Edit, FromValue](FNativeCall& C)
		{
			const FString Node = Str(C, 1);
			if (Node.IsEmpty() || !C.Args.IsValidIndex(3)) return;
			const FCESafTransform T = FromValue(C.Args[3]);
			Edit(Ref(C), Int(C, 2), [&](FCESafAdjustment& A) { A.Set(Node, T); });
		});
	}
	V.RegisterNative(Saf, TEXT("ResetNodeTransform"), [Ref, Str, Int, Edit](FNativeCall& C)
	{
		const FString Node = Str(C, 1);
		Edit(Ref(C), Int(C, 2), [&](FCESafAdjustment& A) { A.Reset(Node); });
	});
	V.RegisterNative(Saf, TEXT("GetAllNodeTransforms"), [Ref, Int, Get, ToValue](FNativeCall& C)
	{
		TArray<SV> Out;
		if (const FCESafAdjustment* A = Get(Ref(C), Int(C, 1)))
		{
			for (const TPair<FString, FCESafTransform>& N : A->Nodes) Out.Add(ToValue(N.Key, N.Value, 1.f));
		}
		C.Result = Array(TEXT("SAF#Transform"), MoveTemp(Out));
	});
	for (const bool bReplace : { false, true })
	{
		V.RegisterNative(Saf, bReplace ? TEXT("OverrideAllNodeTransforms") : TEXT("SetAllNodeTransforms"), [bReplace, Ref, Int, Edit, FromValue](FNativeCall& C)
		{
			if (!C.Args.IsValidIndex(2) || !C.Args[2].Array) return;
			const TArray<SV> Items = C.Args[2].Array->Items;
			Edit(Ref(C), Int(C, 1), [&](FCESafAdjustment& A)
			{
				if (bReplace) A.Nodes.Reset();
				for (const SV& Item : Items)
				{
					FString Node;
					const FCESafTransform T = FromValue(Item, &Node);
					if (!Node.IsEmpty()) A.Set(Node, T);
				}
			});
		});
	}
	V.RegisterNative(Saf, TEXT("ResetAllNodeTransforms"), [Ref, Int, Edit](FNativeCall& C)
	{
		Edit(Ref(C), Int(C, 1), [](FCESafAdjustment& A) { A.Nodes.Reset(); });
	});

	// ---- Files
	V.RegisterNative(Saf, TEXT("LoadAdjustment"), [Ref, Str, Load](FNativeCall& C) { C.Result = SV::MakeInt(Load(Ref(C), Str(C, 1), Str(C, 2))); });
	V.RegisterNative(Saf, TEXT("LoadCachedAdjustment"), [Ref, Str, Load](FNativeCall& C) { C.Result = SV::MakeInt(Load(Ref(C), Str(C, 1), Str(C, 2))); });
	V.RegisterNative(Saf, TEXT("CacheAdjustment"), [](FNativeCall&) {});
	V.RegisterNative(Saf, TEXT("GetAdjustmentFile"), [this, Ref, Str](FNativeCall& C)
	{
		const FString File = Str(C, 1);
		int32 Handle = 0;
		if (const FCESafActor* Actor = State->SafActors.Find(Ref(C)))
		{
			for (const FCESafAdjustment& A : Actor->Adjustments) if (A.File.Equals(File, ESearchCase::IgnoreCase)) { Handle = A.Handle; break; }
		}
		C.Result = SV::MakeInt(Handle);
	});
	V.RegisterNative(Saf, TEXT("RemoveAdjustmentFile"), [this, Ref, Str](FNativeCall& C)
	{
		const FString File = Str(C, 1);
		if (FCESafActor* Actor = State->SafActors.Find(Ref(C)))
		{
			if (Actor->Adjustments.RemoveAll([&](const FCESafAdjustment& A) { return A.File.Equals(File, ESearchCase::IgnoreCase); })) ++Actor->Revision;
		}
	});
	V.RegisterNative(Saf, TEXT("SaveAdjustment"), [Ref, Str, Int, Get](FNativeCall& C)
	{
		const FCESafAdjustment* A = Get(Ref(C), Int(C, 2));
		if (!A) return;
		const FString Path = SavedAdjustmentPath(Str(C, 1), TEXT("adjustments"));
		if (Path.IsEmpty())
		{
			UE_LOG(LogCEWorld, Warning, TEXT("SAF: refused to save adjustment %s as %s"), *A->Name, *Str(C, 1));
			return;
		}
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
		const bool bSaved = FFileHelper::SaveStringToFile(CESaf::Write(A->Name, A->Nodes), *Path);
		UE_LOG(LogCEWorld, Log, TEXT("SAF: adjustment %s saved to %s%s"), *A->Name, *Path, bSaved ? TEXT("") : TEXT(" (failed)"));
	});
	// Whole-skeleton poses (CESamPosing.cpp): Saved/Setups/<setup>/SAF/Poses first, then Data/F4SE/Plugins/SAF/Poses.
	V.RegisterNative(Saf, TEXT("LoadPose"), [this, Ref, Str](FNativeCall& C) { CESam::LoadPose(*this, Ref(C), Str(C, 1)); });
	V.RegisterNative(Saf, TEXT("SavePose"), [this, Ref, Str](FNativeCall& C) { CESam::SavePose(*this, Ref(C), Str(C, 1)); });
	V.RegisterNative(Saf, TEXT("ResetPose"), [this, Ref](FNativeCall& C) { CESam::ResetPose(*this, Ref(C)); });

	// ---- The skeleton's nodes (from the SAF node maps: Data/F4SE/Plugins/SAF/NodeMaps/*.txt)
	TSharedRef<TArray<FString>> NodeNames = MakeShared<TArray<FString>>();
	for (const FString& Path : Data->GetVfs().FindPaths(TEXT("f4se/plugins/saf/nodemaps/"), TEXT(".txt")))
	{
		TArray64<uint8> Bytes;
		FString Error, Text;
		if (!Data->GetVfs().ReadFile(Path, Bytes, Error)) continue;
		FFileHelper::BufferToString(Text, Bytes.GetData(), int32(Bytes.Num()));
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines);
		bool bNodes = false;
		for (FString Line : Lines)
		{
			Line.TrimStartAndEndInline();
			if (Line.IsEmpty()) continue;
			// "key<tab>value" lines: the header (mod, race, sex, type) and "Category<tab>name".
			if (Line.Contains(TEXT("\t"))) { bNodes |= Line.StartsWith(TEXT("Category")); continue; }
			if (bNodes) NodeNames->AddUnique(Line);
		}
	}
	UE_LOG(LogCEWorld, Log, TEXT("SAF: %d nodes in the node maps"), NodeNames->Num());
	// Which side a node is on, by its name (LArm_Hand, RLeg_Calf, Breast_L, ...): -1 left, 1 right, 0 the middle.
	auto Side = [](const FString& N)
	{
		auto Is = [&N](TCHAR S) { return (N.Len() > 1 && N[0] == S && (FChar::IsUpper(N[1]) || N[1] == TEXT('_'))) || N.EndsWith(FString::Printf(TEXT("_%c"), S))
			|| N.Contains(FString::Printf(TEXT("_%c_"), S)); };
		return Is(TEXT('L')) ? -1 : Is(TEXT('R')) ? 1 : 0;
	};
	auto Names = [NodeNames, Side](int32 Which) // 2 all, else the side
	{
		TArray<SV> Out;
		for (const FString& N : *NodeNames) if (Which == 2 || Side(N) == Which) Out.Add(SV::MakeString(N));
		return Array(TEXT("String"), MoveTemp(Out));
	};
	V.RegisterNative(Saf, TEXT("GetAllNodeNames"), [Names](FNativeCall& C) { C.Result = Names(2); });
	V.RegisterNative(Saf, TEXT("GetBaseNodeNames"), [Names](FNativeCall& C) { C.Result = Names(2); });
	V.RegisterNative(Saf, TEXT("GetCenterNodeNames"), [Names](FNativeCall& C) { C.Result = Names(0); });
	V.RegisterNative(Saf, TEXT("GetLeftNodeNames"), [Names](FNativeCall& C) { C.Result = Names(-1); });
	V.RegisterNative(Saf, TEXT("GetRightNodeNames"), [Names](FNativeCall& C) { C.Result = Names(1); });

	// ---- Eyes and settings
	V.RegisterNative(Saf, TEXT("GetEyeCoords"), [this, Ref](FNativeCall& C)
	{
		const FCESafActor* Actor = State->SafActors.Find(Ref(C));
		const FVector2f E = Actor ? Actor->EyeCoords : FVector2f::ZeroVector;
		C.Result = Array(TEXT("Float"), { SV::MakeFloat(E.X), SV::MakeFloat(E.Y) });
	});
	V.RegisterNative(Saf, TEXT("SetEyeCoords"), [this, Ref](FNativeCall& C)
	{
		const FFormKey R = Ref(C);
		if (R.IsNull() || C.Args.Num() < 3) return;
		State->SafActors.FindOrAdd(R).EyeCoords = FVector2f(C.Args[1].AsFloat(), C.Args[2].AsFloat());
	});
	TSharedRef<TArray<bool>> Hacks = MakeShared<TArray<bool>>(TArray<bool>{ false, false, false });
	const TCHAR* HackNames[] = { TEXT("Blink"), TEXT("EyeTracking"), TEXT("Morphs") };
	for (int32 i = 0; i < 3; ++i)
	{
		V.RegisterNative(Saf, *FString::Printf(TEXT("Get%sHack"), HackNames[i]), [Hacks, i](FNativeCall& C) { C.Result = SV::MakeBool((*Hacks)[i]); });
		V.RegisterNative(Saf, *FString::Printf(TEXT("Set%sHack"), HackNames[i]), [Hacks, i](FNativeCall& C) { (*Hacks)[i] = C.Args.Num() && C.Args[0].AsBool(); });
	}
}
