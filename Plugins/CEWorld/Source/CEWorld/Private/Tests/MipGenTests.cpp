// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEMipGen.h"
#include "Misc/AutomationTest.h"

namespace MipGenTests
{
	/**
	 * Gradients, noise and varying alpha over three colour regions: with hard edges inside blocks (BC7's partitioned modes
	 * need them) or in 8x8 tiles (BC1-5 keep one colour line per block, so their error is the format's, not the content's).
	 */
	TArray<uint8> TestImage(int32 Size, bool bEdgesInBlocks)
	{
		TArray<uint8> Px;
		Px.SetNumUninitialized(Size * Size * 4);
		FRandomStream Random(1234);
		for (int32 Y = 0; Y < Size; ++Y)
		{
			for (int32 X = 0; X < Size; ++X)
			{
				uint8* P = &Px[(Y * Size + X) * 4];
				const int32 Region = bEdgesInBlocks ? ((X * 7 + Y * 3) / 5 + (X ^ Y) / 6) % 3 : (X / 8 + Y / 8) % 3;
				const uint8 Base[3][3] = { { 220, 40, 30 }, { 30, 200, 60 }, { 40, 50, 230 } };
				for (int32 C = 0; C < 3; ++C) P[C] = uint8(FMath::Clamp(Base[Region][C] + (X + Y) / 4 - 8 + Random.RandRange(-3, 3), 0, 255));
				P[3] = uint8(Y < Size / 2 ? 255 : FMath::Clamp(X * 4, 0, 255));
			}
		}
		return Px;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEMipGenRoundTripTest, "CommonwealthEngine.World.MipGenRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEMipGenRoundTripTest::RunTest(const FString&)
{
	if (!CEMipGen::IsAvailable())
	{
		AddWarning(TEXT("Block compressor not available on this platform"));
		return true;
	}
	constexpr int32 Size = 64;
	struct FCase { EDdsFormat Format; const TCHAR* Name; int32 Channels; bool bAlpha; double MaxMean; double MaxBlock; };
	const TArray<uint8> Edges = MipGenTests::TestImage(Size, true), Tiles = MipGenTests::TestImage(Size, false);
	const FCase Cases[] = {
		{ EDdsFormat::BC1, TEXT("BC1"), 3, false, 4.0, 8.0 },
		{ EDdsFormat::BC3, TEXT("BC3"), 3, true, 4.0, 8.0 },
		{ EDdsFormat::BC4, TEXT("BC4"), 1, false, 2.5, 4.0 },
		{ EDdsFormat::BC5, TEXT("BC5"), 2, false, 2.5, 4.0 },
		{ EDdsFormat::BC7, TEXT("BC7"), 3, true, 6.0, 16.0 },
	};
	for (const FCase& Case : Cases)
	{
		const TArray<uint8>& Source = Case.Format == EDdsFormat::BC7 ? Edges : Tiles;
		TArray<uint8> Blocks, Decoded;
		Blocks.SetNumZeroed(FDdsImage::MipSize(Case.Format, Size, Size));
		Decoded.SetNumZeroed(Size * Size * 4);
		TestTrue(FString::Printf(TEXT("%s encodes"), Case.Name), CEMipGen::EncodeBlocks(Case.Format, Source.GetData(), Size, Size, Blocks.GetData()));
		TestTrue(FString::Printf(TEXT("%s decodes"), Case.Name), CEMipGen::DecodeBlocks(Case.Format, Blocks.GetData(), Size, Size, Decoded.GetData()));
		// Mean error over the image and the worst 4x4 block: a wrong partition or anchor table ruins whole blocks.
		double Total = 0, WorstBlock = 0;
		for (int32 BY = 0; BY < Size / 4; ++BY)
		{
			for (int32 BX = 0; BX < Size / 4; ++BX)
			{
				double Block = 0;
				for (int32 Y = 0; Y < 4; ++Y) for (int32 X = 0; X < 4; ++X)
				{
					const int32 I = ((BY * 4 + Y) * Size + BX * 4 + X) * 4;
					for (int32 C = 0; C < Case.Channels; ++C) Block += FMath::Abs(int32(Source[I + C]) - int32(Decoded[I + C]));
					if (Case.bAlpha) Block += FMath::Abs(int32(Source[I + 3]) - int32(Decoded[I + 3]));
				}
				Block /= 16.0 * (Case.Channels + (Case.bAlpha ? 1 : 0));
				Total += Block;
				WorstBlock = FMath::Max(WorstBlock, Block);
			}
		}
		const double Mean = Total / ((Size / 4) * (Size / 4));
		AddInfo(FString::Printf(TEXT("%s: mean error %.2f, worst block %.2f"), Case.Name, Mean, WorstBlock));
		TestTrue(FString::Printf(TEXT("%s mean error %.2f under %.1f"), Case.Name, Mean, Case.MaxMean), Mean < Case.MaxMean);
		TestTrue(FString::Printf(TEXT("%s worst block %.2f under %.1f"), Case.Name, WorstBlock, Case.MaxBlock), WorstBlock < Case.MaxBlock);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEMipGenChainTest, "CommonwealthEngine.World.MipGenChain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCEMipGenChainTest::RunTest(const FString&)
{
	// A black/white checker in an sRGB colour map averages in light: mid grey is ~188, not 128.
	FDdsImage Image;
	Image.Width = Image.Height = 16;
	Image.Format = EDdsFormat::RGBA8;
	Image.Data.SetNumUninitialized(16 * 16 * 4);
	for (int32 I = 0; I < 16 * 16; ++I)
	{
		const uint8 V = ((I % 16) + (I / 16)) % 2 ? 255 : 0;
		Image.Data[I * 4] = Image.Data[I * 4 + 1] = Image.Data[I * 4 + 2] = V;
		Image.Data[I * 4 + 3] = 255;
	}
	Image.Mips.Add({ 16, 16, 0, 16 * 16 * 4 });
	FDdsImage Linear = Image;
	TestTrue(TEXT("sRGB chain generated"), CEMipGen::GenerateMips(Image, true));
	TestTrue(TEXT("linear chain generated"), CEMipGen::GenerateMips(Linear, false));
	TestEqual(TEXT("levels 16, 8, 4"), Image.Mips.Num(), 3);
	if (Image.Mips.Num() == 3)
	{
		TestEqual(TEXT("level 2 size"), Image.Mips[2].Width, 4);
		TestEqual(TEXT("data holds every level"), Image.Data.Num(), Image.Mips[2].Offset + Image.Mips[2].Size);
		const uint8 Srgb = Image.Data[Image.Mips[1].Offset];
		const uint8 Plain = Linear.Data[Linear.Mips[1].Offset];
		TestTrue(FString::Printf(TEXT("sRGB average %d is ~188"), Srgb), FMath::Abs(Srgb - 188) <= 2);
		TestTrue(FString::Printf(TEXT("linear average %d is ~128"), Plain), FMath::Abs(Plain - 128) <= 1);
	}
	FDdsImage Odd;
	Odd.Width = 12; Odd.Height = 12; Odd.Format = EDdsFormat::RGBA8;
	Odd.Data.SetNumZeroed(12 * 12 * 4);
	Odd.Mips.Add({ 12, 12, 0, 12 * 12 * 4 });
	TestFalse(TEXT("non power of two skipped"), CEMipGen::GenerateMips(Odd, false));
	return true;
}

#endif
