// SPDX-License-Identifier: MIT
#include "CEWorld/CEModCheck.h"
#include "CEData/Ba2Archive.h"
#include "CEData/LoadOrder.h"
#include "CEData/Mo2Instance.h"
#include "CEData/PluginHeader.h"
#include "CEScript/PexFile.h"
#include "CEWorld/CEWorldLog.h"

#include "HAL/FileManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace
{
	/** The native functions a compiled script declares, "class.function" in lower case. */
	void AddNatives(TConstArrayView<uint8> Bytes, TSet<FString>& Out)
	{
		CEScript::FPexFile Pex;
		FString Error;
		if (!CEScript::ParsePex(Bytes, Pex, Error)) return;
		for (const CEScript::FPexObject& Object : Pex.Objects)
		{
			for (const CEScript::FPexState& State : Object.States)
			{
				for (const CEScript::FPexFunction& Function : State.Functions)
				{
					if (Function.IsNative()) Out.Add((Object.Name.ToString() + TEXT(".") + Function.Name.ToString()).ToLower());
				}
			}
		}
	}

	bool ReadArchiveFile(const FBa2Archive& Archive, int32 Index, TArray64<uint8>& Out)
	{
		FString Error;
		return Archive.ReadFile(Index, Out, Error);
	}

	/** DLL name (lower case) -> what to say about it, from [CommonwealthEngine.ModSupport]: "name.dll" or "name.dll;note". */
	TMap<FString, FString> ReadSupportList(const TCHAR* Key)
	{
		TMap<FString, FString> Out;
		TArray<FString> Entries;
		if (GConfig) GConfig->GetArray(TEXT("CommonwealthEngine.ModSupport"), Key, Entries, GGameIni);
		for (const FString& Entry : Entries)
		{
			FString Dll = Entry, Note;
			Entry.Split(TEXT(";"), &Dll, &Note);
			Dll.TrimStartAndEndInline();
			Note.TrimStartAndEndInline();
			if (!Dll.IsEmpty()) Out.Add(Dll.ToLower(), Note);
		}
		return Out;
	}
}

const TCHAR* FCEModCheck::StatusName(EStatus Status)
{
	switch (Status)
	{
	case EStatus::Ok: return TEXT("Works");
	case EStatus::BuiltIn: return TEXT("Built in");
	case EStatus::NotNeeded: return TEXT("Not needed");
	case EStatus::Partial: return TEXT("Partly works");
	case EStatus::Unsupported: return TEXT("Not supported");
	case EStatus::Problem: return TEXT("Problem");
	default: return TEXT("?");
	}
}

int32 FCEModCheck::Count(EStatus Status) const
{
	int32 N = 0;
	for (const FMod& Mod : Mods) N += Mod.Status == Status;
	return N;
}

FString FCEModCheck::ImplementedNativesFile()
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("ImplementedNatives.txt"));
}

FCEModCheck FCEModCheck::Run(const FCEGameData::FSource& Source, TFunction<void(int32, int32)> Progress, const TAtomic<bool>* Cancel)
{
	FCEModCheck Out;
	FMo2Instance Mo2;
	if (!Source.Open(Mo2, Out.Error)) return Out;
	Out.SetupName = Source.bBaseGameOnly || Mo2.EnabledMods.IsEmpty() ? FString(TEXT("Fallout 4"))
		: FPaths::GetCleanFilename(Mo2.InstanceDir.EndsWith(TEXT("/")) || Mo2.InstanceDir.EndsWith(TEXT("\\")) ? Mo2.InstanceDir.LeftChop(1) : Mo2.InstanceDir)
			+ (Mo2.ProfileName.IsEmpty() ? FString() : TEXT(", profile ") + Mo2.ProfileName);
	IFileManager& Files = IFileManager::Get();

	// This build's natives.
	TSet<FString> Implemented;
	{
		TArray<FString> Lines;
		if (FFileHelper::LoadFileToStringArray(Lines, *ImplementedNativesFile()))
		{
			for (FString& Line : Lines)
			{
				Line.TrimStartAndEndInline();
				if (!Line.IsEmpty()) Implemented.Add(Line);
			}
		}
		Out.bNativesKnown = Implemented.Num() > 0;
	}
	const TMap<FString, FString> BuiltIn = ReadSupportList(TEXT("BuiltIn"));
	const TMap<FString, FString> NotNeeded = ReadSupportList(TEXT("NotNeeded"));

	// The load order: what's there, and what each plugin needs.
	const TMap<FString, FString> DataRoot = Mo2.BuildDataRootIndex();
	TArray<FString> Active = FLoadOrder::BaseGamePlugins();
	Active.Append(Mo2.ReadCccPlugins());
	Active.RemoveAll([&](const FString& P) { return !DataRoot.Contains(P.ToLower()); });
	if (!Source.bBaseGameOnly)
	{
		for (const FString& P : Mo2.ReadActivePlugins())
		{
			if (DataRoot.Contains(P.ToLower())) Active.AddUnique(P);
			else Out.LoadOrderProblems.Add(FString::Printf(TEXT("%s is active but no mod has it"), *P));
		}
	}
	Out.ActivePlugins = Active.Num();
	TSet<FString> ActiveSet;
	for (const FString& P : Active) ActiveSet.Add(P.ToLower());

	// The base game's scripts, to tell a mod's own natives from those it copied with a base game script.
	TArray<TUniquePtr<FBa2Archive>> BaseArchives;
	for (const TPair<FString, FString>& File : DataRoot)
	{
		if (!File.Key.StartsWith(TEXT("fallout4 - ")) || !File.Key.EndsWith(TEXT(".ba2")) || File.Key.Contains(TEXT("textures"))) continue;
		FString Error;
		if (TUniquePtr<FBa2Archive> Archive = FBa2Archive::Open(File.Value, Error); Archive && Archive->GetType() == FBa2Archive::EType::General)
		{
			BaseArchives.Add(MoveTemp(Archive));
		}
	}
	auto BaseNatives = [&BaseArchives](const FString& Path, TSet<FString>& Into)
	{
		for (const TUniquePtr<FBa2Archive>& Archive : BaseArchives)
		{
			const int32 Index = Archive->Find(Path);
			TArray64<uint8> Bytes;
			if (Index != INDEX_NONE && ReadArchiveFile(*Archive, Index, Bytes))
			{
				AddNatives(TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())), Into);
				return;
			}
		}
	};

	// The setup's last mod audit: plugins it flagged.
	TSet<FString> Audited, AuditedOwn;
	{
		TArray<FString> Lines;
		FFileHelper::LoadFileToStringArray(Lines, *FPaths::Combine(FCEGameData::SavedDirFor(Source), TEXT("ModAudit.txt")));
		for (const FString& Line : Lines)
		{
			// "  18 !!  TortureDevices.esm: 241 new, ..."
			// ("  30 ok* Some.esm: ..." - only the mod's own known problems.)
			const int32 Bang = Line.Find(TEXT(" !!  "));
			const int32 Own = Bang == INDEX_NONE ? Line.Find(TEXT(" ok* ")) : INDEX_NONE;
			if (Bang == INDEX_NONE && Own == INDEX_NONE) continue;
			FString Name = Line.Mid((Bang != INDEX_NONE ? Bang : Own) + 5).TrimStart();
			int32 Colon;
			if (Name.FindChar(TEXT(':'), Colon)) (Bang != INDEX_NONE ? Audited : AuditedOwn).Add(Name.Left(Colon).ToLower());
		}
	}

	const int32 Total = Mo2.EnabledMods.Num();
	for (int32 i = Total - 1; i >= 0; --i)
	{
		if (Cancel && *Cancel) break;
		if (Progress) Progress(Total - i, Total);
		FMod Mod;
		Mod.Name = Mo2.EnabledMods[i];
		const FString Dir = FPaths::Combine(Mo2.ModsDir, Mod.Name);

		TArray<FString> Root;
		Files.FindFiles(Root, *FPaths::Combine(Dir, TEXT("*")), true, false);
		TArray<FString> Archives;
		for (const FString& Name : Root)
		{
			const FString Ext = FPaths::GetExtension(Name).ToLower();
			if (Ext == TEXT("esp") || Ext == TEXT("esm") || Ext == TEXT("esl")) Mod.Plugins.Add(Name);
			else if (Ext == TEXT("ba2")) Archives.Add(FPaths::Combine(Dir, Name));
		}
		Files.FindFiles(Mod.Dlls, *FPaths::Combine(Dir, TEXT("F4SE"), TEXT("Plugins"), TEXT("*.dll")), true, false);

		// Its scripts' natives, less those the base game's copy of the same script already declares.
		TSet<FString> Natives, Inherited;
		auto AddScript = [&](const FString& DataPath, TConstArrayView<uint8> Bytes)
		{
			const int32 Before = Natives.Num();
			AddNatives(Bytes, Natives);
			if (Natives.Num() != Before) BaseNatives(DataPath, Inherited);
		};
		const FString ScriptDir = FPaths::Combine(Dir, TEXT("Scripts"));
		if (Files.DirectoryExists(*ScriptDir))
		{
			Files.IterateDirectoryRecursively(*ScriptDir, [&](const TCHAR* Path, bool bDir)
			{
				if (!bDir && FString(Path).EndsWith(TEXT(".pex"), ESearchCase::IgnoreCase))
				{
					TArray<uint8> Bytes;
					if (FFileHelper::LoadFileToArray(Bytes, Path))
					{
						FString Rel = FString(Path).RightChop(Dir.Len() + 1).ToLower();
						Rel.ReplaceCharInline(TEXT('\\'), TEXT('/'));
						AddScript(Rel, Bytes);
					}
				}
				return !(Cancel && *Cancel);
			});
		}
		for (const FString& Path : Archives)
		{
			FString Error;
			TUniquePtr<FBa2Archive> Archive = FBa2Archive::Open(Path, Error);
			if (!Archive || Archive->GetType() != FBa2Archive::EType::General) continue;
			for (int32 e = 0; e < Archive->Num(); ++e)
			{
				const FString& EntryPath = Archive->GetEntry(e).Path;
				if (!EntryPath.EndsWith(TEXT(".pex"), ESearchCase::IgnoreCase) || !EntryPath.StartsWith(TEXT("scripts"), ESearchCase::IgnoreCase)) continue;
				TArray64<uint8> Bytes;
				if (ReadArchiveFile(*Archive, e, Bytes)) AddScript(EntryPath.ToLower(), TConstArrayView<uint8>(Bytes.GetData(), int32(Bytes.Num())));
			}
		}
		for (const FString& N : Natives)
		{
			if (Inherited.Contains(N)) continue;
			++Mod.Natives;
			Mod.ImplementedNatives += Implemented.Contains(N);
		}

		// Plugins: missing masters, and the last audit.
		TArray<FString> MissingMasters, Inactive;
		for (const FString& Plugin : Mod.Plugins)
		{
			if (!ActiveSet.Contains(Plugin.ToLower()))
			{
				Inactive.Add(Plugin);
				continue;
			}
			Mod.bAuditIssues |= Audited.Contains(Plugin.ToLower());
			Mod.bAuditOwnOnly |= AuditedOwn.Contains(Plugin.ToLower());
			const FString* Path = DataRoot.Find(Plugin.ToLower());
			FPluginHeader Header;
			FString Error;
			if (!Path || !FPluginHeader::ReadFromFile(*Path, Header, Error)) continue;
			for (const FString& Master : Header.Masters)
			{
				if (!ActiveSet.Contains(Master.ToLower())) MissingMasters.AddUnique(FString::Printf(TEXT("%s needs %s"), *Plugin, *Master));
			}
		}

		// Its status.
		auto NativesNote = [&Mod, &Out]
		{
			return Out.bNativesKnown ? FString::Printf(TEXT("%d of %d script functions it adds are built in"), Mod.ImplementedNatives, Mod.Natives)
				: FString::Printf(TEXT("adds %d script functions (start a game once to check them)"), Mod.Natives);
		};
		auto FromNatives = [&Mod, &Out]
		{
			if (!Out.bNativesKnown) return EStatus::Partial;
			return Mod.ImplementedNatives >= Mod.Natives ? EStatus::Ok : Mod.ImplementedNatives > 0 ? EStatus::Partial : EStatus::Unsupported;
		};
		TArray<FString> Notes;
		if (MissingMasters.Num())
		{
			Mod.Status = EStatus::Problem;
			Notes.Add(FString::Join(MissingMasters, TEXT(", ")) + TEXT(" (not in the load order)"));
		}
		else if (Mod.Dlls.Num())
		{
			TArray<FString> Unknown;
			bool bBuiltIn = false, bAllNotNeeded = true;
			for (const FString& Dll : Mod.Dlls)
			{
				if (const FString* Note = BuiltIn.Find(Dll.ToLower()))
				{
					bBuiltIn = true;
					bAllNotNeeded = false;
					Notes.Add(Note->IsEmpty() ? Dll + TEXT(": built in") : *Note);
				}
				else if (const FString* Why = NotNeeded.Find(Dll.ToLower()))
				{
					Notes.Add(Why->IsEmpty() ? Dll + TEXT(": fixes the original engine") : *Why);
				}
				else
				{
					Unknown.Add(Dll);
					bAllNotNeeded = false;
				}
			}
			if (Unknown.Num())
			{
				if (Mod.Natives > 0)
				{
					Mod.Status = FromNatives();
					Notes.Insert(FString::Join(Unknown, TEXT(", ")) + TEXT(" can't run here; ") + NativesNote(), 0);
				}
				else
				{
					Mod.Status = EStatus::Unsupported;
					Notes.Insert(FString::Join(Unknown, TEXT(", ")) + TEXT(" changes the original game's engine and can't run here"), 0);
				}
			}
			else Mod.Status = bBuiltIn ? EStatus::BuiltIn : bAllNotNeeded ? EStatus::NotNeeded : EStatus::Ok;
		}
		else if (Mod.Natives > 0)
		{
			Mod.Status = FromNatives();
			Notes.Add(TEXT("scripts for an extender: ") + NativesNote());
		}
		else
		{
			Notes.Add(Mod.Plugins.Num() ? FString::Printf(TEXT("%d plugin%s"), Mod.Plugins.Num(), Mod.Plugins.Num() == 1 ? TEXT("") : TEXT("s"))
				: Archives.Num() || Root.Num() ? FString(TEXT("files only")) : FString(TEXT("empty")));
		}
		if (Inactive.Num() && Inactive.Num() == Mod.Plugins.Num() && Mod.Status != EStatus::Problem) Notes.Add(TEXT("its plugins aren't active"));
		if (Mod.bAuditIssues) Notes.Add(TEXT("script errors in the last mod audit"));
		else if (Mod.bAuditOwnOnly) Notes.Add(TEXT("the mod's own script errors (the original game has them too)"));
		Mod.Note = FString::Join(Notes, TEXT("; "));
		Out.Mods.Add(MoveTemp(Mod));
	}
	UE_LOG(LogCEWorld, Log, TEXT("Mod check: %s: %d mods, %d plugins: %d work, %d built in, %d not needed, %d partly, %d not supported, %d problems"),
		*Out.SetupName, Out.Mods.Num(), Out.ActivePlugins, Out.Count(EStatus::Ok), Out.Count(EStatus::BuiltIn), Out.Count(EStatus::NotNeeded),
		Out.Count(EStatus::Partial), Out.Count(EStatus::Unsupported), Out.Count(EStatus::Problem));
	return Out;
}
