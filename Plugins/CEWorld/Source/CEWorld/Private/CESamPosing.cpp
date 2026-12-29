// SPDX-License-Identifier: MIT
// The Screen Archer Menu's posing (CESamPosing.h), done by the engine over SAF's adjustments (CESafNatives.cpp keeps
// them per actor in the script state). Worked out from the mod's data files (SAM/Menus/*.txt, SAM/Idles/*.json), its
// documentation and its menu's use of them; nothing of the mod's plugins is used.
//
// - Edits change FCEScriptState::SafActors as SAF's natives do (the actor's Revision bumped), so characters draw them
//   (ACECharacter::BoneAdjustments, replicated) and script saves keep them.
// - Undo / redo: per actor, each step an adjustment's nodes before and after (StartBoneEdit..EndBoneEdit is one step;
//   a change made outside one is a step of its own). Not saved.
// - Poses are SAF v1 files with "type": "pose", holding every node's offset of the actor folded into one; loading one
//   replaces the actor's "pose" adjustments with it. The offsets go on top of the animation (play the A-pose idle first
//   for a still pose).
// - Files are written under Saved/Setups/<setup>/SAF/{adjustments,poses} only; reads look there first, then the data.

#include "CEWorld/CESamPosing.h"
#include "CESamPrivate.h"
#include "CEScriptState.h"
#include "CEData/ActorRecords.h"
#include "CEData/FormDatabase.h"
#include "CEData/PluginHeader.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

using namespace CEScript;

// ---------------------------------------------------------------------------------------------------- private access

FCEScriptState* FCESamAccess::State(const UCEScriptSubsystem& S) { return S.State.Get(); }
FFormKey FCESamAccess::ConsoleSelected(const UCEScriptSubsystem& S) { return S.ConsoleSelectedReference(); }
int32 FCESamAccess::AddAdjustment(UCEScriptSubsystem& S, const FFormKey& Actor, FCESafAdjustment Adjustment) { return S.AddSafAdjustment(Actor, MoveTemp(Adjustment)); }
FScriptValue FCESamAccess::FormValue(UCEScriptSubsystem& S, const FFormKey& Form, FName Type) { return S.FormValue(Form, Type); }
FFormKey FCESamAccess::FormOf(const UCEScriptSubsystem& S, const TSharedPtr<FScriptInstance>& Instance) { return S.FormOf(Instance); }
FScriptVM* FCESamAccess::VM(UCEScriptSubsystem& S) { return S.EnsureVM() ? S.VM.Get() : nullptr; }

bool FCESamAccess::IsActor(const UCEScriptSubsystem& S, const FFormKey& Reference)
{
	if (Reference.IsNull()) return false;
	if (UCEScriptSubsystem::IsPlayerReference(Reference)) return true;
	if (const FCEScriptState* St = State(S))
	{
		if (const FFormKey* Base = St->Created.Find(Reference))
		{
			const uint32 Type = S.FormType(*Base);
			return Type == CEData::MakeTag("NPC_") || Type == CEData::MakeTag("LVLN");
		}
	}
	return S.FormType(Reference) == CEData::MakeTag("ACHR");
}

namespace CESamPosingLocal
{
	/** Per script subsystem; weak keys (no UObjects held), stale ones dropped as they're found. Game thread. */
	TMap<TWeakObjectPtr<const UCEScriptSubsystem>, TUniquePtr<FCESamAccess::FSamData>>& AllData()
	{
		static TMap<TWeakObjectPtr<const UCEScriptSubsystem>, TUniquePtr<FCESamAccess::FSamData>> Map;
		return Map;
	}
}

FCESamAccess::FSamData& FCESamAccess::Data(const UCEScriptSubsystem& S)
{
	auto& Map = CESamPosingLocal::AllData();
	for (auto It = Map.CreateIterator(); It; ++It) if (!It.Key().IsValid()) It.RemoveCurrent();
	TUniquePtr<FSamData>& D = Map.FindOrAdd(TWeakObjectPtr<const UCEScriptSubsystem>(&S));
	if (!D) D = MakeUnique<FSamData>();
	const void* ForData = S.GameData().Get();
	if (D->ForData != ForData)
	{
		// Other game data (a setup switched): its files read again.
		const float Roll = D->FlyCamRoll;
		*D = FSamData();
		D->ForData = ForData;
		D->FlyCamRoll = Roll;
	}
	return *D;
}

void FCESamAccess::Reload(const UCEScriptSubsystem& S)
{
	FSamData& D = Data(S);
	D.bMenusRead = D.bIdlesRead = false;
	D.MenuFiles.Reset();
	D.RaceIdles.Reset();
}

// ---------------------------------------------------------------------------------------------------- pure parts

namespace CESamDetail
{
	bool SameNodes(const FNodes& A, const FNodes& B)
	{
		auto Covers = [](const FNodes& X, const FNodes& Y)
		{
			for (const TPair<FString, FCESafTransform>& N : X)
			{
				const TPair<FString, FCESafTransform>* M = Y.FindByPredicate([&](const TPair<FString, FCESafTransform>& O) { return O.Key.Equals(N.Key, ESearchCase::IgnoreCase); });
				if (M ? !(M->Value == N.Value) : !N.Value.IsIdentity()) return false;
			}
			return true;
		};
		return Covers(A, B) && Covers(B, A);
	}

	void FHistory::Begin(const FCESafActor& Actor, int32 Handle)
	{
		if (bOpen) End(Actor);
		const FCESafAdjustment* A = Actor.Find(Handle);
		if (!A) return;
		bOpen = true;
		OpenHandle = Handle;
		OpenBefore = A->Nodes;
	}

	bool FHistory::End(const FCESafActor& Actor)
	{
		if (!bOpen) return false;
		bOpen = false;
		FNodes Before = MoveTemp(OpenBefore);
		OpenBefore.Reset();
		const FCESafAdjustment* A = Actor.Find(OpenHandle);
		if (!A || SameNodes(Before, A->Nodes)) return false;
		Record(OpenHandle, MoveTemp(Before), A->Nodes);
		return true;
	}

	void FHistory::Record(int32 Handle, FNodes Before, FNodes After)
	{
		FHistoryStep& Step = Undo.AddDefaulted_GetRef();
		Step.Handle = Handle;
		Step.Before = MoveTemp(Before);
		Step.After = MoveTemp(After);
		if (Undo.Num() > MaxSteps) Undo.RemoveAt(0, Undo.Num() - MaxSteps);
		Redo.Reset();
	}

	bool FHistory::StepUndo(FCESafActor& Actor)
	{
		if (bOpen) End(Actor);
		while (Undo.Num())
		{
			FHistoryStep Step = Undo.Pop();
			FCESafAdjustment* A = Actor.Find(Step.Handle);
			if (!A) continue; // its adjustment is gone: nothing to put back
			A->Nodes = Step.Before;
			++Actor.Revision;
			Redo.Add(MoveTemp(Step));
			return true;
		}
		return false;
	}

	bool FHistory::StepRedo(FCESafActor& Actor)
	{
		if (bOpen) End(Actor);
		while (Redo.Num())
		{
			FHistoryStep Step = Redo.Pop();
			FCESafAdjustment* A = Actor.Find(Step.Handle);
			if (!A) continue;
			A->Nodes = Step.After;
			++Actor.Revision;
			Undo.Add(MoveTemp(Step));
			return true;
		}
		return false;
	}

	FNodes ComposedNodes(const FCESafActor& Actor)
	{
		FNodes Out;
		for (const FCESafAdjustment& A : Actor.Adjustments)
		{
			const float W = A.Scale;
			if (FMath::IsNearlyZero(W)) continue;
			for (const TPair<FString, FCESafTransform>& N : A.Nodes)
			{
				if (N.Value.IsIdentity()) continue;
				TPair<FString, FCESafTransform>* Into = Out.FindByPredicate([&](const TPair<FString, FCESafTransform>& O) { return O.Key.Equals(N.Key, ESearchCase::IgnoreCase); });
				if (!Into) Into = &Out.Emplace_GetRef(N.Key, FCESafTransform());
				FCESafTransform& T = Into->Value;
				T.Position += N.Value.Position * W;
				T.Yaw += N.Value.Yaw * W;
				T.Pitch += N.Value.Pitch * W;
				T.Roll += N.Value.Roll * W;
				T.Scale *= 1.f + (N.Value.Scale - 1.f) * W;
			}
		}
		return Out;
	}

	int32 ApplyPose(FCESafActor& Actor, int32 Handle, const FString& Name, const FString& File, FNodes Nodes)
	{
		Actor.Adjustments.RemoveAll([](const FCESafAdjustment& A) { return A.Type.Equals(TEXT("pose"), ESearchCase::IgnoreCase); });
		FCESafAdjustment A;
		A.Handle = Handle;
		A.Name = Name;
		A.File = File;
		A.Type = TEXT("pose");
		A.Nodes = MoveTemp(Nodes);
		const int32 Index = Actor.Adjustments.Add(MoveTemp(A));
		++Actor.Revision;
		return Index;
	}

	FCESafTransform Negated(const FCESafTransform& T)
	{
		FCESafTransform Out;
		Out.Position = -T.Position;
		Out.Yaw = -T.Yaw;
		Out.Pitch = -T.Pitch;
		Out.Roll = -T.Roll;
		Out.Scale = T.Scale > UE_KINDA_SMALL_NUMBER ? 1.f / T.Scale : 1.f;
		return Out;
	}

	FString GetFilename(const FString& Path)
	{
		return FPaths::GetBaseFilename(Path.Replace(TEXT("\\"), TEXT("/")));
	}

	FString GetRelativePath(const FString& Root, const FString& Extension, const FString& Path)
	{
		FString P = Path.Replace(TEXT("/"), TEXT("\\"));
		FString R = Root.Replace(TEXT("/"), TEXT("\\"));
		while (R.EndsWith(TEXT("\\"))) R.LeftChopInline(1);
		if (!R.IsEmpty() && P.StartsWith(R, ESearchCase::IgnoreCase) && (P.Len() == R.Len() || P[R.Len()] == TEXT('\\'))) P.RightChopInline(R.Len());
		while (P.StartsWith(TEXT("\\"))) P.RightChopInline(1);
		if (!Extension.IsEmpty() && P.EndsWith(Extension, ESearchCase::IgnoreCase)) P.LeftChopInline(Extension.Len());
		return P;
	}

	FString DataFolder(const FString& Folder)
	{
		FString F = Folder.TrimStartAndEnd().Replace(TEXT("\\"), TEXT("/")).ToLower();
		while (F.StartsWith(TEXT("/"))) F.RightChopInline(1);
		if (F.StartsWith(TEXT("data/"))) F.RightChopInline(5);
		while (F.EndsWith(TEXT("/"))) F.LeftChopInline(1);
		return F;
	}
}

// ---------------------------------------------------------------------------------------------------- helpers

namespace CESamPosingLocal
{
	using namespace CESamDetail;
	static const TCHAR* const SafRoot = TEXT("f4se/plugins/saf/"); // 17 characters

	bool IsHost(const UCEScriptSubsystem& S)
	{
		const UWorld* World = S.GetWorld();
		return !World || World->GetNetMode() != NM_Client;
	}

	FFormKey HumanRace() { return FFormKey(FName(TEXT("Fallout4.esm")), 0x013746); }

	FCESafActor* SafActor(const UCEScriptSubsystem& S, const FFormKey& Actor)
	{
		FCEScriptState* St = FCESamAccess::State(S);
		return St && !Actor.IsNull() ? St->SafActors.Find(Actor) : nullptr;
	}

	FHistory& History(const UCEScriptSubsystem& S, const FFormKey& Actor) { return FCESamAccess::Data(S).Histories.FindOrAdd(Actor); }

	/** Changes one adjustment (the actor drawn again); a step of undo unless an edit is open on it. */
	bool Change(UCEScriptSubsystem& S, const FFormKey& Actor, int32 Handle, TFunctionRef<void(FCESafAdjustment&)> Edit)
	{
		if (!IsHost(S)) return false;
		FCESafActor* A = SafActor(S, Actor);
		FCESafAdjustment* Adj = A ? A->Find(Handle) : nullptr;
		if (!Adj) return false;
		FNodes Before = Adj->Nodes;
		Edit(*Adj);
		++A->Revision;
		FHistory& H = History(S, Actor);
		if (!(H.bOpen && H.OpenHandle == Handle) && !SameNodes(Before, Adj->Nodes)) H.Record(Handle, MoveTemp(Before), Adj->Nodes);
		return true;
	}

	/** Saved/Setups/<setup>/SAF as a full path (files listed from it are full paths too). */
	FString SavedSafDir() { return FPaths::ConvertRelativePathToFull(FPaths::Combine(FCEGameData::SavedDir(), TEXT("SAF"))); }

	/** Reads a text file of the data (VFS). */
	bool ReadData(const UCEScriptSubsystem& S, const FString& DataPath, FString& Out)
	{
		const TSharedPtr<const FCEGameData> Data = S.GameData();
		TArray64<uint8> Bytes;
		FString Error;
		if (!Data || !Data->GetVfs().ReadFile(DataPath, Bytes, Error)) return false;
		FFileHelper::BufferToString(Out, Bytes.GetData(), int32(Bytes.Num()));
		return true;
	}

	/** A file's name under a SAF folder ("sub/mine"), from a name, a name with .json or a data path. */
	FString NameUnder(const FString& Name, const TCHAR* Folder)
	{
		FString D = DataFolder(Name);
		const FString Prefix = FString(SafRoot) + Folder + TEXT("/");
		if (D.StartsWith(Prefix)) D.RightChopInline(Prefix.Len());
		if (D.EndsWith(TEXT(".json"))) D.LeftChopInline(5);
		return D;
	}

	/** Where a file named Name (under Folder) is written: Saved/Setups/<setup>/SAF/<folder>/<name>.json; "" if the name
	 *  would leave that folder ("..", absolute, ':'): scripts and typed names never write elsewhere. */
	FString SavedPath(const FString& Name, const TCHAR* Folder)
	{
		return CESaf::SavedFilePath(SavedSafDir(), NameUnder(Name, Folder), Folder);
	}

	/**
	 * An adjustment or pose file by what the menu or a script names: a full path on disk (one listed from Saved), a data
	 * path ("Data\F4SE\Plugins\SAF\Poses\Sub\Mine.json"), or a name under Folder ("Sub\Mine"). Saved first, then the data.
	 * OutName: the file as a name under Folder ("sub/mine"), what SAF calls the adjustment's file.
	 */
	bool ReadSafFile(const UCEScriptSubsystem& S, const FString& Path, const TCHAR* Folder, FString& OutText, FString& OutName)
	{
		if (Path.TrimStartAndEnd().IsEmpty()) return false;
		if (!FPaths::IsRelative(Path))
		{
			// A full path only if it's one of Saved's SAF files (".." collapsed first); anything else is refused.
			const FString Full = FPaths::ConvertRelativePathToFull(Path);
			if (!CESaf::IsSavedFile(SavedSafDir(), Full, Folder))
			{
				UE_LOG(LogCEWorld, Warning, TEXT("SAM: refused to read %s (not under Saved's SAF/%s)"), *Path, Folder);
				return false;
			}
			if (!FFileHelper::LoadFileToString(OutText, *Full)) return false;
			const FString Root = FPaths::Combine(SavedSafDir(), Folder).Replace(TEXT("\\"), TEXT("/")) + TEXT("/");
			OutName = NameUnder(Full.Replace(TEXT("\\"), TEXT("/")).RightChop(Root.Len()), Folder);
			return true;
		}
		// Otherwise a data path or a name: read through the VFS (and Saved), never with "..", ':' and the like.
		if (!CESaf::IsSafeName(DataFolder(Path)))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("SAM: refused file name %s"), *Path);
			return false;
		}
		FString D = DataFolder(Path);
		if (!D.StartsWith(TEXT("f4se/"))) D = CESaf::AdjustmentPath(Path, Folder);
		else if (!D.EndsWith(TEXT(".json"))) D += TEXT(".json");
		OutName = NameUnder(D, Folder);
		const FString Saved = D.StartsWith(FString(SafRoot) + Folder + TEXT("/")) ? SavedPath(OutName, Folder) : FString();
		if (!Saved.IsEmpty() && FFileHelper::LoadFileToString(OutText, *Saved)) return true;
		return ReadData(S, D, OutText);
	}

	bool WriteFile(const FString& Path, const FString& Text)
	{
		if (Path.IsEmpty()) return false; // (a refused name: SavedPath)
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
		return FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	/** .json files under a data folder: the data's, and Saved's for SAF's folders (a saved one hides a data one of the
	 *  same label), by label. */
	TArray<CESam::FPoseFile> ListFiles(const UCEScriptSubsystem& S, const FString& Folder)
	{
		TMap<FString, CESam::FPoseFile> ByLabel;
		auto Label = [](const FString& Rel) { return FPaths::ChangeExtension(Rel, TEXT("")).Replace(TEXT("/"), TEXT("\\")); };
		if (const TSharedPtr<const FCEGameData> Data = S.GameData())
		{
			const FString Prefix = Folder + TEXT("/");
			for (const FString& P : Data->GetVfs().FindPaths(Prefix, TEXT(".json")))
			{
				CESam::FPoseFile F;
				F.Label = Label(P.RightChop(Prefix.Len()));
				F.Path = P;
				ByLabel.Add(F.Label.ToLower(), F);
			}
		}
		if (Folder.StartsWith(SafRoot))
		{
			const FString Dir = FPaths::Combine(SavedSafDir(), Folder.RightChop(17));
			TArray<FString> Found;
			IFileManager::Get().FindFilesRecursive(Found, *Dir, TEXT("*.json"), true, false);
			const FString Root = Dir.Replace(TEXT("\\"), TEXT("/")) + TEXT("/");
			for (const FString& Full : Found)
			{
				const FString Norm = Full.Replace(TEXT("\\"), TEXT("/"));
				if (!Norm.StartsWith(Root, ESearchCase::IgnoreCase)) continue;
				CESam::FPoseFile F;
				F.Label = Label(Norm.RightChop(Root.Len()));
				F.Path = Full;
				ByLabel.Add(F.Label.ToLower(), F);
			}
		}
		TArray<CESam::FPoseFile> Out;
		ByLabel.GenerateValueArray(Out);
		Out.Sort([](const CESam::FPoseFile& A, const CESam::FPoseFile& B) { return A.Label.Compare(B.Label, ESearchCase::IgnoreCase) < 0; });
		return Out;
	}

	FFormKey FormFromHex(const FString& Mod, const FString& Hex)
	{
		const FString H = Hex.TrimStartAndEnd();
		if (H.IsEmpty()) return FFormKey();
		const FString Plugin = Mod.TrimStartAndEnd();
		return FFormKey(FName(Plugin.IsEmpty() ? TEXT("Fallout4.esm") : *Plugin), uint32(FParse::HexNumber(*H)));
	}

	FFormKey BaseOf(const UCEScriptSubsystem& S, const FFormKey& Actor)
	{
		if (UCEScriptSubsystem::IsPlayerReference(Actor)) return FFormKey(FName(TEXT("Fallout4.esm")), 0x000007);
		if (S.ActorBaseOf)
		{
			const FFormKey Base = S.ActorBaseOf(Actor);
			if (!Base.IsNull()) return Base;
		}
		if (const FCEScriptState* St = FCESamAccess::State(S)) if (const FFormKey* Base = St->Created.Find(Actor)) return *Base;
		FRecordData R;
		return S.ReadRecord(Actor, R) ? R.GetFormKey(CEData::MakeTag("NAME")) : FFormKey();
	}

	FFormKey RaceOf(const UCEScriptSubsystem& S, const FFormKey& Actor)
	{
		if (const FCEScriptState* St = FCESamAccess::State(S))
		{
			if (const TMap<FFormKey, FFormKey>* Set = St->RefForms.Find(TEXT("Race"))) if (const FFormKey* Race = Set->Find(Actor)) return *Race;
		}
		FRecordData R;
		const FFormKey Base = BaseOf(S, Actor);
		return !Base.IsNull() && S.ReadRecord(Base, R) ? R.GetFormKey(CEData::MakeTag("RNAM")) : FFormKey();
	}

	bool IsFemale(const UCEScriptSubsystem& S, const FFormKey& Actor)
	{
		return S.SexOf(UCEScriptSubsystem::IsPlayerReference(Actor) ? Actor : BaseOf(S, Actor)) == 1;
	}

	void EnsureMenus(const UCEScriptSubsystem& S, FCESamAccess::FSamData& D)
	{
		if (D.bMenusRead) return;
		D.bMenusRead = true;
		const TSharedPtr<const FCEGameData> Data = S.GameData();
		if (!Data) return;
		// SAM's menu files, and SAF's node maps (the same shape, "type nodes": categories Pose, Offset, Center, Mirror).
		for (const TCHAR* Folder : { TEXT("f4se/plugins/sam/menus/"), TEXT("f4se/plugins/saf/nodemaps/") })
		{
			for (const FString& Path : Data->GetVfs().FindPaths(Folder, TEXT(".txt")))
			{
				FString Text;
				CESam::FMenuFile File;
				if (ReadData(S, Path, Text) && CESam::ParseMenuFile(Text, File)) D.MenuFiles.Add(MoveTemp(File));
			}
		}
		UE_LOG(LogCEWorld, Log, TEXT("SAM: %d menu files"), D.MenuFiles.Num());
	}

	/** The menu files of a type for the actor: its race and sex, else its race, else the human race's. */
	TArray<const CESam::FMenuFile*> MenuFilesFor(const UCEScriptSubsystem& S, const FFormKey& Actor, const TCHAR* Type)
	{
		FCESamAccess::FSamData& D = FCESamAccess::Data(S);
		EnsureMenus(S, D);
		const FFormKey Race = RaceOf(S, Actor);
		const bool bFemale = IsFemale(S, Actor);
		auto Pick = [&](const FFormKey& R, bool bSex)
		{
			TArray<const CESam::FMenuFile*> Out;
			if (R.IsNull()) return Out;
			for (const CESam::FMenuFile& F : D.MenuFiles)
			{
				if (!F.Type.Equals(Type, ESearchCase::IgnoreCase) || FormFromHex(F.Mod, F.Race) != R) continue;
				if (bSex && !F.Sex.IsEmpty() && F.Sex.Equals(TEXT("female"), ESearchCase::IgnoreCase) != bFemale) continue;
				Out.Add(&F);
			}
			return Out;
		};
		TArray<const CESam::FMenuFile*> Files = Pick(Race, true);
		if (Files.IsEmpty()) Files = Pick(Race, false);
		if (Files.IsEmpty()) Files = Pick(HumanRace(), true);
		if (Files.IsEmpty()) Files = Pick(HumanRace(), false);
		return Files;
	}

	/** Categories of several files, those of the same label merged (ZeX's add to the human's). */
	TArray<CESam::FBoneCategory> Merge(const TArray<const CESam::FMenuFile*>& Files)
	{
		TArray<CESam::FBoneCategory> Out;
		for (const CESam::FMenuFile* F : Files)
		{
			for (const CESam::FBoneCategory& C : F->Categories)
			{
				CESam::FBoneCategory* Into = Out.FindByPredicate([&](const CESam::FBoneCategory& O) { return O.Label.Equals(C.Label, ESearchCase::IgnoreCase); });
				if (!Into) { Out.Add(C); continue; }
				for (int32 i = 0; i < C.Bones.Num(); ++i)
				{
					if (Into->Bones.ContainsByPredicate([&](const FString& B) { return B.Equals(C.Bones[i], ESearchCase::IgnoreCase); })) continue;
					Into->Bones.Add(C.Bones[i]);
					Into->BoneLabels.Add(C.BoneLabels.IsValidIndex(i) ? C.BoneLabels[i] : C.Bones[i]);
				}
			}
		}
		return Out;
	}

	FString JsonString(const TSharedPtr<FJsonObject>& O, const TCHAR* Field)
	{
		FString V;
		if (O.IsValid()) O->TryGetStringField(Field, V);
		return V;
	}

	TSharedPtr<FJsonObject> JsonObject(const TSharedPtr<FJsonObject>& O, const TCHAR* Field)
	{
		const TSharedPtr<FJsonObject>* Out = nullptr;
		return O.IsValid() && O->TryGetObjectField(Field, Out) && Out ? *Out : TSharedPtr<FJsonObject>();
	}

	void EnsureIdles(const UCEScriptSubsystem& S, FCESamAccess::FSamData& D)
	{
		if (D.bIdlesRead) return;
		D.bIdlesRead = true;
		const TSharedPtr<const FCEGameData> Data = S.GameData();
		if (!Data) return;
		for (const FString& Path : Data->GetVfs().FindPaths(TEXT("f4se/plugins/sam/idles/"), TEXT(".json")))
		{
			FString Text;
			TSharedPtr<FJsonObject> Root;
			if (!ReadData(S, Path, Text) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid())
			{
				UE_LOG(LogCEWorld, Warning, TEXT("SAM: can't read %s"), *Path);
				continue;
			}
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Entry : Root->Values)
			{
				const TSharedPtr<FJsonObject>* EP = nullptr;
				if (!Entry.Value.IsValid() || !Entry.Value->TryGetObject(EP) || !EP || !EP->IsValid()) continue;
				const TSharedPtr<FJsonObject> E = *EP;
				auto Idle = [&](const TCHAR* Field)
				{
					const TSharedPtr<FJsonObject> O = JsonObject(E, Field);
					return O.IsValid() ? FormFromHex(JsonString(O, TEXT("mod")), JsonString(O, TEXT("idle"))) : FFormKey();
				};
				FCESamAccess::FSamData::FRaceIdles R;
				R.Race = FormFromHex(JsonString(E, TEXT("mod")), JsonString(E, TEXT("race")));
				R.Reset = Idle(TEXT("reset"));
				R.APose = Idle(TEXT("apose"));
				if (const TSharedPtr<FJsonObject> Filter = JsonObject(E, TEXT("filter")))
				{
					R.Behavior = JsonString(Filter, TEXT("behavior")).Replace(TEXT("/"), TEXT("\\")).ToLower();
					R.Event = JsonString(Filter, TEXT("event"));
				}
				if (!R.Race.IsNull()) D.RaceIdles.Add(MoveTemp(R));
			}
		}
		UE_LOG(LogCEWorld, Log, TEXT("SAM: idles for %d races"), D.RaceIdles.Num());
	}

	const FCESamAccess::FSamData::FRaceIdles* RaceIdlesFor(const UCEScriptSubsystem& S, const FFormKey& Actor)
	{
		FCESamAccess::FSamData& D = FCESamAccess::Data(S);
		EnsureIdles(S, D);
		const FFormKey Race = RaceOf(S, Actor);
		for (const FCESamAccess::FSamData::FRaceIdles& R : D.RaceIdles) if (R.Race == Race) return &R;
		for (const FCESamAccess::FSamData::FRaceIdles& R : D.RaceIdles) if (R.Race == HumanRace()) return &R;
		return nullptr;
	}

	FString IdleEditorId(const UCEScriptSubsystem& S, const FFormKey& Idle)
	{
		FRecordData R;
		FIdleInfo Info;
		if (Idle.IsNull() || !S.ReadRecord(Idle, R) || !CEData::DecodeIdle(R, Info)) return FString();
		return Info.EditorId;
	}
}

// ---------------------------------------------------------------------------------------------------- the interface

namespace CESam
{
	using namespace CESamPosingLocal;

	FFormKey Target(const UCEScriptSubsystem& S)
	{
		const FFormKey Selected = FCESamAccess::ConsoleSelected(S);
		return Selected.IsNull() ? UCEScriptSubsystem::PlayerReference() : Selected;
	}

	TArray<FBoneCategory> BoneCategories(const UCEScriptSubsystem& S, FFormKey Actor) { return Merge(MenuFilesFor(S, Actor, TEXT("pose"))); }
	TArray<FBoneCategory> BoneGroups(const UCEScriptSubsystem& S, FFormKey Actor) { return Merge(MenuFilesFor(S, Actor, TEXT("groups"))); }

	TArray<FAdjustmentRow> Adjustments(const UCEScriptSubsystem& S, FFormKey Actor)
	{
		TArray<FAdjustmentRow> Out;
		if (const FCESafActor* A = SafActor(S, Actor))
		{
			for (const FCESafAdjustment& Adj : A->Adjustments)
			{
				FAdjustmentRow& Row = Out.AddDefaulted_GetRef();
				Row.Handle = Adj.Handle;
				Row.Name = Adj.Name;
				Row.Scale = Adj.Scale;
				Row.Type = Adj.Type;
				Row.bFromFile = !Adj.File.IsEmpty();
			}
		}
		return Out;
	}

	int32 NewAdjustment(UCEScriptSubsystem& S, FFormKey Actor, const FString& Name)
	{
		if (!IsHost(S) || Actor.IsNull()) return 0;
		FCESafAdjustment A;
		A.Name = Name.TrimStartAndEnd().IsEmpty() ? FString(TEXT("New Adjustment")) : Name.TrimStartAndEnd();
		return FCESamAccess::AddAdjustment(S, Actor, MoveTemp(A));
	}

	bool RemoveAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle)
	{
		FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr;
		if (!A || !A->Adjustments.RemoveAll([Handle](const FCESafAdjustment& X) { return X.Handle == Handle; })) return false;
		++A->Revision;
		return true;
	}

	bool MoveAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, int32 Direction)
	{
		FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr;
		if (!A || Direction == 0) return false;
		const int32 From = A->Adjustments.IndexOfByPredicate([Handle](const FCESafAdjustment& X) { return X.Handle == Handle; });
		const int32 To = From + (Direction < 0 ? -1 : 1);
		if (From == INDEX_NONE || !A->Adjustments.IsValidIndex(To)) return false;
		A->Adjustments.Swap(From, To);
		++A->Revision;
		return true;
	}

	bool RenameAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Name)
	{
		FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr;
		FCESafAdjustment* Adj = A ? A->Find(Handle) : nullptr;
		if (!Adj || Name.TrimStartAndEnd().IsEmpty()) return false;
		Adj->Name = Name.TrimStartAndEnd();
		++A->Revision;
		return true;
	}

	bool SetAdjustmentScale(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, float Scale)
	{
		FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr;
		FCESafAdjustment* Adj = A ? A->Find(Handle) : nullptr;
		if (!Adj) return false;
		Adj->Scale = FMath::Clamp(Scale, 0.f, 1.f);
		++A->Revision;
		return true;
	}

	bool ResetAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle)
	{
		return Change(S, Actor, Handle, [](FCESafAdjustment& A) { A.Nodes.Reset(); });
	}

	bool NegateAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Category)
	{
		TArray<FString> Bones;
		if (!Category.IsEmpty())
		{
			// SAM's groups (Menus/* Groups.txt), else the pose categories, by label.
			for (const FBoneCategory& C : BoneGroups(S, Actor)) if (C.Label.Equals(Category, ESearchCase::IgnoreCase)) Bones = C.Bones;
			if (Bones.IsEmpty()) for (const FBoneCategory& C : BoneCategories(S, Actor)) if (C.Label.Equals(Category, ESearchCase::IgnoreCase)) Bones = C.Bones;
			if (Bones.IsEmpty()) return false;
		}
		return Change(S, Actor, Handle, [&](FCESafAdjustment& A)
		{
			for (TPair<FString, FCESafTransform>& N : A.Nodes)
			{
				if (Bones.IsEmpty() || Bones.ContainsByPredicate([&](const FString& B) { return B.Equals(N.Key, ESearchCase::IgnoreCase); })) N.Value = Negated(N.Value);
			}
		});
	}

	bool SaveAdjustment(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& FileName)
	{
		FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr;
		FCESafAdjustment* Adj = A ? A->Find(Handle) : nullptr;
		if (!Adj || NameUnder(FileName, TEXT("adjustments")).IsEmpty()) return false;
		const FString Path = SavedPath(FileName, TEXT("adjustments"));
		const bool bSaved = WriteFile(Path, CESaf::Write(Adj->Name, Adj->Nodes));
		UE_LOG(LogCEWorld, Log, TEXT("SAM: adjustment %s saved to %s%s"), *Adj->Name, *Path, bSaved ? TEXT("") : TEXT(" (failed)"));
		if (bSaved) Adj->File = NameUnder(FileName, TEXT("adjustments"));
		return bSaved;
	}

	int32 LoadAdjustment(UCEScriptSubsystem& S, FFormKey Actor, const FString& Path)
	{
		if (!IsHost(S) || Actor.IsNull()) return 0;
		FString Text, File, Name;
		FCESafAdjustment A;
		if (!ReadSafFile(S, Path, TEXT("adjustments"), Text, File) || !CESaf::Parse(Text, Name, A.Nodes))
		{
			UE_LOG(LogCEWorld, Log, TEXT("SAM: no adjustment file %s"), *Path);
			return 0;
		}
		A.Name = Name.IsEmpty() ? FPaths::GetBaseFilename(File) : Name;
		A.File = File;
		return FCESamAccess::AddAdjustment(S, Actor, MoveTemp(A));
	}

	TArray<FPoseFile> AdjustmentFiles(const UCEScriptSubsystem& S, const FString& Folder) { return ListFiles(S, DataFolder(Folder)); }

	FCESafTransform BoneTransform(const UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Bone)
	{
		const FCESafActor* A = SafActor(S, Actor);
		const FCESafAdjustment* Adj = A ? A->Find(Handle) : nullptr;
		const FCESafTransform* T = Adj ? Adj->Find(Bone) : nullptr;
		return T ? *T : FCESafTransform();
	}

	bool SetBoneTransform(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Bone, const FCESafTransform& T)
	{
		if (Bone.IsEmpty()) return false;
		return Change(S, Actor, Handle, [&](FCESafAdjustment& A) { if (T.IsIdentity()) A.Reset(Bone); else A.Set(Bone, T); });
	}

	bool ResetBone(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString& Bone)
	{
		return Change(S, Actor, Handle, [&](FCESafAdjustment& A) { A.Reset(Bone); });
	}

	void BeginBoneEdit(UCEScriptSubsystem& S, FFormKey Actor, int32 Handle, const FString&)
	{
		if (const FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr) History(S, Actor).Begin(*A, Handle);
	}

	void EndBoneEdit(UCEScriptSubsystem& S, FFormKey Actor)
	{
		if (const FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr) History(S, Actor).End(*A);
	}

	bool Undo(UCEScriptSubsystem& S, FFormKey Actor)
	{
		FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr;
		return A && History(S, Actor).StepUndo(*A);
	}

	bool Redo(UCEScriptSubsystem& S, FFormKey Actor)
	{
		FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr;
		return A && History(S, Actor).StepRedo(*A);
	}

	bool CanUndo(const UCEScriptSubsystem& S, FFormKey Actor)
	{
		const FHistory* H = FCESamAccess::Data(S).Histories.Find(Actor);
		return H && (H->Undo.Num() > 0 || H->bOpen);
	}

	bool CanRedo(const UCEScriptSubsystem& S, FFormKey Actor)
	{
		const FHistory* H = FCESamAccess::Data(S).Histories.Find(Actor);
		return H && H->Redo.Num() > 0;
	}

	void ClearHistory(UCEScriptSubsystem& S, FFormKey Actor) { FCESamAccess::Data(S).Histories.Remove(Actor); }
	void ReloadData(const UCEScriptSubsystem& S) { FCESamAccess::Reload(S); }

	TArray<FString> OffsetNodes(const UCEScriptSubsystem& S, FFormKey Actor)
	{
		TArray<FString> Out;
		for (const FBoneCategory& C : Merge(MenuFilesFor(S, Actor, TEXT("nodes"))))
		{
			if (C.Label.Equals(TEXT("Offset"), ESearchCase::IgnoreCase)) for (const FString& B : C.Bones) Out.AddUnique(B);
		}
		return Out;
	}

	bool IsOffsetNode(const UCEScriptSubsystem& S, FFormKey Actor, const FString& Bone)
	{
		return OffsetNodes(S, Actor).ContainsByPredicate([&](const FString& B) { return B.Equals(Bone, ESearchCase::IgnoreCase); });
	}

	TArray<FPoseFile> PoseFiles(const UCEScriptSubsystem& S) { return ListFiles(S, TEXT("f4se/plugins/saf/poses")); }

	bool SavePose(UCEScriptSubsystem& S, FFormKey Actor, const FString& Name)
	{
		const FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr;
		const FString Under = NameUnder(Name, TEXT("poses"));
		if (!A || Under.IsEmpty()) return false;
		const CESamDetail::FNodes Nodes = ComposedNodes(*A);
		const FString Path = SavedPath(Name, TEXT("poses"));
		const bool bSaved = WriteFile(Path, WritePose(FPaths::GetBaseFilename(Name.Replace(TEXT("\\"), TEXT("/"))), Nodes));
		UE_LOG(LogCEWorld, Log, TEXT("SAM: pose of %s (%d nodes) saved to %s%s"), *Actor.ToString(), Nodes.Num(), *Path, bSaved ? TEXT("") : TEXT(" (failed)"));
		return bSaved;
	}

	bool LoadPose(UCEScriptSubsystem& S, FFormKey Actor, const FString& Path)
	{
		FCEScriptState* St = FCESamAccess::State(S);
		if (!IsHost(S) || !St || Actor.IsNull()) return false;
		FString Text, File, Name;
		CESamDetail::FNodes Nodes;
		if (!ReadSafFile(S, Path, TEXT("poses"), Text, File) || !ParsePose(Text, Name, Nodes))
		{
			UE_LOG(LogCEWorld, Log, TEXT("SAM: no pose file %s"), *Path);
			return false;
		}
		ApplyPose(St->SafActors.FindOrAdd(Actor), St->SafNextHandle++, Name.IsEmpty() ? FPaths::GetBaseFilename(File) : Name, File, MoveTemp(Nodes));
		UE_LOG(LogCEWorld, Log, TEXT("SAM: pose %s on %s"), *File, *Actor.ToString());
		return true;
	}

	void ResetPose(UCEScriptSubsystem& S, FFormKey Actor)
	{
		FCESafActor* A = IsHost(S) ? SafActor(S, Actor) : nullptr;
		if (A && A->Adjustments.RemoveAll([](const FCESafAdjustment& X) { return X.Type.Equals(TEXT("pose"), ESearchCase::IgnoreCase); })) ++A->Revision;
	}

	TArray<FIdleEntry> Idles(const UCEScriptSubsystem& S, FFormKey Actor)
	{
		const FCESamAccess::FSamData::FRaceIdles* R = RaceIdlesFor(S, Actor);
		const TSharedPtr<const FCEGameData> Data = S.GameData();
		if (!R || !Data) return {};
		const FString Key = R->Behavior + TEXT("|") + R->Event.ToLower();
		// Kept per game data, not per world: the records don't change while it's loaded, so a load doesn't scan again.
		// (Game thread; the weak pointer holds no UObject.)
		static TWeakPtr<const FCEGameData> ScannedFor;
		static TMap<FString, TArray<FIdleEntry>> Scans;
		if (ScannedFor.Pin() != Data)
		{
			ScannedFor = Data;
			Scans.Reset();
		}
		if (const TArray<FIdleEntry>* Found = Scans.Find(Key)) return *Found;
		// Every idle of the race's behaviour graph that sends its event (the ones that run an animation of their own).
		TArray<FIdleEntry> Out;
		const FFormDatabase& Db = Data->GetDatabase();
		for (const FFormKey& Idle : Db.GetFormsOfType(CEData::MakeTag("IDLE")))
		{
			FRecordData Record;
			FString Error;
			FIdleInfo Info;
			if (!Db.Read(Idle, Record, Error) || !CEData::DecodeIdle(Record, Info)) continue;
			if (!R->Behavior.IsEmpty() && Info.BehaviorGraph.Replace(TEXT("/"), TEXT("\\")).ToLower() != R->Behavior) continue;
			if (!R->Event.IsEmpty() && !Info.Event.Equals(R->Event, ESearchCase::IgnoreCase)) continue;
			FIdleEntry& E = Out.AddDefaulted_GetRef();
			E.Label = Info.EditorId.IsEmpty() ? Idle.ToString() : Info.EditorId;
			E.Idle = Idle;
			E.EditorId = Info.EditorId;
		}
		Out.Sort([](const FIdleEntry& A, const FIdleEntry& B) { return A.Label.Compare(B.Label, ESearchCase::IgnoreCase) < 0; });
		UE_LOG(LogCEWorld, Log, TEXT("SAM: %d idles for %s"), Out.Num(), *Key);
		Scans.Add(Key, Out);
		return Out;
	}

	FString ResetIdle(const UCEScriptSubsystem& S, FFormKey Actor)
	{
		const FCESamAccess::FSamData::FRaceIdles* R = RaceIdlesFor(S, Actor);
		return IdleEditorId(S, R ? R->Reset : FFormKey(FName(TEXT("Fallout4.esm")), 0x0E9855));
	}

	FString APoseIdle(const UCEScriptSubsystem& S, FFormKey Actor)
	{
		const FCESamAccess::FSamData::FRaceIdles* R = RaceIdlesFor(S, Actor);
		return R ? IdleEditorId(S, R->APose) : FString();
	}

	bool ParseMenuFile(const FString& Text, FMenuFile& Out)
	{
		Out = FMenuFile();
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines, true);
		FBoneCategory* Current = nullptr;
		for (FString Line : Lines)
		{
			Line.TrimStartAndEndInline(); // (the CR of CRLF, stray spaces)
			if (Line.IsEmpty() || Line.StartsWith(TEXT("#")) || Line.StartsWith(TEXT("//"))) continue;
			FString Key = Line, Value;
			if (Line.Split(TEXT("\t"), &Key, &Value))
			{
				Key.TrimStartAndEndInline();
				Value.TrimStartAndEndInline();
			}
			if (Key.Equals(TEXT("Category"), ESearchCase::IgnoreCase))
			{
				Current = &Out.Categories.AddDefaulted_GetRef();
				Current->Label = Value;
				continue;
			}
			if (!Current)
			{
				// The header (before the first category).
				if (Key.Equals(TEXT("Race"), ESearchCase::IgnoreCase)) Out.Race = Value;
				else if (Key.Equals(TEXT("Mod"), ESearchCase::IgnoreCase)) Out.Mod = Value;
				else if (Key.Equals(TEXT("Sex"), ESearchCase::IgnoreCase)) Out.Sex = Value;
				else if (Key.Equals(TEXT("Type"), ESearchCase::IgnoreCase)) Out.Type = Value;
				continue;
			}
			Current->Bones.Add(Key);
			Current->BoneLabels.Add(Value.IsEmpty() ? Key : Value);
		}
		Out.Categories.RemoveAll([](const FBoneCategory& C) { return C.Bones.IsEmpty(); });
		return Out.Categories.Num() > 0;
	}

	FString WritePose(const FString& Name, TConstArrayView<TPair<FString, FCESafTransform>> Nodes) { return CESaf::Write(Name, Nodes, TEXT("pose")); }
	bool ParsePose(const FString& Json, FString& OutName, TArray<TPair<FString, FCESafTransform>>& OutNodes) { return CESaf::Parse(Json, OutName, OutNodes); }
}

// ---------------------------------------------------------------------------------------------------- Papyrus for the menu

bool UCEScriptSubsystem::CallForMenu(const FString& Script, const FString& Function, FFormKey Self, TArray<FScriptValue> Args,
	float TimeoutSeconds, TFunction<void(bool bOk, const FScriptValue& Result)> Done)
{
	if (!CESamPosingLocal::IsHost(*this) || !EnsureVM() || Function.IsEmpty() || (Script.IsEmpty() && Self.IsNull())) return false;
	const FName Name(*Function);
	TSharedPtr<FScriptInstance> On;
	if (!Self.IsNull() && Script.IsEmpty())
	{
		// A form function without a script name (SAM's "form" functions): whichever of the form's scripts has it.
		for (const TSharedPtr<FScriptInstance>& Instance : GetObject(Self)->Scripts)
		{
			if (Instance && Instance->Class && Instance->Class->FindFunction(Name, Instance->State)) { On = Instance; break; }
		}
		if (!On)
		{
			UE_LOG(LogCEWorld, Warning, TEXT("SAM: no script of %s has a function %s"), *Self.ToString(), *Function);
			return false;
		}
	}
	else if (!Self.IsNull())
	{
		On = FormValue(Self, FName(*Script)).Object;
		if (!On || !On->Class || !On->Class->FindFunction(Name, On->State))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("SAM: %s has no function %s.%s"), *Self.ToString(), *Script, *Function);
			return false;
		}
	}
	else
	{
		const FScriptClass* Class = VM->GetClass(FName(*Script));
		if (!Class || !Class->FindFunction(Name, NAME_None))
		{
			UE_LOG(LogCEWorld, Warning, TEXT("SAM: no global function %s.%s"), *Script, *Function);
			return false;
		}
	}
	// Done once: with the result, or not ok when the time runs out (the ticker holds no UObject).
	struct FPending { bool bDone = false; TFunction<void(bool, const FScriptValue&)> Done; };
	TSharedRef<FPending> Pending = MakeShared<FPending>();
	Pending->Done = MoveTemp(Done);
	VM->Call(On, Name, MoveTemp(Args), On ? NAME_None : FName(*Script), [Pending](const FScriptValue& Result)
	{
		if (Pending->bDone) return;
		Pending->bDone = true;
		if (Pending->Done) Pending->Done(true, Result);
	});
	if (!Pending->bDone)
	{
		const FString What = (Script.IsEmpty() ? Self.ToString() : Script) + TEXT(".") + Function;
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Pending, What](float)
		{
			if (!Pending->bDone)
			{
				Pending->bDone = true;
				UE_LOG(LogCEWorld, Log, TEXT("SAM: %s timed out"), *What);
				if (Pending->Done) Pending->Done(false, FScriptValue());
			}
			return false;
		}), FMath::Max(TimeoutSeconds, 0.f));
	}
	return true;
}
