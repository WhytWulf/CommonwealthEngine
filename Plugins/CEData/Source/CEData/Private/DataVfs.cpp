// SPDX-License-Identifier: MIT
#include "CEData/DataVfs.h"
#include "CEData/Ba2Archive.h"
#include "CEData/DataPath.h"

#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

FDataVfs::FDataVfs() = default;
FDataVfs::~FDataVfs() = default;

void FDataVfs::SetLooseRoot(const FString& DataFolder)
{
	LooseRoot = DataFolder;
}

bool FDataVfs::MountArchive(const FString& ArchivePath, FString& OutError)
{
	TUniquePtr<FBa2Archive> Archive = FBa2Archive::Open(ArchivePath, OutError);
	if (!Archive)
	{
		return false;
	}

	const int32 ArchiveIndex = Archives.Num();
	Index.Reserve(Index.Num() + Archive->Num());
	for (int32 i = 0; i < Archive->Num(); ++i)
	{
		// Later mounts overwrite earlier ones: the last archive wins.
		Index.Add(Archive->GetEntry(i).Path, FArchiveRef{ ArchiveIndex, i });
	}

	UE_LOG(LogCEData, Verbose, TEXT("Mounted '%s' (%d entries)"), *ArchivePath, Archive->Num());
	Archives.Add(MoveTemp(Archive));
	return true;
}

FString FDataVfs::LoosePathFor(const FString& NormalizedPath) const
{
	return LooseRoot.IsEmpty() ? FString() : FPaths::Combine(LooseRoot, NormalizedPath);
}

bool FDataVfs::Locate(FStringView Path, FLocation& OutLocation) const
{
	const FString Normalized = CEData::NormalizeDataPath(Path);

	const FString Loose = LoosePathFor(Normalized);
	if (!Loose.IsEmpty() && IFileManager::Get().FileExists(*Loose))
	{
		OutLocation.bLoose = true;
		OutLocation.Source = Loose;
		return true;
	}

	if (const FArchiveRef* Ref = Index.Find(Normalized))
	{
		OutLocation.bLoose = false;
		OutLocation.Source = Archives[Ref->Archive]->GetFilePath();
		return true;
	}
	return false;
}

bool FDataVfs::Exists(FStringView Path) const
{
	FLocation Ignored;
	return Locate(Path, Ignored);
}

bool FDataVfs::ReadFile(FStringView Path, TArray64<uint8>& OutData, FString& OutError) const
{
	const FString Normalized = CEData::NormalizeDataPath(Path);

	const FString Loose = LoosePathFor(Normalized);
	if (!Loose.IsEmpty() && IFileManager::Get().FileExists(*Loose))
	{
		if (!FFileHelper::LoadFileToArray(OutData, *Loose))
		{
			OutError = FString::Printf(TEXT("Cannot read loose file '%s'"), *Loose);
			return false;
		}
		return true;
	}

	if (const FArchiveRef* Ref = Index.Find(Normalized))
	{
		return Archives[Ref->Archive]->ReadFile(Ref->Entry, OutData, OutError);
	}

	OutError = FString::Printf(TEXT("'%s' not found in loose files or archives"), *Normalized);
	return false;
}
