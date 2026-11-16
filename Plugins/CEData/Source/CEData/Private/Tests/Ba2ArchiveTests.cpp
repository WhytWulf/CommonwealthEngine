// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/Ba2Archive.h"
#include "CEData/DataPath.h"
#include "CEData/DataVfs.h"
#include "Ba2TestWriter.h"

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

using namespace CEDataTest;

namespace
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	FString TempDir(const TCHAR* Name)
	{
		const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("CEData"), Name);
		IFileManager::Get().DeleteDirectory(*Dir, false, true);
		IFileManager::Get().MakeDirectory(*Dir, true);
		return Dir;
	}

	bool BytesEqual(const TArray64<uint8>& A, const TArray<uint8>& B)
	{
		return A.Num() == B.Num() && FMemory::Memcmp(A.GetData(), B.GetData(), B.Num()) == 0;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEDataPathTest, "CommonwealthEngine.Data.NormalizePath", TestFlags)
bool FCEDataPathTest::RunTest(const FString&)
{
	TestEqual(TEXT("backslashes and case"), CEData::NormalizeDataPath(TEXT("Textures\\Foo\\Bar.DDS")), FString(TEXT("textures/foo/bar.dds")));
	TestEqual(TEXT("data prefix"), CEData::NormalizeDataPath(TEXT("Data\\Meshes\\a.nif")), FString(TEXT("meshes/a.nif")));
	TestEqual(TEXT("leading slash"), CEData::NormalizeDataPath(TEXT("/meshes/a.nif")), FString(TEXT("meshes/a.nif")));
	TestEqual(TEXT("'data' inside a name is kept"), CEData::NormalizeDataPath(TEXT("meshes/data/a.nif")), FString(TEXT("meshes/data/a.nif")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEDataGeneralArchiveTest, "CommonwealthEngine.Data.Ba2.General", TestFlags)
bool FCEDataGeneralArchiveTest::RunTest(const FString&)
{
	for (uint32 Version : { 1u, 2u, 3u, 7u, 8u })
	{
		const FString Path = FPaths::Combine(TempDir(TEXT("General")), TEXT("test.ba2"));
		const TArray<FGeneralFile> Files = {
			{ TEXT("Materials\\Stored.BGSM"), FBa2Writer::MakePattern(1000, 1), false },
			{ TEXT("Scripts\\Compressed.pex"), FBa2Writer::MakePattern(50000, 2), true },
			{ TEXT("empty.txt"), {}, false },
		};
		TestTrue(TEXT("write archive"), FBa2Writer::WriteGeneral(Path, Files, Version));

		FString Error;
		TUniquePtr<FBa2Archive> Archive = FBa2Archive::Open(Path, Error);
		if (!TestNotNull(FString::Printf(TEXT("open v%u: %s"), Version, *Error), Archive.Get()))
		{
			return false;
		}
		TestEqual(TEXT("type"), Archive->GetType(), FBa2Archive::EType::General);
		TestEqual(TEXT("count"), Archive->Num(), 3);

		for (const FGeneralFile& File : Files)
		{
			const int32 Index = Archive->Find(File.Path.ToUpper());
			TestNotEqual(FString::Printf(TEXT("find %s (any case)"), *File.Path), Index, int32(INDEX_NONE));

			TArray64<uint8> Data;
			TestTrue(FString::Printf(TEXT("read %s: %s"), *File.Path, *Error), Archive->ReadFile(Index, Data, Error));
			TestTrue(FString::Printf(TEXT("bytes match %s"), *File.Path), BytesEqual(Data, File.Data));
		}

		TestEqual(TEXT("missing path"), Archive->Find(TEXT("nope/missing.nif")), int32(INDEX_NONE));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEDataTextureArchiveTest, "CommonwealthEngine.Data.Ba2.Texture", TestFlags)
bool FCEDataTextureArchiveTest::RunTest(const FString&)
{
	// 8x8 BC1 with 4 mips: 32 + 8 + 8 + 8 bytes, split into two chunks.
	constexpr uint8 BC1 = 71;
	const TArray<uint8> Mip0 = FBa2Writer::MakePattern(32, 10);
	const TArray<uint8> Rest = FBa2Writer::MakePattern(24, 20);

	FTextureFile Tex;
	Tex.Path = TEXT("Textures\\Test\\Plate_d.DDS");
	Tex.Width = 8;
	Tex.Height = 8;
	Tex.NumMips = 4;
	Tex.DxgiFormat = BC1;
	Tex.Chunks = { { 0, 0, Mip0, true }, { 1, 3, Rest, false } };

	const FString Path = FPaths::Combine(TempDir(TEXT("Texture")), TEXT("tex.ba2"));
	TestTrue(TEXT("write archive"), FBa2Writer::WriteTextures(Path, { Tex }));

	FString Error;
	TUniquePtr<FBa2Archive> Archive = FBa2Archive::Open(Path, Error);
	if (!TestNotNull(FString::Printf(TEXT("open: %s"), *Error), Archive.Get()))
	{
		return false;
	}
	TestEqual(TEXT("type"), Archive->GetType(), FBa2Archive::EType::Texture);

	const int32 Index = Archive->Find(TEXT("textures/test/plate_d.dds"));
	FBa2Archive::FTexture Texture;
	TestTrue(FString::Printf(TEXT("read texture: %s"), *Error), Archive->ReadTexture(Index, Texture, Error));
	TestEqual(TEXT("width"), Texture.Width, 8u);
	TestEqual(TEXT("height"), Texture.Height, 8u);
	TestEqual(TEXT("mips"), Texture.NumMips, 4u);
	TestEqual(TEXT("format"), Texture.DxgiFormat, uint32(BC1));
	TestEqual(TEXT("payload size matches format"), Texture.Payload.Num(), FBa2Archive::CalcPayloadSize(BC1, 8, 8, 4, false));

	TArray<uint8> Expected = Mip0;
	Expected.Append(Rest);
	TestTrue(TEXT("payload is chunks in order"), BytesEqual(Texture.Payload, Expected));

	// ReadFile returns a full .dds file: 4 magic + 124 header + 20 DX10 header.
	TArray64<uint8> Dds;
	TestTrue(TEXT("read as file"), Archive->ReadFile(Index, Dds, Error));
	TestEqual(TEXT("dds size"), Dds.Num(), int64(148 + Expected.Num()));
	TestTrue(TEXT("dds magic"), Dds.Num() >= 4 && FMemory::Memcmp(Dds.GetData(), "DDS ", 4) == 0);
	uint32 Height = 0, Width = 0, Format = 0;
	FMemory::Memcpy(&Height, Dds.GetData() + 12, 4);
	FMemory::Memcpy(&Width, Dds.GetData() + 16, 4);
	FMemory::Memcpy(&Format, Dds.GetData() + 128, 4);
	TestEqual(TEXT("dds height"), Height, 8u);
	TestEqual(TEXT("dds width"), Width, 8u);
	TestEqual(TEXT("dds dxgi format"), Format, uint32(BC1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEDataBadArchiveTest, "CommonwealthEngine.Data.Ba2.RejectsBadFiles", TestFlags)
bool FCEDataBadArchiveTest::RunTest(const FString&)
{
	const FString Dir = TempDir(TEXT("Bad"));
	const FString Good = FPaths::Combine(Dir, TEXT("good.ba2"));
	FBa2Writer::WriteGeneral(Good, { { TEXT("a.txt"), FBa2Writer::MakePattern(100, 3), true } });
	TArray<uint8> Bytes;
	FFileHelper::LoadFileToArray(Bytes, *Good);

	auto ExpectFailure = [&](const TCHAR* What, const TArray<uint8>& Data)
	{
		const FString Path = FPaths::Combine(Dir, FString(What) + TEXT(".ba2"));
		FFileHelper::SaveArrayToFile(Data, *Path);
		FString Error;
		TUniquePtr<FBa2Archive> Archive = FBa2Archive::Open(Path, Error);
		TestNull(What, Archive.Get());
		TestFalse(FString::Printf(TEXT("%s has an error message"), What), Error.IsEmpty());
	};

	TArray<uint8> BadMagic = Bytes;
	BadMagic[0] = 'X';
	ExpectFailure(TEXT("bad_magic"), BadMagic);

	TArray<uint8> UnknownVersion = Bytes;
	FBa2Writer::Put<uint32>(UnknownVersion.GetData() + 4, 99);
	ExpectFailure(TEXT("unknown_version"), UnknownVersion);

	TArray<uint8> HugeCount = Bytes;
	FBa2Writer::Put<uint32>(HugeCount.GetData() + 12, 0x7FFFFFFF);
	ExpectFailure(TEXT("huge_count"), HugeCount);

	TArray<uint8> Truncated = Bytes;
	Truncated.SetNum(40);
	ExpectFailure(TEXT("truncated"), Truncated);

	ExpectFailure(TEXT("tiny"), TArray<uint8>({ 'B', 'T' }));

	FString Error;
	TestNull(TEXT("missing file"), FBa2Archive::Open(FPaths::Combine(Dir, TEXT("does_not_exist.ba2")), Error).Get());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEDataVfsTest, "CommonwealthEngine.Data.Vfs.OverrideOrder", TestFlags)
bool FCEDataVfsTest::RunTest(const FString&)
{
	const FString Dir = TempDir(TEXT("Vfs"));
	const FString First = FPaths::Combine(Dir, TEXT("first.ba2"));
	const FString Second = FPaths::Combine(Dir, TEXT("second.ba2"));
	const FString Loose = FPaths::Combine(Dir, TEXT("Data"));

	const TArray<uint8> A = FBa2Writer::MakePattern(64, 1);
	const TArray<uint8> B = FBa2Writer::MakePattern(64, 2);
	const TArray<uint8> L = FBa2Writer::MakePattern(64, 3);

	FBa2Writer::WriteGeneral(First, { { TEXT("meshes\\shared.nif"), A, true }, { TEXT("meshes\\only_first.nif"), A, false } });
	FBa2Writer::WriteGeneral(Second, { { TEXT("meshes\\shared.nif"), B, true }, { TEXT("meshes\\loose_wins.nif"), B, false } });
	FFileHelper::SaveArrayToFile(L, *FPaths::Combine(Loose, TEXT("meshes/loose_wins.nif")));

	FDataVfs Vfs;
	Vfs.SetLooseRoot(Loose);
	FString Error;
	TestTrue(TEXT("mount first"), Vfs.MountArchive(First, Error));
	TestTrue(TEXT("mount second"), Vfs.MountArchive(Second, Error));

	TArray64<uint8> Data;
	TestTrue(TEXT("read shared"), Vfs.ReadFile(TEXT("Meshes\\Shared.nif"), Data, Error));
	TestTrue(TEXT("later archive wins"), BytesEqual(Data, B));

	TestTrue(TEXT("read only_first"), Vfs.ReadFile(TEXT("meshes/only_first.nif"), Data, Error));
	TestTrue(TEXT("unique file still found"), BytesEqual(Data, A));

	TestTrue(TEXT("read loose_wins"), Vfs.ReadFile(TEXT("data\\meshes\\loose_wins.nif"), Data, Error));
	TestTrue(TEXT("loose file beats archives"), BytesEqual(Data, L));

	FDataVfs::FLocation Where;
	TestTrue(TEXT("locate loose"), Vfs.Locate(TEXT("meshes/loose_wins.nif"), Where) && Where.bLoose);
	TestTrue(TEXT("locate archive"), Vfs.Locate(TEXT("meshes/shared.nif"), Where) && !Where.bLoose && Where.Source == Second);

	TestFalse(TEXT("missing file"), Vfs.Exists(TEXT("meshes/nothing.nif")));
	TestFalse(TEXT("missing read fails"), Vfs.ReadFile(TEXT("meshes/nothing.nif"), Data, Error));
	return true;
}

/**
 * Reads every entry of every .ba2 in <Project>/TestData (the user's own game
 * files, git-ignored). Skipped with a note when the folder is empty.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEDataRealArchivesTest, "CommonwealthEngine.Data.Ba2.RealData", TestFlags)
bool FCEDataRealArchivesTest::RunTest(const FString&)
{
	const FString Dir = FPaths::Combine(FPaths::ProjectDir(), TEXT("TestData"));
	TArray<FString> Names;
	IFileManager::Get().FindFiles(Names, *FPaths::Combine(Dir, TEXT("*.ba2")), true, false);
	if (Names.IsEmpty())
	{
		AddInfo(TEXT("No archives in TestData/ - real-data test skipped"));
		return true;
	}

	for (const FString& Name : Names)
	{
		const FString Path = FPaths::Combine(Dir, Name);
		const double Start = FPlatformTime::Seconds();

		FString Error;
		TUniquePtr<FBa2Archive> Archive = FBa2Archive::Open(Path, Error);
		if (!TestNotNull(FString::Printf(TEXT("open %s: %s"), *Name, *Error), Archive.Get()))
		{
			continue;
		}

		int64 TotalBytes = 0;
		int32 Failures = 0, SizeMismatches = 0, UnknownFormats = 0;
		for (int32 i = 0; i < Archive->Num(); ++i)
		{
			const FBa2Archive::FEntry& Entry = Archive->GetEntry(i);
			if (Archive->GetType() == FBa2Archive::EType::Texture)
			{
				FBa2Archive::FTexture Tex;
				if (!Archive->ReadTexture(i, Tex, Error))
				{
					if (Failures++ < 5) AddError(FString::Printf(TEXT("%s: %s"), *Entry.Path, *Error));
					continue;
				}
				const int64 Expected = FBa2Archive::CalcPayloadSize(Tex.DxgiFormat, Tex.Width, Tex.Height, Tex.NumMips, Tex.bCubemap);
				if (Expected < 0)
				{
					++UnknownFormats;
				}
				else if (Expected != Tex.Payload.Num())
				{
					if (SizeMismatches++ < 5)
					{
						AddError(FString::Printf(TEXT("%s: payload %lld bytes, expected %lld (fmt %u %ux%u mips %u cube %d)"),
							*Entry.Path, Tex.Payload.Num(), Expected, Tex.DxgiFormat, Tex.Width, Tex.Height, Tex.NumMips, Tex.bCubemap));
					}
				}
				TotalBytes += Tex.Payload.Num();
			}
			else
			{
				TArray64<uint8> Data;
				if (!Archive->ReadFile(i, Data, Error) || Data.Num() != Entry.UnpackedSize)
				{
					if (Failures++ < 5) AddError(FString::Printf(TEXT("%s: %s"), *Entry.Path, *Error));
					continue;
				}
				TotalBytes += Data.Num();
			}
		}

		AddInfo(FString::Printf(TEXT("%s: v%u %s, %d entries, %.1f MB unpacked, %d failures, %d size mismatches, %d unknown formats, %.2fs"),
			*Name, Archive->GetVersion(), Archive->GetType() == FBa2Archive::EType::Texture ? TEXT("DX10") : TEXT("GNRL"),
			Archive->Num(), TotalBytes / (1024.0 * 1024.0), Failures, SizeMismatches, UnknownFormats, FPlatformTime::Seconds() - Start));
	}
	return true;
}

#endif
